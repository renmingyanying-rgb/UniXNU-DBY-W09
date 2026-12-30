/* SPDX-License-Identifier: MIT */
/* IOKit surface for an already-running GPU context. The board code (kits/sheng) brings the GPU up, then hands this file
 * the live VM, submit object, ring, clock and optional timer; one IOService is published and each IOServiceOpen creates a
 * connection that mounts its own NativeAdrenoUserClient core. Up to NativeAdrenoMaxClients connections (one per Metal process) share
 * the VM, the submit object and the ring: each core has its own handles, its own queue range on the ring and its own window of the
 * one GPU address space (the render server the large one), and closing a connection waits for its own jobs only, then unmaps and
 * frees everything it created. Not yet done: per-process GPU page tables (the windows are enforced by the driver, not by the SMMU)
 * and a reset path. This is not the Metal or Turnip ABI; it carries NativeAdrenoABI.h unchanged.
 * BO CPU mappings are handed out as uncached physical-range mappings to match the GPU's non-cacheable PTEs.
 * The connection class is named AGXDeviceUserClient on purpose: the original sandbox profiles of the processes that use Metal
 * allow IOServiceOpen for that user-client class name, and nothing else in this system can create one (the Apple AGX kext is
 * never loaded without an Apple GPU), so the name only decides whether the Adreno Metal plugin may open its own driver. */
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOUserClient.h>
#include <string.h>
#include <kern/thread.h>
#include "NativeAdrenoUserClient.h"
#include "NativeAdrenoCloseWait.h"
#include "NativeAdrenoDeferredReclaim.h"
#include "NativeAdrenoGlSurfaceTable.h"
#include "NativeAdrenoClientAllocator.h"
#include "NativeAdrenoGpuContext.h"
static_assert(GpuApertureBytes==0x100000000ull && NativeAdrenoGpuContext::TablePages==2053 &&
              NativeAdrenoSmmuContext::MaxLeaves==(1u<<20),"DBY 32-bit page table coverage");
#include "NativeAdrenoMailboxBackoff.h"

extern "C" void proc_selfname(char *, int);
extern "C" int proc_selfpid(void);
extern "C" {char dby24_origin[2][20];int dby24_pid[2];}
static void dby24_sender(unsigned i){
    proc_selfname(dby24_origin[i],20);dby24_pid[i]=proc_selfpid();
}
/* The plugin's telemetry table (rows of text the Metal bridge keeps), sent as markers: 0xC000|row starts a row, 0x8000|(a<<7)|b appends two characters. */
extern "C" {char native_adreno_metal_rows[48][96];volatile uint32_t native_adreno_metal_rows_seq;}

extern "C" {
/* What the processes that reached this driver did, for the boot diagnostic page. Plain counters and short strings. */
struct NativeAdrenoMetalDiag {
    uint32_t opens, busy, bad, closes, reports, property_reads, foreign_opens, foreign_type, name_reads, calls, last_selector, last_status, ext_entries, ext_selector, ext_status, ext_in, ext_out, tunnel_calls, probes, sel_bits[8], mb_maps, mb_calls, marks_total, marks[16], chk_macf, chk_res, chk_type, type_pass_lo, type_pass_hi, attach_status, inflight, inflight_since_calls, forced_unmaps;
    char opener[3][17];      /* process names of the latest connections, newest first */
    char reader[3][17];      /* process names that read a registry property of the accelerator, newest first */
    char name_reader[17];    /* latest process that read MetalPluginName specifically */
    char starter[3][17];     /* processes that sent plugin marker 1 (the plugin's initWithAcceleratorPort: started), newest first */
    char report[64];         /* the plugin's own result line (SetMetadata text), latest */
    char report2[64];        /* the plugin's Turnip-phase line (text starting "T " or "W "), latest */
    uint32_t grants;         /* opens granted to the render server by this driver in place of the sandbox verdict (the view in GpuPowerProbe.cpp ends before this) */
} native_adreno_metal_diag;
/* BO CPU views (clientMemoryForType for a BO token): [0] calls, [1] new descriptors, [2] served from the view cache, [3] refused (not a BO / out of
 * resources), [4] last refusal's IOReturn, [5] threads inside now. int-115 showed a backboardd thread in IOConnectMapMemory64 ~650 times a second. */
extern "C" {volatile uint32_t native_adreno_view_diag[6],native_adreno_view_kept;}   /* kept: BoCpuUnmap calls that left the view for another lease */
}

/* The open type the Adreno plugin passes to IOServiceOpen ('AG'); it lets the driver tell the plugin from the original IOGPU library
 * (type 1 plus an API value) and from any other client of the accelerator. */
enum : UInt32 {NativeAdrenoPluginOpenType=0x4147,NativeAdrenoTunnelMagic=0x4e544e4c /* 'NTNL' */};
/* The display hand-off (boot-arg sheng-fb-gpu=1, drivers/GopFramebuffer) reaches the plugin through this already admitted connection: the
 * original sandbox profiles admit this class but not the presenter's own service. Methods 0x7000 + the presenter's NGP_METHOD numbers (mode,
 * wait for a frame, complete it) are forwarded unchanged, without the GPU lock (a wait sleeps); memory type NativeAdrenoScanoutType is the
 * writable scanout. Nothing here touches the GPU. */
enum : UInt32 {NativeAdrenoHandoffBase=0x7000,NativeAdrenoHandoffLast=0x7003,NativeAdrenoScanoutType=0x5343,
               NativeAdrenoHandoffOpenType=0x4148};
/* Open type 0x4148 is a connection that serves only the hand-off: it does not mount a GPU core, so it does not need (or take) a
 * GPU connection slot (the Vulkan driver holds one for as long as the Metal device lives). Same class, so the same sandbox admission. */
extern "C" uint64_t dby35_outside[3];
extern "C" void dby35_va(const char *,unsigned,unsigned,uint64_t,uint64_t,uint64_t,uint64_t,unsigned);
extern "C" IOReturn native_gop_handoff_call(void *client,uint32_t op,task_t task,const void *in,size_t inSize,void *out,size_t outSize);
/* Export (int-147): method NativeAdrenoExportMethod hands one in-order piece of a blob to the board's UFS log (kits/sheng/BootLog.c), which writes
 * the newest complete blob to its export area. The render server sends its pipeline caches this way, so a later image can be built with them.
 * Input: {generation, total, offset, bytes} then the bytes. No GPU state is touched; any connection of the render server may send it. */
enum : UInt32 {NativeAdrenoExportMethod=0x7100,NativeAdrenoExportMaxPiece=3968};
extern "C" int boot_log_export_put(uint32_t generation,uint32_t total,uint32_t offset,const void *data,uint32_t size) __attribute__((weak_import));
extern "C" {volatile uint32_t native_adreno_export_stats[4];}   /* [0] pieces taken, [1] refused, [2] last generation, [3] its total bytes */
extern "C" IOMemoryDescriptor *native_gop_handoff_memory(void);

/* Mailbox: a last-resort command channel for a sandbox that admits no external-method selector at all. It is one shared page (memory
 * type NativeAdrenoMailboxType through IOConnectMapMemory64, which the selector filter does not cover) and a kernel poller that runs
 * whatever the live connection writes into it. Layout (little endian dwords): +0 magic, +4 request seq, +8 response seq, +12 method,
 * +16 status, +20 input bytes, +24 output bytes, input at +0x40 (max 0x700), output at +0x800 (max 0x700). */
/* OpenGL-over-Metal (AppleMetalOpenGLRenderer) surface broker (ported from Adreno740 cecd849). */
enum : UInt32 {
    NativeAdrenoGlSurfaceOpenType0=0,
    NativeAdrenoGlSurfaceOpenType2=0x20,
    NativeAdrenoGlSelGetState=2,
    NativeAdrenoGlSelSetShapeBacking=6,
    NativeAdrenoGlSelSetIdMode=7,
    NativeAdrenoGlSelSetScale=8,
    NativeAdrenoGlSelSetShape=9,
    NativeAdrenoGlSelFlush=10,
    NativeAdrenoGlSelControl=16,
    NativeAdrenoGlSelSetShapeBackingLen=17,
    NativeAdrenoGlSelBrokerQuery=20,
    NativeAdrenoGlSelBrokerRegPorts=21,
    NativeAdrenoGlSelBrokerUnreg=22,
    NativeAdrenoGlControlGetIOSurfacePort=0x14,
};
enum : UInt32 {NativeAdrenoMailboxType=0xC0DE,NativeAdrenoMailboxMagic=0x4d41494c /* 'MAIL' */};
namespace {
IOLock *gGlSurfaceLock=nullptr;
NativeAdrenoGlSurfaceTable gGlSurfaceTable;
IOBufferMemoryDescriptor *gMailbox=nullptr;
volatile uint32_t *gMailboxWords=nullptr;
volatile bool gPollerStarted=false;
volatile uint32_t gMailboxMapped=0;
uint32_t gMailboxWake=0;
task_t gCompositorTask=nullptr;
}
class AGXDeviceUserClient;
/* The render server's connection serves the mailbox; it is retained while set (under g.lock), so the poller never runs on a freed object. */
static AGXDeviceUserClient *gMailboxOwner=nullptr;
void nativeAdrenoMailboxPoller(void *,wait_result_t);
static IOReturn runCore(AGXDeviceUserClient *,uint32_t method,const void *input,size_t input_size,void *output,size_t output_size);

/* The two sandbox gates IOServiceOpen applies after newUserClient (XNU IOUserClient.cpp is_io_service_open_extended): the MACF open check on
 * the client object and the sandbox's filter resolver. They are run here for the caller too, only to record which one refuses it. */
extern "C" int mac_iokit_check_open(void *cred,void *client,unsigned type);
extern "C" void *kauth_cred_get(void);
extern const struct io_filter_callbacks *gIOUCFilterCallbacks;

extern "C" volatile uint32_t native_adreno_trace_stage;
extern "C" {
/* One entry per IOServiceOpen of the accelerator (not markers): who, which type, what the two sandbox gates said. */
struct NativeAdrenoOpenRecord {char name[20]; uint32_t type, macf, res, attach, foreign;};
struct NativeAdrenoOpenRecord native_adreno_open_log[8];
volatile uint32_t native_adreno_open_log_count;
/* One row per process name that opened the plugin type (first eight names): opens granted, refused (sandbox, cap or no free slot),
 * closes, the slot of its live connection (0xff none), the highest GPU address its mappings reached (MiB) and its last refusal. */
struct NativeAdrenoClientRecord {char name[20]; uint32_t opens, refused, closes, slot, peak_mib, last_refusal;};
struct NativeAdrenoClientRecord native_adreno_client_log[8];
/* The last text line (the plugin's failure reason) each process other than the render server streamed: process name and a 64-byte line. */
struct NativeAdrenoClientText {char name[20]; char text[64];};
struct NativeAdrenoClientText native_adreno_client_text[4];
/* Why the latest mount of a connection failed: [0] 1 no free slot, 2 the core's open, 3 the window scope; [1] its IOReturn; [2] the slot; [3] failures so far. */
volatile uint32_t native_adreno_mount_fail[4];
// Last refusal under g.lock. No VA addresses or client buffers leave the driver.
uint32_t gr_alloc[12];
// Successful mounts by window tier, peak live slots, and failed user BO mappings.
uint32_t gr_windows[7];
uint32_t dby38_video[10]; // opened, last MiB, 128 tier, imports, errors, first status, first KiB, peak KiB, alloc errors, map errors
static bool dby38_decoder(const char *n){return !strcmp(n,"VTDecoderXPCService");}
static void dby38_add(unsigned i){__atomic_fetch_add(dby38_video+i,1u,__ATOMIC_RELAXED);}
uint64_t dby36_role[3][11]; // submit, lock, dispatch, failure, wait, waitUs, waitFail, slice, short, poll, firstError
uint64_t dby36_q[3][8];
uint32_t dby39_region[8]; // high, large peer, large128, small, map, map failures, first map rc, first refused
static bool dby39_large(const char *n) {
    return !strcmp(n,"iconservicesagent") || !strcmp(n,"WallpaperAgent");
}
uint32_t dby36_alloc[7]={0,0,0,0,0,0,3648}; // light, fallback, first, refused, last server MiB, peak server KiB, low water MiB
static_assert(NativeAdrenoAbiMaxQueues==8,"DBY queue telemetry");
__attribute__((noinline)) unsigned dby36_slice(uint64_t left,uint64_t elapsed){
    const unsigned cap=elapsed<12000?1000u:10000u;
    return left<cap?unsigned(left):cap;
}
__attribute__((noinline)) bool dby36_light(const char *n){
    return !strcmp(n,"MenuBarAgent") || !strcmp(n,"loginwindow") || !strcmp(n,"Siri AI");
}
__attribute__((noinline)) void dby36_record(unsigned role,unsigned kind,uint64_t amount){
    __atomic_fetch_add(&dby36_role[role][kind],amount,__ATOMIC_RELAXED);
}
/* Processes that read MetalPluginName (the Metal discovery), first twelve names, with counts. */
struct NativeAdrenoAskerRecord {char name[20]; uint32_t reads;};
struct NativeAdrenoAskerRecord native_adreno_metal_askers[12];
}
/* GPU address windows inside the board's VA range (GpuPowerProbe gDeviceInfo: 0x20000000..0x80000000 of the 2 GiB aperture). Slot 0 is the
 * render server's (it held the whole 1.5 GiB alone before int-155 and used at most a few hundred MiB); slots 1 and 2 are for other Metal
 * processes. A kernel connection (the board's self-test) maps where it likes and is never scoped. */
/* Slot 0 is the render server's 1 GiB (it reached 934 MiB in int-196); the rest of the aperture is shared by three more processes (PosterBoard for the
 * wallpaper, iconservicesagent for the icons, WidgetRenderer_Default for the widgets: int-196's screen pictures showed a black wallpaper and white widget
 * boxes, none of which had a native device), 170 MiB each (page aligned). int-198: iconservicesagent reached 128 MiB into its window and then lost its
 * Metal device; whether the window is the cause is what the [gpu windows] log row decides before these sizes change. */
enum : unsigned {NativeAdrenoMaxClients=NativeAdrenoClientAllocator::MaxClients};
/* Low client bank. The second bank starts at the exclusive end of PipaHakiosMetalBridge. */
enum : uint64_t {
    NativeAdrenoDefaultVaStart=0x04000000ull,
    NativeAdrenoDefaultVaBytes=0x74000000ull,
    NativeAdrenoVaCeiling=0x78000000ull
};

namespace {
void shiftName(char names[3][17]) {
    memcpy(names[2], names[1], 17);
    memcpy(names[1], names[0], 17);
    proc_selfname(names[0], 17);
}
struct Published {
    bool published=false;
    NativeAdrenoVm *vm=nullptr;
    NativeAdrenoSubmit *submit=nullptr;
    NativeAdrenoRing *ring=nullptr;
    NativeAdrenoRingClock clock{};
    const NativeAdrenoTimer *timer=nullptr;
    const NativeAdrenoAbiDeviceInfo *info=nullptr;
    IOLock *lock=nullptr;
    IOService *service=nullptr;
    NativeAdrenoClientAllocator alloc;
    bool kernel_client=false;
    uint32_t input_bits=0,output_bits=0;
    uint32_t opened=0,closed=0;
    NativeAdrenoRestart restart=nullptr;
    void *restart_cookie=nullptr;
    NativeAdrenoDeferredReclaim deferred;
} g;
}
/* The board's GPU restart, installed before or after publication. */
extern "C" void native_adreno_set_restart(NativeAdrenoRestart restart,void *cookie)
{
    if(g.lock)IOLockLock(g.lock);
    g.restart=restart;g.restart_cookie=cookie;
    if(g.submit)g.submit->setRestart(restart,cookie);
    if(g.lock)IOLockUnlock(g.lock);
}

class NativeAdrenoViewDescriptor : public IOGeneralMemoryDescriptor {
    OSDeclareDefaultStructors(NativeAdrenoViewDescriptor)
    NativeAdrenoPageLease *lease_=nullptr;
public:
    static NativeAdrenoViewDescriptor *withSpansAndLease(const IOAddressRange *ranges,UInt32 count,NativeAdrenoPageLease *lease) {
        if(!ranges || !count || !lease)return nullptr;
        NativeAdrenoViewDescriptor *self=new NativeAdrenoViewDescriptor;
        if(!self)return nullptr;
        if(!self->initWithOptions(const_cast<IOAddressRange *>(ranges),count,0,nullptr,
            static_cast<IOOptionBits>(kIODirectionInOut)|static_cast<IOOptionBits>(kIOMemoryTypePhysical64),nullptr)) {
            self->release();
            return nullptr;
        }
        self->lease_=lease;
        return self;
    }
    void free() APPLE_KEXT_OVERRIDE {
        if(lease_) {lease_->release();lease_=nullptr;}
        IOGeneralMemoryDescriptor::free();
    }
};
OSDefineMetaClassAndStructors(NativeAdrenoViewDescriptor,IOGeneralMemoryDescriptor)

class NativeAdrenoGpuPublished : public IOService {
    OSDeclareDefaultStructors(NativeAdrenoGpuPublished)
public:
    IOReturn newUserClient(task_t owningTask,void *securityID,UInt32 type,
        OSDictionary *properties,IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(NativeAdrenoGpuPublished,IOService)

class AGXDeviceUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AGXDeviceUserClient)
    bool live_=false;
    bool closing_=false;
    bool handoffOnly_=false;
    bool kernel_=false;
    bool glSurfaceOnly_=false;
    bool glBrokerUsed_=false;
    bool glClosed_=false;
    task_t owningTask_=nullptr;
    uint32_t surfaceSid_=0;
    NativeAdrenoUserClient *core_=nullptr;   /* own core; deleted in free(), so a call that raced the close sees live_ false, never freed memory */
    unsigned slot_=NativeAdrenoMaxClients;
    uint64_t va_start_=0,va_bytes_=0;
    char name_[20]{};
    unsigned role36_=2;
    /* One user-view descriptor per BO token, reused by every clientMemoryForType call. IOConnectUnmapMemory64 asks clientMemoryForType for
     * the descriptor again and unmaps only a mapping that belongs to THAT descriptor (kIOMapReference); a fresh descriptor per call made the
     * unmap a silent no-op, the user PTEs outlived BoCpuUnmap, and BoFree handed pages with a live user mapping to the VM:
     * pmap_assert_free panicked the freeing core and the panic screen parked it (the "BoFree hang", dead touch). */
    struct View {uint32_t token;IOMemoryDescriptor *descriptor;};
    /* One view per live BO token. The cache must hold every BO the client can have (NativeAdrenoClientMaxObjects): a BO whose view is not
     * cached makes IOConnectUnmapMemory64 (which asks clientMemoryForType again) a no-op, the user mapping outlives BoFree and the freed pages panic
     * pmap_assert_free. A cache of 64 held until the render server's hundreds of mapped BOs (int-087). */
    enum {MaxViews=NativeAdrenoClientMaxObjects};
    /* A token is its BO's entry index plus one, so it names its own slot (a walk over every slot ran on each CPU map and unmap). */
    View *viewSlot(uint32_t token) {return views_ && token && token<=MaxViews?&views_[token-1]:nullptr;}
    View *views_=nullptr;   /* on the heap: 1024 entries would make the client object too big for the kernel allocator's fixed-size classes */
    void dropViews(uint32_t token);
    static IOReturn action(OSObject *target,void *reference,IOExternalMethodArguments *arguments);
    IOReturn run(uint32_t method,const void *input,size_t input_size,void *output,size_t output_size);
public:
    void setHandoffOnly() {handoffOnly_=true;}
    void setGlSurfaceOnly(task_t task) {glSurfaceOnly_=true;owningTask_=task;}
    void releaseGlSurfaceState();
    IOReturn handleGlSurfaceMethod(uint32_t selector,IOExternalMethodArguments *arguments);
    bool mount(bool kernel);
    friend IOReturn runCore(AGXDeviceUserClient *,uint32_t,const void *,size_t,void *,size_t);
    friend void nativeAdrenoMailboxPoller(void *,wait_result_t);
    IOReturn clientClose() APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *arguments,
        IOExternalMethodDispatch *dispatch,OSObject *target,void *reference) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AGXDeviceUserClient,IOUserClient)

void nativeAdrenoMailboxPoller(void *,wait_result_t)
{
    thread_set_thread_name(current_thread(),"sheng-gpu-mailbox");
    uint32_t last=0;
    NativeAdrenoMailboxBackoff backoff{};
    for(;;) {
        const bool has_owner=(__atomic_load_n(&gMailboxOwner,__ATOMIC_ACQUIRE)!=nullptr) && (gMailboxWords!=nullptr);
        const bool mapped=(__atomic_load_n(&gMailboxMapped,__ATOMIC_ACQUIRE)!=0u);
        if(NativeAdrenoMailboxBackoff::shouldBlock(has_owner,mapped)) {
            backoff.onActivity();
            assert_wait(reinterpret_cast<event_t>(&gMailboxWake),THREAD_UNINT);
            if(NativeAdrenoMailboxBackoff::shouldBlock(
                (__atomic_load_n(&gMailboxOwner,__ATOMIC_ACQUIRE)!=nullptr) && (gMailboxWords!=nullptr),
                __atomic_load_n(&gMailboxMapped,__ATOMIC_ACQUIRE)!=0u)) {
                thread_block(THREAD_CONTINUE_NULL);
            } else {
                clear_wait(current_thread(),THREAD_AWAKENED);
            }
            continue;
        }
        IOSleep(backoff.sleep_ms);
        if(!__atomic_load_n(&gMailboxOwner,__ATOMIC_ACQUIRE) || !gMailboxWords)continue;
        const uint32_t request=gMailboxWords[1];
        if(request==last || request==gMailboxWords[2]) {backoff.onIdle();continue;}
        backoff.onActivity();
        last=request;
        const uint32_t method=gMailboxWords[3],in_size=gMailboxWords[5],out_size=gMailboxWords[6];
        IOReturn status=kIOReturnBadArgument;
        if(in_size<=0x700 && out_size<=0x700) {
            uint8_t input[0x700],output[0x700];
            memcpy(input,const_cast<uint32_t *>(gMailboxWords)+0x10,in_size);
            IOLockLock(g.lock);
            AGXDeviceUserClient *owner=gMailboxOwner;
            if(owner)owner->retain();
            IOLockUnlock(g.lock);
            status=owner?runCore(owner,method,input,in_size,output,out_size):kIOReturnNotReady;
            if(owner)owner->release();
            if(!status)memcpy(const_cast<uint32_t *>(gMailboxWords)+0x200,output,out_size);
        }
        native_adreno_metal_diag.mb_calls=native_adreno_metal_diag.mb_calls+1;
        gMailboxWords[4]=uint32_t(status);
        __asm__ volatile("dmb sy" ::: "memory");
        gMailboxWords[2]=request;
        __asm__ volatile("dmb sy" ::: "memory");
    }
}

/* Reap deferred/zombie client cores under g.lock. Never frees memory the GPU may still access:
 * when gpu_reset is false, only non-blocking releaseAll(&g.clock, 0) is tried; when gpu_reset is
 * true (caller verified GPU is reset/quiesced), forceReleaseAfterReset() reclaims remaining slots. */
static NativeAdrenoClientRecord *clientRecord(const char *name);
static uint32_t reapDeferredLocked(bool gpu_reset)
{
    return g.deferred.reap(
        gpu_reset,
        [](void *raw,bool reset) -> bool {
            NativeAdrenoUserClient *c=static_cast<NativeAdrenoUserClient *>(raw);
            if(!c)return true;
            return (reset?c->forceReleaseAfterReset():c->releaseAll(&g.clock,0))==kIOReturnSuccess;
        },
        [](const NativeAdrenoDeferredEntry &done) {
            if(done.kernel)g.kernel_client=false;
            else if(done.slot<NativeAdrenoMaxClients)g.alloc.release(done.slot,done.va_start,done.va_bytes);
            ++g.closed;native_adreno_metal_diag.closes=native_adreno_metal_diag.closes+1;
            if(done.name[0]) {
                if(NativeAdrenoClientRecord *record=clientRecord(done.name)) {
                    record->closes=record->closes+1;record->slot=0xff;
                    if(done.peak_mib>record->peak_mib)record->peak_mib=done.peak_mib;
                }
            }
            delete static_cast<NativeAdrenoUserClient *>(done.core);
        });
}
/* The client log row of name (created for the first eight names); null when the table is full. Under g.lock. */
static NativeAdrenoClientRecord *clientRecord(const char *name)
{
    for(auto &record:native_adreno_client_log) {
        if(!record.name[0]) {strlcpy(record.name,name,sizeof record.name);record.slot=0xff;return &record;}
        if(!strncmp(record.name,name,sizeof record.name))return &record;
    }
    return nullptr;
}
bool AGXDeviceUserClient::mount(bool kernel)
{
    proc_selfname(name_,sizeof name_);
    role36_=!strcmp(name_,"WindowServer")?0u:
        (!strcmp(name_,"Dock") || !strncmp(name_,"com.apple.dock",14))?1u:2u;
    NativeAdrenoUserClient *core=new NativeAdrenoUserClient;
    if(!core)return false;
    AGXDeviceUserClient *oldMailbox=nullptr;
    IOLockLock(g.lock);
    (void)reapDeferredLocked(false);
    bool ok=false;
    /* Dynamic slot + VA window allocation: render server prefers slot 0 and a large window;
     * other Metal processes dynamically carve windows from the coalescing VA free list. */
    uint32_t slot=NativeAdrenoMaxClients;
    uint64_t win_start=0,win_bytes=0;
    bool alloc_taken=false;
    if(kernel)slot=g.kernel_client?NativeAdrenoMaxClients:0;
    else {
        const bool is_rs=!strncmp(name_,"backboardd",sizeof name_);
        alloc_taken=g.alloc.allocate(is_rs,&slot,&win_start,&win_bytes,true,dby36_light(name_),dby38_decoder(name_) || dby39_large(name_));
        if(!alloc_taken) {
            __atomic_fetch_add(dby36_alloc+3,1u,__ATOMIC_RELAXED);
            unsigned zero=0;
            __atomic_compare_exchange_n(dby39_region+7,&zero,is_rs?1u:dby39_large(name_)?2u:3u,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
        }
    }
    const IOReturn opened=slot<NativeAdrenoMaxClients?core->open(NativeAdrenoAbiVersion,g.vm,g.submit,g.ring,g.input_bits,g.output_bits):kIOReturnNoSpace;
    if(opened!=kIOReturnSuccess) {
        if(alloc_taken)g.alloc.release(slot,win_start,win_bytes);
        const bool render=!strncmp(name_,"backboardd",sizeof name_);
        const uint64_t total=g.alloc.totalFreeBytes(),largest=g.alloc.largestFreeBytes();
        const uint64_t minVA=(render?256ull:32ull)<<20;
        const unsigned cause=kernel?1u:alloc_taken?2u:largest>=minVA?3u:total>=minVA?4u:5u;
        __atomic_fetch_add(gr_alloc,1u,__ATOMIC_ACQ_REL);
        const unsigned sample[11]={cause,g.alloc.activeClients(),(unsigned)(total>>20),(unsigned)(largest>>20),
            (unsigned)g.alloc.freeIntervalCount(),(unsigned)proc_selfpid(),(unsigned)render,0,0,0,0};
        for(unsigned j=0;j<7;j++)__atomic_store_n(gr_alloc+1+j,sample[j],__ATOMIC_RELAXED);
        char caller[16]={};strlcpy(caller,name_,sizeof caller);
        for(unsigned j=0;j<4;j++){unsigned word;memcpy(&word,caller+4*j,4);__atomic_store_n(gr_alloc+8+j,word,__ATOMIC_RELAXED);}
        __atomic_fetch_add(gr_alloc,1u,__ATOMIC_RELEASE);
        native_adreno_mount_fail[0]=slot<NativeAdrenoMaxClients?2:1;native_adreno_mount_fail[1]=uint32_t(opened);native_adreno_mount_fail[2]=slot;native_adreno_mount_fail[3]=native_adreno_mount_fail[3]+1;
    }
    if(opened==kIOReturnSuccess) {
        static NativeAdrenoStatus sStatus;
        if(g.timer)core->attachTimer(g.timer);
        if(g.info)core->attachDeviceInfo(g.info);
        core->attachStatus(&sStatus);
        /* Queue ranges: the kernel client keeps range 0 alone (no user slot is live while the board's self-test runs); users get their slot's. */
        const IOReturn scoped=kernel?core->setScope(0,0,0):core->setScope(slot*NativeAdrenoAbiMaxQueues,win_start,win_bytes);
        if(scoped==kIOReturnSuccess) {
            core_=core;core=nullptr;slot_=slot;va_start_=win_start;va_bytes_=win_bytes;kernel_=kernel;live_=true;ok=true;
            if(kernel)g.kernel_client=true;
            else {
                const bool render=!strncmp(name_,"backboardd",sizeof name_);
                const bool light=!render && dby36_light(name_);
                const bool decoder=dby38_decoder(name_);
                const bool large=dby39_large(name_);
                if(win_start>=0x80000000ull)__atomic_fetch_add(dby39_region,1u,__ATOMIC_RELAXED);
                if(large)__atomic_fetch_add(dby39_region+1,1u,__ATOMIC_RELAXED);
                const uint64_t want=(render?768ull:(decoder || large)?128ull:light?32ull:64ull)<<20;
                if(decoder){
                    dby38_add(0);
                    __atomic_store_n(dby38_video+1,unsigned(win_bytes>>20),__ATOMIC_RELAXED);
                }
                if(light)__atomic_fetch_add(dby36_alloc,1u,__ATOMIC_RELAXED);
                if(win_bytes<want){
                    unsigned zero=0;
                    __atomic_fetch_add(dby36_alloc+1,1u,__ATOMIC_RELAXED);
                    __atomic_compare_exchange_n(dby36_alloc+2,&zero,render?1u:2u,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
                }
                if(render)__atomic_store_n(dby36_alloc+4,unsigned(win_bytes>>20),__ATOMIC_RELAXED);
                unsigned remaining=unsigned(g.alloc.totalFreeBytes()>>20);
                if(remaining<__atomic_load_n(dby36_alloc+6,__ATOMIC_RELAXED))
                    __atomic_store_n(dby36_alloc+6,remaining,__ATOMIC_RELAXED);
                const unsigned tier=render?0u:win_bytes==(64ull<<20)?1u:2u;
                if(!render && win_bytes==(128ull<<20)){
                    if(decoder)dby38_add(2);
                    else __atomic_fetch_add(dby39_region+2,1u,__ATOMIC_RELAXED);
                }else if(large || decoder)__atomic_fetch_add(dby39_region+3,1u,__ATOMIC_RELAXED);
                if(render || win_bytes!=(128ull<<20))__atomic_fetch_add(gr_windows+tier,1u,__ATOMIC_RELAXED);
                const unsigned active=g.alloc.activeClients();
                if(active>__atomic_load_n(gr_windows+3,__ATOMIC_RELAXED))
                    __atomic_store_n(gr_windows+3,active,__ATOMIC_RELAXED);
            }
            ++g.opened;
            if(NativeAdrenoClientRecord *record=clientRecord(name_))record->slot=slot;
        } else {
            if(alloc_taken)g.alloc.release(slot,win_start,win_bytes);
            native_adreno_mount_fail[0]=3;native_adreno_mount_fail[1]=uint32_t(scoped);native_adreno_mount_fail[2]=slot;native_adreno_mount_fail[3]=native_adreno_mount_fail[3]+1;
            core->releaseAll(&g.clock,0);
        }
    }
    /* The mailbox page and its poller serve the render server's connection only. */
    if(ok && !kernel && slot==0 && !strncmp(name_,"backboardd",sizeof name_)) {
        __atomic_store_n(&gCompositorTask,current_task(),__ATOMIC_RELEASE);
        if(!gMailbox) {
            gMailbox=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,kIODirectionInOut,4096,4096);
            if(gMailbox) {gMailboxWords=static_cast<volatile uint32_t *>(gMailbox->getBytesNoCopy());memset(const_cast<uint32_t *>(gMailboxWords),0,4096);}
        }
        if(gMailboxWords) {
            memset(const_cast<uint32_t *>(gMailboxWords),0,4096);
            gMailboxWords[0]=NativeAdrenoMailboxMagic;
            if(!gPollerStarted) {
                thread_t thread=nullptr;
                if(kernel_thread_start(nativeAdrenoMailboxPoller,nullptr,&thread)==KERN_SUCCESS) {thread_deallocate(thread);gPollerStarted=true;}
            }
        }
        oldMailbox=gMailboxOwner;
        __atomic_store_n(&gMailboxMapped,0u,__ATOMIC_RELEASE);
        retain();__atomic_store_n(&gMailboxOwner,this,__ATOMIC_RELEASE);
    }
    IOLockUnlock(g.lock);
    if(oldMailbox)oldMailbox->release();
    if(core)delete core;
    return ok;
}
/* Removes the cached view(s) of token (0 = all) and tears down every user mapping of them, so the BO's pages are never freed while a user
 * PTE still points at them, whether or not the client unmapped. */
void AGXDeviceUserClient::dropViews(uint32_t token)
{
    for(;;) {
        IOMemoryDescriptor *view=nullptr;
        IOLockLock(g.lock);
        if(token) {View *v=viewSlot(token);if(v && v->descriptor && v->token==token) {view=v->descriptor;v->descriptor=nullptr;v->token=0;}}
        else if(views_)for(size_t i=0;i<MaxViews;++i) {View &v=views_[i];if(v.descriptor) {view=v.descriptor;v.descriptor=nullptr;v.token=0;break;}}
        IOLockUnlock(g.lock);
        if(!view)return;
        /* The returned reference is the last one outside the descriptor's own list: dropping it frees the map, which unmaps the user range. */
        while(removeMappingForDescriptor(view))native_adreno_metal_diag.forced_unmaps=native_adreno_metal_diag.forced_unmaps+1;
        view->release();
    }
}
IOReturn AGXDeviceUserClient::clientClose()
{
    if(glSurfaceOnly_) {
        releaseGlSurfaceState();
        terminate();
        return kIOReturnSuccess;
    }
    native_gop_handoff_call(this,0x3500,current_task(),nullptr,0,nullptr,0);
    dropViews(0);
    IOLockLock(g.lock);
    IOReturn status=kIOReturnSuccess;
    AGXDeviceUserClient *mailbox=nullptr;
    if(gMailboxOwner==this) {
        mailbox=gMailboxOwner;
        __atomic_store_n(&gMailboxOwner,static_cast<AGXDeviceUserClient *>(nullptr),__ATOMIC_RELEASE);
        __atomic_store_n(&gMailboxMapped,0u,__ATOMIC_RELEASE);
        __atomic_store_n(&gCompositorTask,static_cast<task_t>(nullptr),__ATOMIC_RELEASE);
    }
    const bool need_close=__atomic_load_n(&live_,__ATOMIC_ACQUIRE);
    if(need_close)__atomic_store_n(&closing_,true,__ATOMIC_RELEASE);
    IOLockUnlock(g.lock);
    if(need_close) {
        /* Drain this client's in-flight jobs without holding g.lock across idle waits (up to 2 s). */
        if(g.clock.now_us) {
            status=static_cast<IOReturn>(nativeAdrenoWaitOutsideLock(
                static_cast<int32_t>(kIOReturnTimeout),2000000ull,
                []() {IOLockLock(g.lock);},
                []() {IOLockUnlock(g.lock);},
                [this]() -> int32_t {return __atomic_load_n(&live_,__ATOMIC_ACQUIRE)?static_cast<int32_t>(core_->waitOwnJobs(&g.clock,0)):static_cast<int32_t>(kIOReturnSuccess);},
                []() -> uint64_t {return g.clock.now_us(g.clock.cookie);},
                []() -> bool {return !g.clock.idle || g.clock.idle(g.clock.cookie)!=0;}));
        }
        IOLockLock(g.lock);
        if(live_ && !status) {
            const uint64_t peak=core_->windowSpan();
            status=core_->releaseAll(&g.clock,0);
            if(!status) {
                __atomic_store_n(&live_,false,__ATOMIC_RELEASE);__atomic_store_n(&closing_,false,__ATOMIC_RELEASE);
                if(kernel_)g.kernel_client=false;else if(slot_<NativeAdrenoMaxClients)g.alloc.release(slot_,va_start_,va_bytes_);va_start_=va_bytes_=0;
                ++g.closed;native_adreno_metal_diag.closes=native_adreno_metal_diag.closes+1;
                if(NativeAdrenoClientRecord *record=clientRecord(name_)) {
                    record->closes=record->closes+1;record->slot=0xff;
                    if(peak>>20>record->peak_mib)record->peak_mib=uint32_t(peak>>20);
                }
            }
        }
        if(live_ && status) {
            /* Failed releaseAll or unreleasable BO: quarantine core in deferred queue so the
             * user-client object does not leak and the slot can be reclaimed after completion
             * or GPU reset, without ever freeing memory the GPU may still access. */
            const uint32_t peak_mib=uint32_t(core_->windowSpan()>>20);
            bool pushed=g.deferred.push(core_,slot_,va_start_,va_bytes_,kernel_,name_,peak_mib);
            if(!pushed) {
                (void)reapDeferredLocked(false);
                pushed=g.deferred.push(core_,slot_,va_start_,va_bytes_,kernel_,name_,peak_mib);
            }
            if(pushed) {
                core_=nullptr;__atomic_store_n(&live_,false,__ATOMIC_RELEASE);__atomic_store_n(&closing_,false,__ATOMIC_RELEASE);va_start_=va_bytes_=0;
            }
        }
        (void)reapDeferredLocked(false);
        IOLockUnlock(g.lock);
    }
    if(mailbox)mailbox->release();
    if(!status)terminate();
    return status;
}
void AGXDeviceUserClient::free()
{
    if(glSurfaceOnly_)releaseGlSurfaceState();
    dropViews(0);
    if(views_) {IODelete(views_,View,MaxViews);views_=nullptr;}
    /* Still live only when a teardown failed: its objects stay referenced by the VM and the ring, so the core is kept, not freed. */
    if(core_ && !live_) {delete core_;core_=nullptr;}
    IOUserClient::free();
}
IOReturn AGXDeviceUserClient::clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory)
{
    if(memory)*memory=nullptr;
    if(!memory || !options)return kIOReturnBadArgument;
    if(glSurfaceOnly_)return kIOReturnUnsupported;
    IOReturn status=kIOReturnNotFound;
    {
        static volatile uint32_t s_cm_log=0;
        const uint32_t cn=__sync_fetch_and_add(&s_cm_log,1u);
        if(cn<24u) {
            IOLog("Adreno650: cmap[%u] %s type=0x%x\n", cn, name_, uint32_t(type));
        }
    }
    if(type==NativeAdrenoScanoutType) {
        if(!live_ && !handoffOnly_)return kIOReturnNotReady;
        IOMemoryDescriptor *scanout=native_gop_handoff_memory();
        if(!scanout)return kIOReturnNotReady;
        *memory=scanout;                        /* already retained for the caller */
        *options=kIOMapAnywhere|kIOMapInhibitCache;   /* firmware framebuffer: device memory, never cached by the CPU */
        return kIOReturnSuccess;
    }
    if(type==NativeAdrenoMailboxType) {
        const task_t comp=__atomic_load_n(&gCompositorTask,__ATOMIC_ACQUIRE);
        if(live_ && gMailbox && gMailboxOwner==this && comp && current_task()==comp) {
            gMailbox->retain();
            *memory=gMailbox;
            *options=kIOMapAnywhere;   /* ordinary cached memory: both sides are CPUs, so it is coherent */
            native_adreno_metal_diag.mb_maps=native_adreno_metal_diag.mb_maps+1;
            __atomic_store_n(&gMailboxMapped,1u,__ATOMIC_RELEASE);
            thread_wakeup(reinterpret_cast<event_t>(&gMailboxWake));
            return kIOReturnSuccess;
        }
        return kIOReturnNotReady;
    }
    native_adreno_view_diag[0]=native_adreno_view_diag[0]+1;
    /* [5]: threads inside this function right now (a thread stuck here, on the gate or in a mapping, shows as a non-zero count that stays). */
    struct Inside {Inside() {__atomic_fetch_add(&native_adreno_view_diag[5],1,__ATOMIC_RELAXED);} ~Inside() {__atomic_fetch_sub(&native_adreno_view_diag[5],1,__ATOMIC_RELAXED);}} inside;
    IOLockLock(g.lock);
    if(!views_)views_=IONewZero(View,MaxViews);
    if(!views_) {IOLockUnlock(g.lock);return kIOReturnNoMemory;}
    View *v=viewSlot(type);
    if(v && v->descriptor && v->token==type) {
        v->descriptor->retain();*memory=v->descriptor;*options=kIOMapAnywhere|kIOMapInhibitCache;
        native_adreno_view_diag[2]=native_adreno_view_diag[2]+1;
        IOLockUnlock(g.lock);
        return kIOReturnSuccess;
    }
    NativeAdrenoMemory *backing=(live_ && !closing_)?core_->memoryForToken(type):nullptr;
    if(backing) {
        /* The BO's pages are cached in the kernel and the GPU's PTEs are non-cacheable, so the client needs an uncached
         * view. A mapping of the buffer descriptor with a different cache mode is not reliable, so describe the same raw
         * physical spans (the ones the SMMU maps) and ask for kIOMapInhibitCache, exactly how the board code maps the
         * ring and the GMU windows. The descriptor does not retain the pages: the client must unmap before BoCpuUnmap/BoFree. */
        /* A BO's pages can come scattered, one span per page (a 64 MiB BO is 16384 of them): the descriptor takes them all, as many as the GPU's
         * own table accepts. A fixed 64-entry array made every scattered BO above 256 KiB fail to map (VK_ERROR_MEMORY_MAP_FAILED, int-084),
         * only when memory happened to be fragmented. The descriptor copies the ranges. */
        enum {MaxSpans=65536};
        const size_t count=backing->spanCount();
        if(!count || count>MaxSpans)status=kIOReturnNoResources;
        else {
            IOAddressRange *ranges=IONewData(IOAddressRange,count);
            if(!ranges)status=kIOReturnNoMemory;
            else {
                for(size_t i=0;i<count;++i)ranges[i]={backing->spans()[i].physical,backing->spans()[i].bytes};
                NativeAdrenoPageLease *lease=backing->acquirePageLease(g.lock);
                IOMemoryDescriptor *descriptor=lease?NativeAdrenoViewDescriptor::withSpansAndLease(ranges,(UInt32)count,lease):nullptr;
                if(!descriptor && lease)lease->release();
                IODeleteData(ranges,IOAddressRange,count);
                if(!descriptor)status=kIOReturnNoMemory;
                else {
                    bool cached=false;
                    if(v && !v->descriptor) {v->token=type;v->descriptor=descriptor;descriptor->retain();cached=true;}
                    if(!cached) {
                        /* Never hand out a view that cannot be torn down again. */
                        descriptor->release();
                        status=kIOReturnNoResources;
                    } else {
                        *memory=descriptor;
                        *options=kIOMapAnywhere|kIOMapInhibitCache;
                        native_adreno_view_diag[1]=native_adreno_view_diag[1]+1;
                        status=kIOReturnSuccess;
                    }
                }
            }
        }
    }
    IOLockUnlock(g.lock);
    if(status){native_adreno_view_diag[3]=native_adreno_view_diag[3]+1;native_adreno_view_diag[4]=(uint32_t)status;}
    return status;
}
/* Fence waits as the callers see them (int-147; method 6's own statistics count every poll): [0] waits, [1] us waited in total, [2] pauses
 * taken outside the connection lock, [3] the longest wait in us. */
extern "C" {volatile uint64_t native_adreno_wait_outer[4];}
// DBY-W09: independent hardware progress sampling. The GPU thread calls
// only after publication. Neither servicing a poll nor a lock miss resets time.
extern "C" {
uint64_t dby39_watch_stats[24];
extern unsigned dby39_reset_epoch;
}
static void w39(unsigned i,uint64_t n=1) {
    __atomic_fetch_add(dby39_watch_stats+i,n,__ATOMIC_RELAXED);
}
static void err39(unsigned i,IOReturn rc) {
    w39(i);
    uint64_t zero=0;
    __atomic_compare_exchange_n(dby39_watch_stats+8,&zero,uint64_t(uint32_t(rc)),false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
}
extern "C" __attribute__((noinline)) void dby39_watch() {
    static uint64_t first=0,checked=0;
    static uint32_t tail=0;
    w39(0);
    if(!IOLockTryLock(g.lock)) {w39(1);return;}
    const uint32_t end=g.ring->lastSubmitted();
    uint32_t seen=0;
    const IOReturn rc=g.ring->fenceValue(&seen);
    if(rc || int32_t(seen-end)>0 || g.submit->poisoned()) {
        err39(2,rc?rc:kIOReturnIOError);
        first=0;
    } else if(seen==end) {
        first=0;
    } else {
        const uint64_t now=g.clock.now_us(g.clock.cookie);
        w39(3);
        if(!first || seen!=tail) {
            checked=first=now;tail=seen;
        } else if(now-checked>=50000u) {
            checked=now;
            const uint64_t elapsed=now-first;
            w39(4);
            if(elapsed>__atomic_load_n(dby39_watch_stats+5,__ATOMIC_RELAXED))
                __atomic_store_n(dby39_watch_stats+5,elapsed,__ATOMIC_RELAXED);
            __atomic_store_n(dby39_watch_stats+6,uint64_t(seen+1),__ATOMIC_RELAXED);
            const NativeAdrenoRingClock spin{g.clock.cookie,g.clock.now_us,nullptr,nullptr};
            // Check the oldest pending timestamp under g.lock. A race with
            // normal retirement must flow through submit's ordinary release.
            const IOReturn result=g.submit->wait(seen+1,&spin,1u);
            if(result && result!=kIOReturnTimeout)err39(7,result);
            if(result!=kIOReturnTimeout)first=0;
        }
    }
    IOLockUnlock(g.lock);
}
// Enter and leave holding g.lock. Never use a job pointer or a connection
// core across sleep. Let a genuine retirement win before charging the budget.
static __attribute__((noinline)) IOReturn dby39_room(const bool &live,const bool &closing) {
    const uint64_t start=g.clock.now_us(g.clock.cookie);
    const unsigned epoch=__atomic_load_n(&dby39_reset_epoch,__ATOMIC_ACQUIRE);
    w39(9);
    for(;;) {
        if(!__atomic_load_n(&live,__ATOMIC_ACQUIRE) || __atomic_load_n(&closing,__ATOMIC_ACQUIRE)) {
            err39(15,kIOReturnNotReady);return kIOReturnNotReady;
        }
        if(epoch!=__atomic_load_n(&dby39_reset_epoch,__ATOMIC_ACQUIRE)) {
            err39(15,kIOReturnAborted);return kIOReturnAborted;
        }
        const IOReturn sweep=g.submit->retireCompleted();
        if(sweep) {err39(15,sweep);return sweep;}
        if(g.submit->outstanding()<8u) {w39(10);return kIOReturnSuccess;}
        const uint64_t elapsed=g.clock.now_us(g.clock.cookie)-start;
        if(elapsed>=24000u) {err39(13,kIOReturnBusy);return kIOReturnBusy;}
        uint32_t hw=0;
        const IOReturn rc=g.ring->fenceValue(&hw);
        const uint32_t end=g.ring->lastSubmitted();
        if(rc || int32_t(hw-end)>0) {
            const IOReturn bad=rc?rc:kIOReturnIOError;
            err39(15,bad);return bad;
        }
        if(hw==end)continue;
        struct Wait39 {NativeAdrenoRing *ring;uint32_t fence;} ctx{g.ring,hw+1};
        auto passed=[](void *v)->bool {
            const Wait39 *c=static_cast<const Wait39 *>(v);
            return c->ring->fencePassed(c->fence);
        };
        const uint32_t slice=elapsed<22000u?2000u:uint32_t(24000u-elapsed);
        const uint64_t before=g.clock.now_us(g.clock.cookie);
        IOLockUnlock(g.lock);
        const int error=g.clock.sleep_fence(g.clock.cookie,passed,&ctx,slice);
        IOLockLock(g.lock);
        w39(11);w39(12,g.clock.now_us(g.clock.cookie)-before);
        if(error) {err39(14,kIOReturnAborted);return kIOReturnAborted;}
    }
}

static IOReturn runCore(AGXDeviceUserClient *connection,uint32_t method,const void *input,size_t input_size,void *output,size_t output_size)
{
    if(method==NativeAdrenoMethodSetMetadata && input && input_size==sizeof(NativeAdrenoAbiMetadata)) {
        const NativeAdrenoAbiMetadata *meta=static_cast<const NativeAdrenoAbiMetadata *>(input);
        /* The raw test's line and the Turnip phase's line ("T ..." result or "W ..." watchdog sample) are kept apart, so neither hides the other. */
        const bool turnip=meta->bytes>=2 && (meta->text[0]=='T' || meta->text[0]=='W') && meta->text[1]==' ';
        uint32_t n=meta->bytes<sizeof(native_adreno_metal_diag.report)-1?meta->bytes:uint32_t(sizeof(native_adreno_metal_diag.report)-1);
        IOLockLock(g.lock);
        char *line=turnip?native_adreno_metal_diag.report2:native_adreno_metal_diag.report;
        memset(line,0,sizeof(native_adreno_metal_diag.report));
        dby24_sender(turnip?1:0);
        memcpy(line,meta->text,n);
        native_adreno_metal_diag.reports=native_adreno_metal_diag.reports+1;
        IOLockUnlock(g.lock);
    }
    /* A call that is still running when the boot page is photographed shows as inflight = its method number + 1 (0 = none), so a hang in the
     * kernel is attributable to one ABI method. */
    native_adreno_metal_diag.inflight=method+1;
    native_adreno_metal_diag.inflight_since_calls=native_adreno_metal_diag.calls;
    IOReturn status;
    const unsigned role36=connection->role36_;
    if(method==NativeAdrenoMethodWaitFence && __atomic_load_n(&connection->live_,__ATOMIC_ACQUIRE) && input && input_size==sizeof(NativeAdrenoAbiWaitFence) && g.clock.now_us) {
        /* Fence wait sleeps outside g.lock using fence-aware sleep (re-checking fence_[1] after arming the wait queue)
         * in <=10ms slices. dispatch() under g.lock only runs on completion, real caller timeout, or >=50ms stall. */
        NativeAdrenoAbiWaitFence poll{};
        memcpy(&poll,input,sizeof(poll));
        const uint64_t timeout_us=poll.timeout_ns/1000,began=g.clock.now_us(g.clock.cookie);
        const uint32_t fence=(uint32_t)poll.fence;
        poll.timeout_ns=0;
        uint64_t waited=0,next_stall_us=50000;
        struct WaitCtx {NativeAdrenoRing *ring;uint32_t fence;} wctx{g.ring,fence};
        auto done_fn=[](void *ctx)->bool {
            const WaitCtx *w=static_cast<const WaitCtx *>(ctx);
            return w->ring->fencePassed(w->fence);
        };
        IOLockLock(g.lock);
        const bool valid_fence=g.ring && fence && static_cast<int32_t>(fence-g.ring->lastSubmitted())<=0;
        const bool already_passed=valid_fence && g.ring->fencePassed(fence);
        IOLockUnlock(g.lock);
        if(valid_fence && timeout_us && !already_passed) {
            for(;;) {
                waited=g.clock.now_us(g.clock.cookie)-began;
                if(!__atomic_load_n(&connection->live_,__ATOMIC_ACQUIRE) || __atomic_load_n(&connection->closing_,__ATOMIC_ACQUIRE) || g.ring->fencePassed(fence) || waited>=timeout_us)break;
                if(waited>=next_stall_us) {
                    NativeAdrenoAbiWaitFence stall_req=poll;
                    stall_req.timeout_ns=1000;   /* non-zero: record real >=50ms stall and run noteStall() */
                    const NativeAdrenoRingClock no_sleep{g.clock.cookie,g.clock.now_us,nullptr,nullptr};
                    IOLockLock(g.lock);
                    status=(connection->live_ && !connection->closing_)?connection->core_->dispatch(method,&stall_req,sizeof(stall_req),output,output_size,&no_sleep):kIOReturnNotReady;
                    IOLockUnlock(g.lock);
                    if(status!=kIOReturnTimeout)goto wait_done;
                    next_stall_us=waited+50000;
                }
                uint64_t rem=timeout_us-waited;
                if(next_stall_us>waited && next_stall_us-waited<rem)rem=next_stall_us-waited;
                const uint32_t slice=dby36_slice(rem,waited);
                dby36_record(role36,7,1);
                if(waited<12000)dby36_record(role36,8,1);
                native_adreno_wait_outer[2]=native_adreno_wait_outer[2]+1;
                if(g.clock.sleep_fence) {
                    if(g.clock.sleep_fence(g.clock.cookie,done_fn,&wctx,slice))break;
                } else if(!g.clock.idle || g.clock.idle(g.clock.cookie))break;
            }
        }
        IOLockLock(g.lock);
        status=(connection->live_ && !connection->closing_)?connection->core_->dispatch(method,&poll,sizeof(poll),output,output_size,&g.clock):kIOReturnNotReady;
        IOLockUnlock(g.lock);
    wait_done:
        waited=g.clock.now_us(g.clock.cookie)-began;
        dby36_record(role36,4,1);
        dby36_record(role36,5,waited);
        if(!timeout_us)dby36_record(role36,9,1);
        else if(status)dby36_record(role36,6,1);
        native_adreno_wait_outer[0]=native_adreno_wait_outer[0]+1;native_adreno_wait_outer[1]=native_adreno_wait_outer[1]+waited;
        if(waited>native_adreno_wait_outer[3])native_adreno_wait_outer[3]=waited;
    } else {
        const bool trace36=method==NativeAdrenoMethodSubmit;
        const uint64_t begin36=trace36?g.clock.now_us(g.clock.cookie):0;
        IOLockLock(g.lock);
        const IOReturn room39=trace36 && g.submit->outstanding()>=8u?dby39_room(connection->live_,connection->closing_):kIOReturnSuccess;
        const uint64_t got36=trace36?g.clock.now_us(g.clock.cookie):0;
        if(method==NativeAdrenoMethodBoMap)dby35_outside[2]=0;
        status=room39?room39:(connection->live_ && !connection->closing_)?connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock):kIOReturnNotReady;
        if(method==NativeAdrenoMethodBoMap && connection->live_ && !connection->kernel_ && connection->va_start_>=0x80000000ull) {
            __atomic_fetch_add(dby39_region+(status?5:4),1u,__ATOMIC_RELAXED);
            if(status) {
                unsigned zero=0;
                __atomic_compare_exchange_n(dby39_region+6,&zero,uint32_t(status),false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
            }
        }
        if(trace36){
            const auto end36=g.clock.now_us(g.clock.cookie);
            dby36_record(role36,1,got36-begin36);
            dby36_record(role36,2,end36-got36);
            if(status){
                uint64_t zero=0;
                dby36_record(role36,3,1);
                __atomic_compare_exchange_n(&dby36_role[role36][10],&zero,uint64_t(uint32_t(status)),false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
            }else{
                // Read the validated kernel copy under the same g.lock as dispatch.
                const uint64_t q36=connection->core_->submittedQueue36();
                if(q36>=NativeAdrenoAbiMaxQueues)panic("DBY submit queue changed");
                __atomic_fetch_add(&dby36_q[role36][q36],1ULL,__ATOMIC_RELAXED);
                dby36_record(role36,0,1);
            }
        }
        if((method==NativeAdrenoMethodBoMap || method==NativeAdrenoMethodBoAlloc) &&
           connection->live_ && !connection->kernel_ && dby38_decoder(connection->name_)){
            if(status)dby38_add(method==NativeAdrenoMethodBoMap?9:8);
            else if(method==NativeAdrenoMethodBoMap){
                const unsigned span=unsigned(connection->core_->windowSpan()>>10);
                if(span>__atomic_load_n(dby38_video+7,__ATOMIC_RELAXED))
                    __atomic_store_n(dby38_video+7,span,__ATOMIC_RELAXED);
            }
        }
        if(method==NativeAdrenoMethodBoMap && !status && connection->live_ && !connection->kernel_ && !role36){
            unsigned span=unsigned(connection->core_->windowSpan()>>10);
            if(span>__atomic_load_n(dby36_alloc+5,__ATOMIC_RELAXED))
                __atomic_store_n(dby36_alloc+5,span,__ATOMIC_RELAXED);
        }
        if(method==NativeAdrenoMethodBoMap && status && connection->live_ && !connection->kernel_){
            if(dby35_outside[2])dby35_va(connection->name_,proc_selfpid(),connection->slot_,
                dby35_outside[0],dby35_outside[1],connection->core_->windowSpan(),connection->va_bytes_,unsigned(dby35_outside[2]));
            __atomic_fetch_add(gr_windows+4,1u,__ATOMIC_RELAXED);
            __atomic_store_n(gr_windows+5,uint32_t(status),__ATOMIC_RELAXED);
            __atomic_store_n(gr_windows+6,unsigned(connection->va_bytes_>>20),__ATOMIC_RELAXED);
        }
        if(method==NativeAdrenoMethodBoMap && !status && connection->live_ && !connection->kernel_)
            if(NativeAdrenoClientRecord *record=clientRecord(connection->name_))
                if(connection->core_->windowSpan()>>20>record->peak_mib)record->peak_mib=uint32_t(connection->core_->windowSpan()>>20);
        IOLockUnlock(g.lock);
    }
    native_adreno_metal_diag.inflight=0;
    native_adreno_metal_diag.calls=native_adreno_metal_diag.calls+1;
    native_adreno_metal_diag.last_selector=method;
    native_adreno_metal_diag.last_status=uint32_t(status);
    if(!connection->kernel_) {
        static volatile uint32_t s_rc_log=0;
        const uint32_t n=__sync_fetch_and_add(&s_rc_log,1u);
        if(n<80u) {
            IOLog("Adreno650: uc[%u] %s m=%u in=%zu out=%zu rc=0x%x\n",
                  n, connection->name_, method, input_size, output_size, uint32_t(status));
        }
    }
    return status;
}
IOReturn AGXDeviceUserClient::run(uint32_t method,const void *input,size_t input_size,void *output,size_t output_size)
{
    if(method>=NativeAdrenoHandoffBase && method<=NativeAdrenoHandoffLast)
        return native_gop_handoff_call(this,method-NativeAdrenoHandoffBase,current_task(),input,input_size,output,output_size);
    if(method==NativeAdrenoExportMethod) {
        struct Piece {uint32_t generation,total,offset,bytes;};
        const task_t comp=__atomic_load_n(&gCompositorTask,__ATOMIC_ACQUIRE);
        Piece piece{};
        if(input && input_size>=sizeof(piece))memcpy(&piece,input,sizeof(piece));
        const bool valid=!output_size && input && input_size>=sizeof(piece) && piece.bytes && piece.bytes<=NativeAdrenoExportMaxPiece &&
            input_size==sizeof(piece)+piece.bytes && comp && current_task()==comp;
        const int stored=valid && boot_log_export_put?boot_log_export_put(piece.generation,piece.total,piece.offset,
            static_cast<const uint8_t *>(input)+sizeof(piece),piece.bytes):-1;
        if(stored) {native_adreno_export_stats[1]=native_adreno_export_stats[1]+1;return kIOReturnBadArgument;}
        native_adreno_export_stats[0]=native_adreno_export_stats[0]+1;
        native_adreno_export_stats[2]=piece.generation;native_adreno_export_stats[3]=piece.total;
        return kIOReturnSuccess;
    }
    if(method==NativeAdrenoMethodBoCpuUnmap && input && input_size==sizeof(NativeAdrenoAbiBoCpuUnmap)) {
        /* The view is shared by every CPU mapping of the BO, and removing it drops all of them. Only the last lease takes the view down.
         * Check mappingLeases(token) and detach the cached view under a single g.lock critical section so no concurrent BoCpuMap can race. */
        const uint32_t token=static_cast<const NativeAdrenoAbiBoCpuUnmap *>(input)->token;
        IOMemoryDescriptor *view=nullptr;
        IOLockLock(g.lock);
        const uint32_t leases=live_?core_->mappingLeases(token):0;
        if(leases>1) {
            native_adreno_view_kept=native_adreno_view_kept+1;
        } else if(token) {
            View *v=viewSlot(token);
            if(v && v->descriptor && v->token==token) {view=v->descriptor;v->descriptor=nullptr;v->token=0;}
        }
        IOLockUnlock(g.lock);
        if(view) {
            while(removeMappingForDescriptor(view))native_adreno_metal_diag.forced_unmaps=native_adreno_metal_diag.forced_unmaps+1;
            view->release();
        }
    }
    if(method==NativeAdrenoMethodBoImport) {
        /* The pages belong to the task making this call (an external method runs in the caller's context). */
        if(!input || input_size!=sizeof(NativeAdrenoAbiBoImport) || !output || output_size!=sizeof(NativeAdrenoAbiBoAllocReply))
            return kIOReturnBadArgument;
        NativeAdrenoAbiBoImport request{};
        memcpy(&request,input,sizeof(request));
        NativeAdrenoAbiBoAllocReply reply{};
        native_adreno_metal_diag.inflight=method+1;
        IOLockLock(g.lock);
        const IOReturn status=(live_ && !closing_)?core_->importBo(&request,current_task(),&reply):kIOReturnNotReady;
        if(dby38_decoder(name_)){
            dby38_add(3);
            if(status){
                if(!__atomic_load_n(dby38_video+4,__ATOMIC_RELAXED)){
                    __atomic_store_n(dby38_video+5,uint32_t(status),__ATOMIC_RELAXED);
                    __atomic_store_n(dby38_video+6,uint32_t(request.bytes>>10),__ATOMIC_RELAXED);
                }
                dby38_add(4);
            }
        }
        IOLockUnlock(g.lock);
        native_adreno_metal_diag.inflight=0;
        native_adreno_metal_diag.calls=native_adreno_metal_diag.calls+1;
        native_adreno_metal_diag.last_selector=method;
        native_adreno_metal_diag.last_status=uint32_t(status);
        if(!status)memcpy(output,&reply,sizeof(reply));
        return status;
    }
    return runCore(this,method,input,input_size,output,output_size);
}
IOReturn AGXDeviceUserClient::action(OSObject *target,void *,IOExternalMethodArguments *arguments)
{
    AGXDeviceUserClient *connection=OSDynamicCast(AGXDeviceUserClient,target);
    if(!connection || !arguments)return kIOReturnBadArgument;
    return connection->run(arguments->selector,arguments->structureInput,arguments->structureInputSize,
        arguments->structureOutput,arguments->structureOutputSize);
}
IOReturn AGXDeviceUserClient::externalMethod(uint32_t selector,IOExternalMethodArguments *arguments,
    IOExternalMethodDispatch *,OSObject *target,void *reference)
{
    if(glSurfaceOnly_)return handleGlSurfaceMethod(selector,arguments);
    /* One entry per ABI method; sizes are the exact wire records. */
    static const IOExternalMethodDispatch table[]={
        {&action,0,0,0,sizeof(NativeAdrenoAbiParams)},
        {&action,0,sizeof(NativeAdrenoAbiBoAlloc),0,sizeof(NativeAdrenoAbiBoAllocReply)},
        {&action,0,sizeof(NativeAdrenoAbiBoMap),0,sizeof(NativeAdrenoAbiBoMapReply)},
        {&action,0,sizeof(NativeAdrenoAbiBoFree),0,0},
        {&action,0,kIOUCVariableStructureSize,0,sizeof(NativeAdrenoAbiSubmitReply)},
        {&action,0,sizeof(NativeAdrenoAbiWaitFence),0,0},
        {&action,0,0,0,sizeof(NativeAdrenoAbiTimestamp)},
        {&action,0,0,0,sizeof(NativeAdrenoAbiStatus)},
        {&action,0,sizeof(NativeAdrenoAbiMetadata),0,0},
        {&action,0,sizeof(NativeAdrenoAbiMetadata),0,sizeof(NativeAdrenoAbiMetadata)},
        {&action,0,sizeof(NativeAdrenoAbiQueue),0,sizeof(NativeAdrenoAbiQueueReply)},
        {&action,0,sizeof(NativeAdrenoAbiQueue),0,0},
        {&action,0,sizeof(NativeAdrenoAbiBoCpuMap),0,sizeof(NativeAdrenoAbiBoCpuMapReply)},
        {&action,0,sizeof(NativeAdrenoAbiBoCpuUnmap),0,0},
        {&action,0,0,0,sizeof(NativeAdrenoAbiDeviceInfo)},
        {&action,0,sizeof(NativeAdrenoAbiBoImport),0,sizeof(NativeAdrenoAbiBoAllocReply)},
        {&action,0,sizeof(NativeAdrenoAbiPriority),0,0},
        {&action,0,sizeof(NativeAdrenoAbiNote),0,0},
        {&action,0,sizeof(NativeAdrenoAbiSubmitManifest),0,sizeof(NativeAdrenoAbiSubmitReply)},
        {&action,0,sizeof(NativeAdrenoAbiSurfaceGenQuery),0,sizeof(NativeAdrenoAbiSurfaceGenReply)},
        {&action,0,kIOUCVariableStructureSize,0,sizeof(NativeAdrenoAbiSubmitReply)}};
    native_adreno_metal_diag.ext_entries=native_adreno_metal_diag.ext_entries+1;
    if(selector<256)native_adreno_metal_diag.sel_bits[selector>>5]|=1u<<(selector&31);
    /* Tunnel. The sandbox resolves a filter policy for this class at open time and then admits only the selectors its profile lists,
     * so which selector numbers reach this object is decided outside the driver. A tunnel call carries the real ABI method in its
     * first eight bytes and may use ANY admitted selector: {magic, method, payload...} in, the method's exact output out. Method
     * 0xffffffff is a probe that only proves the selector was admitted. */
    {
        static volatile uint32_t s_ext_log=0;
        const uint32_t en=__sync_fetch_and_add(&s_ext_log,1u);
        if(en<24u) {
            char caller[20]={}; proc_selfname(caller,sizeof caller);
            IOLog("Adreno650: ext[%u] %s sel=%u in=%u out=%u\n",
                  en, caller, selector,
                  arguments?arguments->structureInputSize:0u,
                  arguments?arguments->structureOutputSize:0u);
        }
    }
    if(arguments && arguments->structureInput && arguments->structureInputSize>=8 &&
        static_cast<const uint32_t *>(arguments->structureInput)[0]==NativeAdrenoTunnelMagic) {
        const uint32_t *header=static_cast<const uint32_t *>(arguments->structureInput);
        if(header[1]==0xffffffffu) {
            native_adreno_metal_diag.probes=native_adreno_metal_diag.probes+1;
            return kIOReturnSuccess;
        }
        native_adreno_metal_diag.tunnel_calls=native_adreno_metal_diag.tunnel_calls+1;
        const IOReturn tunneled=run(header[1],reinterpret_cast<const uint8_t *>(arguments->structureInput)+8,
            arguments->structureInputSize-8,arguments->structureOutput,arguments->structureOutputSize);
        native_adreno_metal_diag.ext_status=uint32_t(tunneled);
        return tunneled;
    }
    native_adreno_metal_diag.ext_selector=selector;
    native_adreno_metal_diag.ext_in=arguments?arguments->structureInputSize:0xffff;
    native_adreno_metal_diag.ext_out=arguments?arguments->structureOutputSize:0xffff;
    if(selector<1 || selector>sizeof(table)/sizeof(table[0])) {
        native_adreno_metal_diag.ext_status=uint32_t(kIOReturnUnsupported);
        return kIOReturnUnsupported;
    }
    const IOReturn result=IOUserClient::externalMethod(selector,arguments,const_cast<IOExternalMethodDispatch *>(&table[selector-1]),
        target?target:this,reference);
    native_adreno_metal_diag.ext_status=uint32_t(result);
    return result;
}
void AGXDeviceUserClient::releaseGlSurfaceState()
{
    if(!gGlSurfaceLock || !owningTask_)return;
    OSObject *toDrop[NativeAdrenoGlSurfaceTable::MaxSurfaces*2];
    unsigned dropCount=0;
    IOLockLock(gGlSurfaceLock);
    glClosed_=true;
    if(surfaceSid_) {
        NativeAdrenoGlSurfaceEntry *e=gGlSurfaceTable.find(owningTask_,surfaceSid_,false);
        if(e) {
            if(e->accelRefs>0)--e->accelRefs;
            if(e->accelRefs==0 && !e->drawableReg)memset(e,0,sizeof(*e));
        }
        surfaceSid_=0;
    }
    if(glBrokerUsed_) {
        for(unsigned i=0;i<NativeAdrenoGlSurfaceTable::MaxSurfaces;++i) {
            NativeAdrenoGlSurfaceEntry &e=gGlSurfaceTable.at(i);
            if(!e.inUse || e.task!=owningTask_ || e.brokerClient!=this)continue;
            for(unsigned b=0;b<2;++b) {
                if(e.bufObjs[b] && dropCount<NativeAdrenoGlSurfaceTable::MaxSurfaces*2)
                    toDrop[dropCount++]=static_cast<OSObject *>(e.bufObjs[b]);
                e.bufObjs[b]=nullptr;
            }
            e.drawableReg=false;
            e.regGen=0;
            e.drawableMode=0;
            e.brokerClient=nullptr;
            if(e.accelRefs==0)memset(&e,0,sizeof(e));
        }
        glBrokerUsed_=false;
    }
    IOLockUnlock(gGlSurfaceLock);
    for(unsigned i=0;i<dropCount;++i)toDrop[i]->release();
}
IOReturn AGXDeviceUserClient::handleGlSurfaceMethod(uint32_t selector,IOExternalMethodArguments *arguments)
{
    if(!arguments || !gGlSurfaceLock)return kIOReturnNotReady;
    if(!owningTask_ || current_task()!=owningTask_)return kIOReturnNotPrivileged;
    switch(selector) {
    case NativeAdrenoGlSelGetState:
        if(arguments->scalarOutput && arguments->scalarOutputCount>=1) {
            arguments->scalarOutput[0]=1; /* kIOAccelSurfaceStateIdleBit */
            arguments->scalarOutputCount=1;
        }
        return kIOReturnSuccess;
    case NativeAdrenoGlSelSetIdMode: {
        if(!arguments->scalarInput || arguments->scalarInputCount<2)return kIOReturnBadArgument;
        const uint32_t sid=uint32_t(arguments->scalarInput[0]);
        const uint32_t flags=uint32_t(arguments->scalarInput[1]);
        if(!sid)return kIOReturnBadArgument;
        IOLockLock(gGlSurfaceLock);
        if(glClosed_) {
            IOLockUnlock(gGlSurfaceLock);
            return kIOReturnNotOpen;
        }
        if(surfaceSid_==sid) {
            NativeAdrenoGlSurfaceEntry *cur=gGlSurfaceTable.find(owningTask_,sid,false);
            if(cur)cur->flags=flags;
            IOLockUnlock(gGlSurfaceLock);
            return cur?kIOReturnSuccess:kIOReturnNotFound;
        }
        NativeAdrenoGlSurfaceEntry *e=gGlSurfaceTable.find(owningTask_,sid,true);
        if(!e) {
            IOLockUnlock(gGlSurfaceLock);
            return kIOReturnNoResources;
        }
        if(surfaceSid_) {
            NativeAdrenoGlSurfaceEntry *prev=gGlSurfaceTable.find(owningTask_,surfaceSid_,false);
            if(prev) {
                if(prev->accelRefs>0)--prev->accelRefs;
                if(prev->accelRefs==0 && !prev->drawableReg)memset(prev,0,sizeof(*prev));
            }
        }
        ++e->accelRefs;
        surfaceSid_=sid;
        e->flags=flags;
        IOLockUnlock(gGlSurfaceLock);
        return kIOReturnSuccess;
    }
    case NativeAdrenoGlSelSetScale:
    case NativeAdrenoGlSelFlush:
        return kIOReturnSuccess;
    case NativeAdrenoGlSelSetShapeBacking:
    case NativeAdrenoGlSelSetShape:
    case NativeAdrenoGlSelSetShapeBackingLen: {
        int16_t bounds[4]={};
        const bool haveBounds=(arguments->structureInput && arguments->structureInputSize>=12);
        if(haveBounds)memcpy(bounds,static_cast<const uint8_t *>(arguments->structureInput)+4,sizeof(bounds));
        IOLockLock(gGlSurfaceLock);
        if(glClosed_) {
            IOLockUnlock(gGlSurfaceLock);
            return kIOReturnNotOpen;
        }
        const uint32_t sid=surfaceSid_;
        if(!sid) {
            IOLockUnlock(gGlSurfaceLock);
            return kIOReturnNotReady;
        }
        if(haveBounds && bounds[2]>0 && bounds[3]>0) {
            NativeAdrenoGlSurfaceEntry *e=gGlSurfaceTable.find(owningTask_,sid,false);
            if(e) {
                e->width=uint32_t(bounds[2]);
                e->height=uint32_t(bounds[3]);
            }
        }
        IOLockUnlock(gGlSurfaceLock);
        return kIOReturnSuccess;
    }
    case NativeAdrenoGlSelControl: {
        if(!arguments->scalarInput || arguments->scalarInputCount<2)return kIOReturnBadArgument;
        const uint32_t param=uint32_t(arguments->scalarInput[0]);
        const uint32_t data=uint32_t(arguments->scalarInput[1]);
        if(param!=NativeAdrenoGlControlGetIOSurfacePort) {
            if(arguments->scalarOutput && arguments->scalarOutputCount>=1) {
                arguments->scalarOutput[0]=0;
                arguments->scalarOutputCount=1;
            }
            return kIOReturnSuccess;
        }
        if(!arguments->scalarOutput || arguments->scalarOutputCount<1 || data>=2)return kIOReturnBadArgument;
        OSObject *obj=nullptr;
        IOLockLock(gGlSurfaceLock);
        const bool closed=glClosed_;
        if(!closed && surfaceSid_) {
            NativeAdrenoGlSurfaceEntry *e=gGlSurfaceTable.find(owningTask_,surfaceSid_,false);
            if(e && e->drawableReg && e->bufObjs[data]) {
                obj=static_cast<OSObject *>(e->bufObjs[data]);
                obj->retain();
            }
        }
        IOLockUnlock(gGlSurfaceLock);
        if(closed)return kIOReturnNotOpen;
        if(!obj)return kIOReturnNotFound;
        mach_port_name_t outPort=0;
        const IOReturn kr=IOUserClient::copyPortNameForObjectInTask(owningTask_,obj,&outPort);
        obj->release();
        if(kr!=kIOReturnSuccess || outPort==0)return kr?kr:kIOReturnError;
        arguments->scalarOutput[0]=outPort;
        arguments->scalarOutputCount=1;
        return kIOReturnSuccess;
    }
    case NativeAdrenoGlSelBrokerQuery: {
        if(!arguments->scalarInput || arguments->scalarInputCount<1 ||
           !arguments->scalarOutput || arguments->scalarOutputCount<4)return kIOReturnBadArgument;
        const uint32_t sid=uint32_t(arguments->scalarInput[0]);
        IOLockLock(gGlSurfaceLock);
        if(glClosed_) {
            IOLockUnlock(gGlSurfaceLock);
            return kIOReturnNotOpen;
        }
        NativeAdrenoGlSurfaceEntry *e=sid?gGlSurfaceTable.find(owningTask_,sid,false):nullptr;
        if(e) {
            arguments->scalarOutput[0]=1;
            arguments->scalarOutput[1]=e->width;
            arguments->scalarOutput[2]=e->height;
            arguments->scalarOutput[3]=e->drawableMode?e->drawableMode:e->flags;
        } else {
            arguments->scalarOutput[0]=0;
            arguments->scalarOutput[1]=0;
            arguments->scalarOutput[2]=0;
            arguments->scalarOutput[3]=0;
        }
        IOLockUnlock(gGlSurfaceLock);
        arguments->scalarOutputCount=4;
        return kIOReturnSuccess;
    }
    case NativeAdrenoGlSelBrokerRegPorts: {
        if(!arguments->scalarInput || arguments->scalarInputCount<4 ||
           !arguments->scalarOutput || arguments->scalarOutputCount<1)return kIOReturnBadArgument;
        const uint32_t sid=uint32_t(arguments->scalarInput[0]);
        const mach_port_name_t port0=mach_port_name_t(arguments->scalarInput[1]);
        const mach_port_name_t port1=mach_port_name_t(arguments->scalarInput[2]);
        const uint64_t drawableMode=arguments->scalarInput[3];
        if(!sid || !port0 || !port1)return kIOReturnBadArgument;
        OSObject *obj0=nullptr;
        OSObject *obj1=nullptr;
        const IOReturn kr0=IOUserClient::copyObjectForPortNameInTask(owningTask_,port0,&obj0);
        const IOReturn kr1=IOUserClient::copyObjectForPortNameInTask(owningTask_,port1,&obj1);
        if(kr0!=kIOReturnSuccess || kr1!=kIOReturnSuccess ||
           !obj0 || !obj1 ||
           !obj0->metaCast("IOSurfaceSendRight") || !obj1->metaCast("IOSurfaceSendRight")) {
            if(obj0)obj0->release();
            if(obj1)obj1->release();
            return kIOReturnBadArgument;
        }
        OSObject *oldObjs[2]={nullptr,nullptr};
        uint64_t outGen=0;
        IOReturn st=kIOReturnSuccess;
        IOLockLock(gGlSurfaceLock);
        if(glClosed_) {
            st=kIOReturnNotOpen;
        } else {
            NativeAdrenoGlSurfaceEntry *e=gGlSurfaceTable.find(owningTask_,sid,true);
            if(!e) {
                st=kIOReturnNoResources;
            } else {
                oldObjs[0]=static_cast<OSObject *>(e->bufObjs[0]);
                oldObjs[1]=static_cast<OSObject *>(e->bufObjs[1]);
                e->bufObjs[0]=obj0;
                e->bufObjs[1]=obj1;
                e->drawableReg=true;
                e->brokerClient=this;
                e->drawableMode=drawableMode;
                outGen=gGlSurfaceTable.nextGen();
                e->regGen=outGen;
                glBrokerUsed_=true;
            }
        }
        IOLockUnlock(gGlSurfaceLock);
        if(st!=kIOReturnSuccess) {
            obj0->release();
            obj1->release();
            return st;
        }
        for(unsigned i=0;i<2;++i)if(oldObjs[i])oldObjs[i]->release();
        arguments->scalarOutput[0]=outGen;
        arguments->scalarOutputCount=1;
        return kIOReturnSuccess;
    }
    case NativeAdrenoGlSelBrokerUnreg: {
        if(!arguments->scalarInput || arguments->scalarInputCount<2)return kIOReturnBadArgument;
        const uint32_t sid=uint32_t(arguments->scalarInput[0]);
        const uint64_t gen=arguments->scalarInput[1];
        if(!sid || !gen)return kIOReturnBadArgument;
        OSObject *drop[2]={nullptr,nullptr};
        IOLockLock(gGlSurfaceLock);
        NativeAdrenoGlSurfaceEntry *e=gGlSurfaceTable.find(owningTask_,sid,false);
        if(e && e->drawableReg && e->regGen==gen) {
            drop[0]=static_cast<OSObject *>(e->bufObjs[0]);
            drop[1]=static_cast<OSObject *>(e->bufObjs[1]);
            e->bufObjs[0]=nullptr;e->bufObjs[1]=nullptr;
            e->drawableReg=false;
            e->regGen=0;
            e->drawableMode=0;
            e->brokerClient=nullptr;
            if(e->accelRefs==0)memset(e,0,sizeof(*e));
        }
        IOLockUnlock(gGlSurfaceLock);
        for(unsigned i=0;i<2;++i)if(drop[i])drop[i]->release();
        return kIOReturnSuccess;
    }
    default:
        return kIOReturnUnsupported;
    }
}
/* limit > 0 caps the connections ever granted: a plugin that crashes its host process on every launch (the process respawns and
 * loads it again) must not be able to keep a system process in a crash loop, so after the cap further opens are refused. */
extern "C" IOReturn native_adreno_new_user_client(IOService *provider,task_t owningTask,void *securityID,UInt32 type,
    OSDictionary *properties,IOUserClient **handler,unsigned limit)
{
    if(handler)*handler=nullptr;
    if(!handler || !g.published)return kIOReturnNotReady;
    /* Progress markers: open types 0x4147xxxx (xxxx nonzero) are not connections. The plugin sends one before and after each step so
     * that a sandbox that admits neither selectors nor mapping, or a crash, still leaves a trace of how far it got. */
    if((type>>16)==NativeAdrenoPluginOpenType && (type&0xffff)) {
        const uint32_t value=type&0xffff,slot=native_adreno_metal_diag.marks_total&15;
        /* Text stream into report2, one character per marker: 0x7fff starts a line, 0x70cc appends character cc. It needs no connection,
         * so the plugin's Turnip watchdog can report while Turnip itself holds its connection slot. Not counted as markers. */
        if(value>=0x8000) {
            IOLockLock(g.lock);
            static unsigned row=48,length;
            if(value>=0xC000) {
                row=value&0x3f;length=0;
                if(row<48)memset(native_adreno_metal_rows[row],0,sizeof(native_adreno_metal_rows[row]));
                native_adreno_metal_rows_seq=native_adreno_metal_rows_seq+1;
            } else if(row<48) {
                const char pair[2]={char((value>>7)&0x7f),char(value&0x7f)};
                for(unsigned i=0;i<2;++i)if(pair[i] && length<sizeof(native_adreno_metal_rows[row])-1)native_adreno_metal_rows[row][length++]=pair[i];
            }
            IOLockUnlock(g.lock);
            return kIOReturnUnsupported;
        }
        if(value>=0x7000 && value<0x8000) {
            /* 0x7ffe starts a line in report (GPU7) instead: the Metal bridge's result, after the raw test's line has been read. */
            IOLockLock(g.lock);
            static uint32_t length;
            static char *line=native_adreno_metal_diag.report2;
            static_assert(sizeof(native_adreno_metal_diag.report)==sizeof(native_adreno_metal_diag.report2),"stream lines");
            if(value==0x7fff || value==0x7ffe) {
                line=value==0x7fff?native_adreno_metal_diag.report2:native_adreno_metal_diag.report;
                /* A line from a process other than the render server goes to that process's own row (native_adreno_client_text): the render server
                 * rewrites report2 every ten seconds, so the reason another process's device failed would be gone from it. */
                char who[20]={};
                proc_selfname(who,sizeof who);
                if(value==0x7fff && strncmp(who,"backboardd",sizeof who)) {
                    for(auto &entry:native_adreno_client_text) {
                        if(!entry.name[0]) strlcpy(entry.name,who,sizeof entry.name);
                        if(!strncmp(entry.name,who,sizeof entry.name)) {line=entry.text;break;}
                    }
                }
                if(line==native_adreno_metal_diag.report2)dby24_sender(1);
                if(line==native_adreno_metal_diag.report)dby24_sender(0);
                memset(line,0,sizeof(native_adreno_metal_diag.report2));length=0;
            }
            else if(value<0x7100 && length<sizeof(native_adreno_metal_diag.report2)-1) {line[length++]=char(value&0xff);line[length]=0;}
            IOLockUnlock(g.lock);
            return kIOReturnUnsupported;
        }
        native_adreno_metal_diag.marks[slot]=value;
        native_adreno_metal_diag.marks_total=native_adreno_metal_diag.marks_total+1;
        if(value==1) {
            memcpy(native_adreno_metal_diag.starter[2],native_adreno_metal_diag.starter[1],17);
            memcpy(native_adreno_metal_diag.starter[1],native_adreno_metal_diag.starter[0],17);
            proc_selfname(native_adreno_metal_diag.starter[0],17);
        }
        return kIOReturnUnsupported;
    }
    shiftName(native_adreno_metal_diag.opener);
    AGXDeviceUserClient *connection=new AGXDeviceUserClient;
    if(!connection)return kIOReturnNoMemory;
    if(!connection->initWithTask(owningTask,securityID,type,properties)) {
        connection->release();
        native_adreno_metal_diag.bad=native_adreno_metal_diag.bad+1;
        return kIOReturnNoResources;
    }
    /* IOService::newUserClient attaches and starts what it creates (a client without a provider chain is also a reason for the sandbox to
     * refuse). Then the two sandbox gates IOServiceOpen would apply afterwards are run here for every opener and logged with the
     * process name and open type, so the boot page shows which processes the sandbox lets reach this class and with which type. */
    unsigned attach_state=0;
    if(provider) {
        const bool attached=connection->attach(provider);
        attach_state=attached?1:2;
        if(attached && !connection->start(provider)) {
            connection->detach(provider);
            attach_state=3;
        }
    }
    native_adreno_metal_diag.attach_status=attach_state;
    const bool providerGrants=(provider && provider->getProperty("NativeSandboxGrantProcess")!=nullptr);
    uint32_t macf=0;
    uint32_t resolver=uint32_t(kIOReturnSuccess);
    if(!providerGrants) {
        macf=uint32_t(mac_iokit_check_open(kauth_cred_get(),connection,type));
        resolver=0xfeedfeed;
        if(gIOUCFilterCallbacks && gIOUCFilterCallbacks->io_filter_resolver) {
            io_filter_policy_t policy=0;
            const IOReturn resolved=gIOUCFilterCallbacks->io_filter_resolver(owningTask,connection,type,&policy);
            resolver=uint32_t(resolved);
            if(resolved==kIOReturnSuccess && policy && gIOUCFilterCallbacks->io_filter_release)gIOUCFilterCallbacks->io_filter_release(policy);
        }
    }
    native_adreno_metal_diag.chk_type=type;
    native_adreno_metal_diag.chk_macf=macf;
    native_adreno_metal_diag.chk_res=resolver;
    {
        NativeAdrenoOpenRecord &record=native_adreno_open_log[native_adreno_open_log_count&7];
        proc_selfname(record.name,sizeof(record.name));
        record.type=type;record.macf=macf;record.res=resolver;record.attach=attach_state;record.foreign=type!=NativeAdrenoPluginOpenType;
        native_adreno_open_log_count=native_adreno_open_log_count+1;
    }
    if(type==NativeAdrenoHandoffOpenType) {
        connection->setHandoffOnly();
        *handler=connection;
        return kIOReturnSuccess;
    }
    if(owningTask!=kernel_task && (type==NativeAdrenoGlSurfaceOpenType0 || type==NativeAdrenoGlSurfaceOpenType2)) {
        if(providerGrants || macf || resolver!=uint32_t(kIOReturnSuccess)) {
            connection->setProperty("NativeSandboxGrant",kOSBooleanTrue);
            native_adreno_metal_diag.grants=native_adreno_metal_diag.grants+1;
        }
        connection->setGlSurfaceOnly(owningTask);
        *handler=connection;
        return kIOReturnSuccess;
    }
    /* Only the Adreno plugin's open (type NativeAdrenoPluginOpenType) is served. The original IOGPU library opens the accelerator with type 1
     * (and an API value in the upper bits) for an IOGPUDeviceUserClient, which this driver is not; refuse it cleanly. */
    if(type!=NativeAdrenoPluginOpenType) {
        connection->release();
        native_adreno_metal_diag.foreign_opens=native_adreno_metal_diag.foreign_opens+1;
        native_adreno_metal_diag.foreign_type=type;
        return kIOReturnUnsupported;
    }
    /* Every process that runs the Adreno plugin opens with its type: on Apple hardware every Metal process opens the AGX user client, and the
     * original profiles here name no class of this driver for the render server (MACF 1 for the plugin's types at every boot since int-038).
     * The plugin's two open types are granted here, by this driver: the grant is a property of the client object that the kernel's open path
     * (patches/xnu/native-adreno-sandbox-grant.patch) honours in place of the sandbox verdict. The verdict is still taken above and logged.
     * Which processes run the plugin at all is the plugin's allow-list (NativeAdrenoMetal.clients). */
    const bool kernel=owningTask==kernel_task;
    char opener[20]={};
    proc_selfname(opener,sizeof opener);
    if(!kernel && (providerGrants || macf || resolver!=uint32_t(kIOReturnSuccess))) {
        connection->setProperty("NativeSandboxGrant",kOSBooleanTrue);
        native_adreno_metal_diag.grants=native_adreno_metal_diag.grants+1;
    }
    /* limit caps the connections granted to each process name inside a rolling 60 s window, so one
     * process that crashes on every launch cannot loop forever, while normal relaunches recover after 60 s. */
    const unsigned cap=strncmp(opener,"backboardd",sizeof opener)?(limit && limit<8?limit:8):limit;
    static struct {uint64_t start_us; uint32_t count;} gClientRate[8];
    const uint64_t now_us=g.clock.now_us?g.clock.now_us(g.clock.cookie):0;
    IOLockLock(g.lock);
    NativeAdrenoClientRecord *record=kernel?nullptr:clientRecord(opener);
    unsigned rate_idx=8;
    if(record)rate_idx=unsigned(record-native_adreno_client_log);
    bool capped=false;
    if(cap && rate_idx<8) {
        if(now_us && (gClientRate[rate_idx].start_us==0 || now_us-gClientRate[rate_idx].start_us>=60000000ull)) {
            gClientRate[rate_idx].start_us=now_us;
            gClientRate[rate_idx].count=0;
        }
        capped=gClientRate[rate_idx].count>=cap;
    }
    IOLockUnlock(g.lock);
    IOReturn refusal=kIOReturnSuccess;
    if(capped)refusal=kIOReturnBusy;
    else if(!connection->mount(kernel))refusal=kIOReturnBusy;   /* every slot taken */
    if(refusal) {
        IOLog("Adreno650: ref %s c=%d o=%u m=%u/%x/%u\n", opener, int(capped),
              record ? record->opens : 0u, native_adreno_mount_fail[0],
              native_adreno_mount_fail[1], native_adreno_mount_fail[2]);
        connection->release();
        native_adreno_metal_diag.busy=native_adreno_metal_diag.busy+1;
        IOLockLock(g.lock);
        if(record) {record->refused=record->refused+1;record->last_refusal=uint32_t(refusal);}
        IOLockUnlock(g.lock);
        return refusal;
    }
    IOLockLock(g.lock);
    if(record) {
        record->opens=record->opens+1;
        if(rate_idx<8)gClientRate[rate_idx].count=gClientRate[rate_idx].count+1;
    }
    IOLockUnlock(g.lock);
    native_adreno_metal_diag.opens=native_adreno_metal_diag.opens+1;
    *handler=connection;
    return kIOReturnSuccess;
}
extern "C" void native_adreno_note_property_read(const char *key)
{
    if(key && !strcmp(key,"MetalPluginName")) {
        proc_selfname(native_adreno_metal_diag.name_reader,17);
        native_adreno_metal_diag.name_reads=native_adreno_metal_diag.name_reads+1;
        char name[20]={};
        proc_selfname(name,sizeof name);
        /* Unlocked: the discovery runs at process start, a lost count is harmless and a row is claimed by its first byte. */
        for(auto &asker:native_adreno_metal_askers) {
            if(!asker.name[0]) {strlcpy(asker.name,name,sizeof asker.name);asker.reads=1;break;}
            if(!strncmp(asker.name,name,sizeof asker.name)) {asker.reads=asker.reads+1;break;}
        }
    }
    shiftName(native_adreno_metal_diag.reader);
    native_adreno_metal_diag.property_reads=native_adreno_metal_diag.property_reads+1;
}
IOReturn NativeAdrenoGpuPublished::newUserClient(task_t owningTask,void *securityID,UInt32 type,
    OSDictionary *properties,IOUserClient **handler)
{
    return native_adreno_new_user_client(this,owningTask,securityID,type,properties,handler,0);
}

/* Publishes the service once. Everything passed in must outlive the system (the board probe keeps them in statics) and
 * the VM, submit object and ring must already be attached to the live GPU context. The core must not be open. */
extern "C" IOReturn native_adreno_publish(NativeAdrenoVm *vm,NativeAdrenoSubmit *submit,NativeAdrenoRing *ring,
    const NativeAdrenoRingClock *clock,const NativeAdrenoTimer *timer,const NativeAdrenoAbiDeviceInfo *info,
    uint32_t input_bits,uint32_t output_bits)
{
    if(g.published || !vm || !submit || !ring || !clock || !clock->now_us)return kIOReturnBadArgument;
    if(input_bits!=32 || !clock->sleep_fence || !info || info->va_start!=NativeAdrenoDefaultVaStart ||
       info->va_size!=NativeAdrenoDefaultVaBytes)return kIOReturnUnsupported;
    g.lock=IOLockAlloc();
    gGlSurfaceLock=IOLockAlloc();
    NativeAdrenoGpuPublished *service=new NativeAdrenoGpuPublished;
    if(!g.lock || !gGlSurfaceLock || !service || !service->init() || !service->attach(IOService::getPlatform())) {
        if(service)service->release();
        if(gGlSurfaceLock) {IOLockFree(gGlSurfaceLock); gGlSurfaceLock=nullptr;}
        if(g.lock) {IOLockFree(g.lock); g.lock=nullptr;}
        return kIOReturnNoMemory;
    }
    g.vm=vm;g.submit=submit;g.ring=ring;g.clock=*clock;g.timer=timer;g.info=info;g.input_bits=input_bits;g.output_bits=output_bits;
    const uint64_t va_start=(info && info->va_size)?info->va_start:NativeAdrenoDefaultVaStart;
    uint64_t va_bytes=(info && info->va_size)?info->va_size:NativeAdrenoDefaultVaBytes;
    if(va_start<NativeAdrenoVaCeiling && va_bytes>NativeAdrenoVaCeiling-va_start)
        va_bytes=NativeAdrenoVaCeiling-va_start;
    g.alloc.init(va_start,va_bytes);
    if(!g.alloc.extendDby(input_bits))panic("DBY GPU VA layout changed");
    /* GpuProbe installs the restart hook before publication: hand it to the submission object now.
     * Post-reset reclaim runs under the already-held g.lock inside recover() to avoid self-deadlock. */
    submit->setRestart(g.restart,g.restart_cookie);
    submit->setPostReset([](void *){ (void)reapDeferredLocked(true); },nullptr);
    g.service=service;g.published=true;
    service->setName("NativeAdrenoGpu");
    service->registerService();
    return kIOReturnSuccess;
}
extern "C" uint32_t native_adreno_publish_stats(uint32_t *closed)
{
    if(closed)*closed=g.closed;
    return g.opened;
}
extern "C" IOService *native_adreno_published_service()
{
    return g.service;
}

/* Board hook: call ONLY after a verified GPU reset/quiescence to reclaim deferred client slots. */
extern "C" uint32_t native_adreno_reclaim_after_gpu_reset(void)
{
    if(!g.published || !g.lock)return 0;
    IOLockLock(g.lock);
    const uint32_t reclaimed=reapDeferredLocked(true);
    IOLockUnlock(g.lock);
    return reclaimed;
}

/* Snapshot current submitted and hardware-observed fence values for ring diagnostics
 * (parity with Adreno740 b3244e0 native_adreno_both_rings_fences). */
/* Total accepted ring submissions (parity with Adreno740 1b48524). */
extern "C" uint32_t native_adreno_submit_count(void)
{
    if(!g.published || !g.lock || !g.ring)return 0;
    IOLockLock(g.lock);
    const uint32_t count=g.ring->submissions();
    IOLockUnlock(g.lock);
    return count;
}

extern "C" void native_adreno_both_rings_fences(uint32_t *submitted,uint32_t *completed)
{
    if(submitted)*submitted=0;
    if(completed)*completed=0;
    if(!g.published || !g.lock || !g.ring)return;
    IOLockLock(g.lock);
    if(submitted)*submitted=g.ring->lastSubmitted();
    if(completed) {
        uint32_t hw=g.ring->completedFence();
        (void)g.ring->fenceValue(&hw);
        *completed=hw;
    }
    IOLockUnlock(g.lock);
}

/* Shared ring-0 submission and fence wait under g.lock so external kernel callers
 * (e.g. pipa_gpu_submit_ibs) serialize on the exact same lock and fence sequence as NativeAdreno. */
extern "C" IOReturn native_adreno_submit_ring_words(const uint32_t *words,size_t word_count,uint32_t *fence_out)
{
    if(!words || !word_count || !fence_out)return kIOReturnBadArgument;
    if(!g.published || !g.lock || !g.ring)return kIOReturnNotReady;
    IOLockLock(g.lock);
    g.ring->useContext(0);   /* force context reset before the next framed NativeAdreno submission */
    const IOReturn status=g.ring->submit(words,word_count,fence_out);
    IOLockUnlock(g.lock);
    return status;
}
extern "C" IOReturn native_adreno_wait_ring_fence(uint32_t fence,uint64_t timeout_us)
{
    if(!g.published || !g.lock || !g.ring || !g.clock.now_us)return kIOReturnNotReady;
    return static_cast<IOReturn>(nativeAdrenoWaitOutsideLock(
        static_cast<int32_t>(kIOReturnTimeout),timeout_us,
        []() {IOLockLock(g.lock);},
        []() {IOLockUnlock(g.lock);},
        [fence]() -> int32_t {
            uint32_t seen=0;
            const NativeAdrenoRingFence rc=g.ring->wait(fence,&g.clock,0,&seen);
            if(rc==NativeAdrenoRingFenceComplete)return static_cast<int32_t>(kIOReturnSuccess);
            if(rc==NativeAdrenoRingFenceTimeout)return static_cast<int32_t>(kIOReturnTimeout);
            return static_cast<int32_t>(kIOReturnIOError);
        },
        []() -> uint64_t {return g.clock.now_us(g.clock.cookie);},
        []() -> bool {return !g.clock.idle || g.clock.idle(g.clock.cookie)!=0;}));
}
