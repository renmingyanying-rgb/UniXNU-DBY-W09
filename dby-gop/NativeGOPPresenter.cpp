// SPDX-License-Identifier: BSD-2-Clause-Patent
// Transfer completed GPU pixels to actual firmware scanout. No CPU rendering,
// fabricated refresh event, Metal discovery or original display publication.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/task.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "NativeGOPWire.h"
extern "C" {
volatile uint32_t native_gop_ready,native_gop_failures;
unsigned gr_path[8];
extern unsigned dby39_reset_epoch,dby39_reset_ok;
unsigned dby39_retry[4]; // redelivered, failed, first rejected sequence, succeeded
extern unsigned dby_orientation;
extern unsigned dby34_flip[16],dby35_guard[9];
void dby35_stop(unsigned);
IOMemoryDescriptor *dby34_pair(IOMemoryMap *);
unsigned dby34_next();
bool dby34_commit(uint64_t,unsigned);
unsigned dby32_keys(unsigned *,char (*)[16]);
void dby32_painted(unsigned);
uint64_t dby37_pixels[10]; // packets, matched, mismatch, unstable, boundary, first error, page0, page1, first mismatch seq, malformed
uint64_t dby33_stage[9]; // epoch, tiled, scalar, prior, encode, commit, wait, last sequence, malformed
unsigned dby32_stats[6]; // extended waits, legacy skips, rotated offers, success, failure

volatile uint64_t native_gop_transfers,native_gop_bytes,native_gop_physical,native_gop_virtual;
volatile uint64_t native_gop_gpu_offers,native_gop_gpu_completions,native_gop_gpu_failures,native_gop_gpu_abandoned;
/* waitSwap: [0] calls, [1] timeouts, [2] the requested timeout of the last call (ms), [3] time the last timed-out call really waited (ns), [4] the shortest
 * and [5] the longest such wait (ns), [6] total ns waited in timed-out calls. A timed wait that returns long before its deadline shows here. */
volatile uint64_t native_gop_wait_stats[7];
/* The waits that ended without a swap, the newest 64: [0] microseconds since boot at the end, [1] ns waited | wake reason << 56 (0 deadline passed, 1 interrupted,
 * 2 any other result), [2] the waiting process | swap offered << 32 | swap delivered << 33 | online << 34 | requested timeout in ms << 40. The object waited
 * on is always the presenter's swap slot. native_gop_wait_reasons: [0] deadline, [1] interrupted, [2] other, [3] woken with a swap. */
volatile uint64_t native_gop_wait_ring[64][3];volatile uint32_t native_gop_wait_ring_count;volatile uint32_t native_gop_wait_reasons[4];
int proc_selfpid(void);
IOService *native_gop_presenter_create(void);
bool native_gop_gpu_offer(IOService *,void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);
void native_gop_presenter_set_source(IOService *presenter,IOService *nub);
// Provided by the display driver: finishes (status 0) or fails the swap that was offered.
void native_legacy_gpu_complete(void *display,int status);
}
class NativeGOPClient;
class NativeGOPPresenter;
static NativeGOPPresenter *gHandoff;   // the presenter in GPU mode: the hand-off entry points below reach it without the registry
class NativeGOPPresenter : public IOService {
    OSDeclareDefaultStructors(NativeGOPPresenter)
    friend class NativeGOPClient;
    IOMemoryMap *mapping=nullptr;
    IOLock *gate=nullptr;
    IOService *owner=nullptr;
    NGPMode mode={};
    bool online=false;
    IOService *memorySource=nullptr;
    // GPU hand-off (fb-gpu=1): one offered frame at a time, from the display driver to the privileged client.
    bool gpuMode=false,gpuClient=false,rotationClient=false;
    bool committing=false;
    void *session=nullptr;
    unsigned paintMode=0,targetVersion=2;
    struct {bool offered,delivered;uint64_t sequence;void *display;IOMemoryDescriptor *memory;IOMemoryMap *map;
            uint64_t stride;uint32_t width,height,format;} swap={};
    uint64_t swapSequence=0;
    unsigned epoch39=0;
    bool retried39=false;
    // The compositor swaps the same few surfaces. Each one's mapping into the client stays here under an id (NGPSwap reserved), so the client
    // keeps its GPU import of those pages and neither side maps 12000 scattered pages again per frame (untagged-203fd45bf: a half-float
    // frame's import and mapping took most of its 22 ms commit-to-complete). The client keeps fewer imports (4) than these mappings.
    struct Kept {IOMemoryDescriptor *memory;IOMemoryMap *map;task_t task;uint32_t id;uint64_t used;};
    static constexpr unsigned kKept=6;
    Kept kept[kKept]={};
    uint32_t keptId=0;uint64_t keptUse=0;
    void dropKept();
    IOReturn waitSwap(void *,task_t,uint64_t timeoutMs,NGPSwap *,NGPRotate *extended=nullptr);
    IOReturn completeSwap(void *client,uint64_t sequence,int status,const NGPStage33 *stage=nullptr,const NGPCheck37 *check=nullptr);
    void abandonSwap(void *client=nullptr);
public:
    void setMemorySource(IOService *source) {memorySource=source;}
    static IOReturn handoffCall(void *client,uint32_t op,task_t task,const void *in,size_t inSize,void *out,size_t outSize);
    static IOMemoryDescriptor *handoffMemory();
    bool offer(void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);
private:
    IOReturn transfer(task_t,const NGPPresent &,NGPTransfer *);
public:
    bool start(IOService *) override;
    void stop(IOService *) override;
    void free() override;
    bool handleOpen(IOService *client,IOOptionBits,void *) override {if(owner)return false;owner=client;return true;}
    void handleClose(IOService *client,IOOptionBits) override {if(owner==client)owner=nullptr;}
    bool handleIsOpen(const IOService *client) const override {return client?owner==client:owner!=nullptr;}
    IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **) override;
};
class NativeGOPClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeGOPClient)
    NativeGOPPresenter *controller=nullptr;
    task_t task=TASK_NULL;
    bool opened=false;
    static IOReturn modeAction(OSObject *,void *,IOExternalMethodArguments *);
    static IOReturn presentAction(OSObject *,void *,IOExternalMethodArguments *);
    static IOReturn waitAction(OSObject *,void *,IOExternalMethodArguments *);
    static IOReturn completeAction(OSObject *,void *,IOExternalMethodArguments *);
public:
    bool initWithTask(task_t,void *,UInt32,OSDictionary *) override;
    bool start(IOService *) override;
    void stop(IOService *) override;
    void free() override;
    IOReturn clientClose() override {terminate();return kIOReturnSuccess;}
    IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch *,OSObject *,void *) override;
    IOReturn clientMemoryForType(UInt32,IOOptionBits *,IOMemoryDescriptor **) override;
};
OSDefineMetaClassAndStructors(NativeGOPPresenter,IOService)
OSDefineMetaClassAndStructors(NativeGOPClient,IOUserClient)
IOService *native_gop_presenter_create(void) {return new NativeGOPPresenter;}
bool NativeGOPPresenter::start(IOService *provider) {
    if(!IOService::start(provider))return false;
    PE_Video video={};
    if(PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height ||
       video.v_width>16384 || video.v_height>16384 || video.v_depth!=32 || video.v_rotate ||
       video.v_rowBytes<video.v_width*4 || video.v_rowBytes>UINT64_MAX/video.v_height)return false;
    // The hand-off presenter is attached away from the display subsystem's node (the original display code enumerates that node's children),
    // so the framebuffer memory comes from the node it names instead of its provider.
    mapping=(memorySource?memorySource:provider)->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
    if(!mapping || !mapping->getVirtualAddress() || mapping->getPhysicalAddress()!=video.v_baseAddr ||
       mapping->getLength()!=video.v_rowBytes*video.v_height)return false;
    gate=IOLockAlloc();if(!gate)return false;
    {unsigned v=0;PE_parse_boot_argn("fb-gpu",&v,sizeof v);gpuMode=(v==1);}
    mode={NGP_VERSION,NGP_BGRX8888,video.v_width,video.v_height,video.v_rowBytes,mapping->getLength()};
    native_gop_physical=mapping->getPhysicalAddress();native_gop_virtual=mapping->getVirtualAddress();
    online=true;native_gop_ready=1;if(gpuMode)gHandoff=this;registerService();return true;
}
void NativeGOPPresenter::stop(IOService *provider) {
    if(gHandoff==this)gHandoff=nullptr;
    if(gate)IOLockLock(gate);online=false;native_gop_ready=0;if(gate){IOLockWakeup(gate,&swap,false);IOLockUnlock(gate);}
    abandonSwap();
    IOService::stop(provider);
}
void NativeGOPPresenter::free() {
    OSSafeReleaseNULL(mapping);if(gate){IOLockFree(gate);gate=nullptr;}IOService::free();
}
IOReturn NativeGOPPresenter::transfer(task_t task,const NGPPresent &q,NGPTransfer *result) {
    if(gpuMode)return kIOReturnUnsupported;   // in GPU mode no CPU copy exists, not even on request
    if(!q.address || q.bytes!=mode.bytes || q.width!=mode.width || q.height!=mode.height ||
       q.stride!=mode.stride || q.format!=mode.format || q.address>UINT64_MAX-q.bytes)return kIOReturnBadArgument;
    IOMemoryDescriptor *input=IOMemoryDescriptor::withAddressRange(q.address,q.bytes,kIODirectionIn,task);
    if(!input)return kIOReturnNoMemory;
    IOReturn status=input->prepare(kIODirectionIn);
    if(status==kIOReturnSuccess) {
        IOLockLock(gate);
        if(!online)status=kIOReturnNotReady;
        else if(input->readBytes(0,reinterpret_cast<void *>(mapping->getVirtualAddress()),q.bytes)!=q.bytes)status=kIOReturnUnderrun;
        else {
            __asm__ volatile("dsb oshst" ::: "memory");
            native_gop_transfers=native_gop_transfers+1;result->sequence=native_gop_transfers;
            result->bytes=q.bytes;native_gop_bytes=native_gop_bytes+q.bytes;
        }
        IOLockUnlock(gate);
        IOReturn completion=input->complete(kIODirectionIn);if(status==kIOReturnSuccess)status=completion;
    }
    input->release();if(status!=kIOReturnSuccess)__atomic_fetch_add(&native_gop_failures,1,__ATOMIC_RELAXED);return status;
}
// The display driver offers a finished frame. Accepted only while the privileged GPU client is alive and waiting for work; otherwise the
// display driver keeps its own path (counted by it as a fallback).
bool NativeGOPPresenter::offer(void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format) {
    if(!gpuMode || !memory || !display || !gate){__atomic_fetch_add(&gr_path[7],1u,__ATOMIC_RELAXED);return false;}
    IOLockLock(gate);
    if(dby_orientation && __atomic_load_n(dby35_guard+1,__ATOMIC_ACQUIRE)){
        __atomic_fetch_add(dby35_guard+7,1u,__ATOMIC_RELAXED);
        IOLockUnlock(gate);return false;
    }
    if(dby_orientation && !rotationClient){
        __atomic_fetch_add(dby32_stats+1,1u,__ATOMIC_RELAXED);
        IOLockUnlock(gate);return false;
    }
    bool accepted=online && gpuClient && !swap.offered;
    if(!accepted)__atomic_fetch_add(&gr_path[!online?4u:!gpuClient?5u:6u],1u,__ATOMIC_RELAXED);
    if(accepted) {
        if(dby_orientation)__atomic_fetch_add(dby32_stats+2,1u,__ATOMIC_RELAXED);
        memory->retain();
        retried39=false;
        swap={true,false,++swapSequence,display,memory,nullptr,stride,width,height,format};
        native_gop_gpu_offers=native_gop_gpu_offers+1;
        IOLockWakeup(gate,&swap,false);
    }
    IOLockUnlock(gate);return accepted;
}
IOReturn NativeGOPPresenter::waitSwap(void *client,task_t task,uint64_t timeoutMs,NGPSwap *out,NGPRotate *extended) {
    if(!gpuMode)return kIOReturnUnsupported;
    if(timeoutMs>1000)timeoutMs=1000;
    uint64_t deadline;clock_interval_to_deadline((uint32_t)timeoutMs,kMillisecondScale,&deadline);
    const uint64_t began=mach_absolute_time();
    native_gop_wait_stats[0]=native_gop_wait_stats[0]+1;native_gop_wait_stats[2]=timeoutMs;
    IOLockLock(gate);
    if(dby_orientation && !extended && (rotationClient || swap.offered)){
        IOLockUnlock(gate);return kIOReturnUnsupported;
    }
    if(session && session!=client){IOLockUnlock(gate);return kIOReturnExclusiveAccess;}
    session=client;
    if(extended){
        rotationClient=true;
        __atomic_fetch_add(dby32_stats,1u,__ATOMIC_RELAXED);
    }
    gpuClient=true;
    while(online && session==client && (!swap.offered || swap.delivered)) {
        const wait_result_t woke=IOLockSleepDeadline(gate,&swap,deadline,THREAD_ABORTSAFE);
        if(woke!=THREAD_AWAKENED) {
            const uint64_t state=(uint64_t)swap.offered<<32|(uint64_t)swap.delivered<<33|(uint64_t)online<<34|timeoutMs<<40;
            IOLockUnlock(gate);
            uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-began,&ns);
            const unsigned reason=woke==THREAD_TIMED_OUT?0:woke==THREAD_INTERRUPTED?1:2;
            native_gop_wait_reasons[reason]=native_gop_wait_reasons[reason]+1;
            if(ns>=100000000ull) {
                uint64_t end=0;absolutetime_to_nanoseconds(mach_absolute_time(),&end);
                const uint32_t n=native_gop_wait_ring_count;volatile uint64_t *at=native_gop_wait_ring[n&63];
                at[0]=end/1000;at[1]=ns|(uint64_t)reason<<56;at[2]=state|(uint32_t)proc_selfpid();
                native_gop_wait_ring_count=n+1;
            }
            native_gop_wait_stats[1]=native_gop_wait_stats[1]+1;native_gop_wait_stats[3]=ns;
            if(!native_gop_wait_stats[4] || ns<native_gop_wait_stats[4])native_gop_wait_stats[4]=ns;
            if(ns>native_gop_wait_stats[5])native_gop_wait_stats[5]=ns;
            native_gop_wait_stats[6]=native_gop_wait_stats[6]+ns;
            return kIOReturnTimeout;
        }
    }
    if(!online || session!=client) {IOLockUnlock(gate);return kIOReturnNotReady;}
    native_gop_wait_reasons[3]=native_gop_wait_reasons[3]+1;
    if(dby_orientation && !extended){IOLockUnlock(gate);return kIOReturnUnsupported;}
    // Only a fully initialized ring may supply the generation for this job.
    epoch39=__atomic_load_n(&dby39_reset_ok,__ATOMIC_ACQUIRE);
    swap.delivered=true;
    IOMemoryDescriptor *memory=swap.memory;memory->retain();
    const uint64_t sequence=swap.sequence,stride=swap.stride;const uint32_t width=swap.width,height=swap.height,format=swap.format;
    IOMemoryMap *map=nullptr;uint32_t id=0;
    for(Kept &k:kept)if(k.map && k.memory==memory && k.task==task && k.map->getLength()==memory->getLength()) {
        map=k.map;map->retain();id=k.id;k.used=++keptUse;break;
    }
    IOLockUnlock(gate);
    // The frame's pages go into the client's task here, writable like any import (the GPU maps them for reading; the kernel pins and maintains them).
    if(!map) {
        map=memory->createMappingInTask(task,0,kIOMapAnywhere);
        if(map && map->getVirtualAddress()) {
            IOLockLock(gate);
            Kept *victim=&kept[0];
            for(Kept &k:kept) {if(!k.map) {victim=&k;break;} if(k.used<victim->used)victim=&k;}
            Kept old=*victim;
            memory->retain();map->retain();task_reference(task);
            id=++keptId;if(!id)id=++keptId;
            *victim={memory,map,task,id,++keptUse};
            IOLockUnlock(gate);
            OSSafeReleaseNULL(old.map);OSSafeReleaseNULL(old.memory);if(old.task)task_deallocate(old.task);
        }
    }
    memory->release();
    IOLockLock(gate);
    if(!map || !map->getVirtualAddress() || !swap.offered || swap.sequence!=sequence) {
        const bool current=swap.offered && swap.delivered && swap.sequence==sequence;
        IOLockUnlock(gate);OSSafeReleaseNULL(map);
        if(current){
            IOReturn rc=completeSwap(client,sequence,kIOReturnNoMemory);
            if(rc!=kIOReturnSuccess)return rc;
        }
        return current?kIOReturnNoMemory:kIOReturnAborted;
    }
    swap.map=map;
    if(extended){
        extended->rot=dby_orientation;
        targetVersion=extended->rot?dby34_next():2;
        if(!targetVersion){
            IOLockUnlock(gate);
            return completeSwap(client,sequence,kIOReturnIOError);
        }
        extended->version=targetVersion;
        if(extended->rot){
            paintMode=dby32_keys(&extended->keys.usb,extended->keys.panel);
            extended->keys.mode=paintMode;
        }
    }
    out->sequence=sequence;out->address=map->getVirtualAddress();out->bytes=map->getLength();out->stride=stride;
    out->width=width;out->height=height;out->format=format;out->reserved=id;
    IOLockUnlock(gate);return kIOReturnSuccess;
}
IOReturn NativeGOPPresenter::completeSwap(void *client,uint64_t sequence,int status,const NGPStage33 *stage,const NGPCheck37 *check) {
    IOLockLock(gate);
    if(committing || client!=session || !swap.offered || !swap.delivered || swap.sequence!=sequence) {IOLockUnlock(gate);return kIOReturnBadArgument;}
    if(stage){
        const unsigned block=stage->done.reserved&255;
        const unsigned target=stage->done.reserved>>8;
        if(target!=(targetVersion==2?0:targetVersion))status=kIOReturnBadArgument;
        if(!dby_orientation || status || (block!=1 && block!=4) ||
           stage->prior>60000000 || stage->encode>60000000 ||
           stage->commit>60000000 || stage->wait>60000000){
            __atomic_fetch_add(dby33_stage+8,1ULL,__ATOMIC_RELAXED);
            status=kIOReturnBadArgument;
        }else{
            if(targetVersion!=2 && epoch39!=__atomic_load_n(&dby39_reset_epoch,__ATOMIC_ACQUIRE)) {
                unsigned zero=0;
                __atomic_compare_exchange_n(dby39_retry+2,&zero,unsigned(sequence),false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
                if(!retried39 && online && !__atomic_load_n(dby35_guard+1,__ATOMIC_ACQUIRE) &&
                   __atomic_load_n(&dby39_reset_ok,__ATOMIC_ACQUIRE)==__atomic_load_n(&dby39_reset_epoch,__ATOMIC_ACQUIRE)) {
                    // No flip or callback for work cancelled by a reset. Keep the
                    // source pinned and reject duplicate completions of the old id.
                    auto *stale=swap.map;swap.map=nullptr;swap.delivered=false;
                    swap.sequence=++swapSequence;targetVersion=2;retried39=true;
                    __atomic_fetch_add(dby39_retry,1u,__ATOMIC_RELAXED);
                    IOLockWakeup(gate,&swap,false);
                    IOLockUnlock(gate);
                    OSSafeReleaseNULL(stale);
                    return kIOReturnNotReady;
                }
                status=kIOReturnAborted;
                __atomic_fetch_add(dby39_retry+1,1u,__ATOMIC_RELAXED);
            }else{
            if(check){
                auto add=[](unsigned i,uint64_t n){__atomic_fetch_add(dby37_pixels+i,n,__ATOMIC_RELAXED);};
                auto first=[](unsigned i,uint64_t n){
                    uint64_t zero=0;
                    __atomic_compare_exchange_n(dby37_pixels+i,&zero,n,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
                };
                add(1,check->same);add(2,check->bad);add(3,check->unstable);
                if(check->error){add(4,1);first(5,check->error);}
                if(check->bad)first(8,sequence);
                add(6+target-34,1);
                __atomic_fetch_add(dby37_pixels,1ULL,__ATOMIC_RELEASE);
            }
            // Single writer under gate. An overlapping diagnostic read reports busy.
            __atomic_fetch_add(dby33_stage,1ULL,__ATOMIC_SEQ_CST);
            __atomic_fetch_add(dby33_stage+(block==4?1:2),1ULL,__ATOMIC_RELAXED);
            const uint64_t times[]={stage->prior,stage->encode,stage->commit,stage->wait};
            for(unsigned i=0;i<4;++i)__atomic_fetch_add(dby33_stage+3+i,times[i],__ATOMIC_RELAXED);
            __atomic_store_n(dby33_stage+7,sequence,__ATOMIC_RELAXED);
            __atomic_fetch_add(dby33_stage,1ULL,__ATOMIC_RELEASE);
            }
        }
    }
    if(targetVersion!=2){
        if(!stage || status){
            __atomic_fetch_add(dby34_flip+15,1u,__ATOMIC_RELAXED);
            __atomic_fetch_add(dby35_guard+3,1u,__ATOMIC_RELAXED);
            dby35_stop(1);
            status=kIOReturnError;
        }else{
            // Keep the swap exclusive and both references pinned across the unlocked wait.
            committing=true;
            const unsigned target=targetVersion;
            IOLockUnlock(gate);
            bool latched=dby34_commit(sequence,target);
            IOLockLock(gate);
            committing=false;
            if(!latched)status=kIOReturnIOError;
        }
    }
    targetVersion=2;
    auto done=swap;swap={};
    if(dby_orientation){
        __atomic_fetch_add(dby32_stats+(status?4:3),1u,__ATOMIC_RELAXED);
        if(!status && retried39)__atomic_fetch_add(dby39_retry+3,1u,__ATOMIC_RELAXED);
        if(!status)dby32_painted(paintMode);
    }
    IOLockUnlock(gate);
    OSSafeReleaseNULL(done.map);done.memory->release();
    if(status)__atomic_fetch_add(&native_gop_gpu_failures,1,__ATOMIC_RELAXED);
    else native_gop_gpu_completions=native_gop_gpu_completions+1;
    native_legacy_gpu_complete(done.display,status);
    return status?IOReturn(status):kIOReturnSuccess;
}
// The client went away with a frame outstanding: the display driver is told it failed, so it can use its own path instead of waiting forever.
// The kept mappings go with the client (its task's mappings, the surfaces they hold).
void NativeGOPPresenter::dropKept() {
    if(!gate)return;
    Kept all[kKept];
    IOLockLock(gate);
    for(unsigned i=0;i<kKept;++i){all[i]=kept[i];kept[i]={};}
    IOLockUnlock(gate);
    for(Kept &k:all){OSSafeReleaseNULL(k.map);OSSafeReleaseNULL(k.memory);if(k.task)task_deallocate(k.task);}
}
void NativeGOPPresenter::abandonSwap(void *client) {
    if(!gate)return;
    IOLockLock(gate);
    if(client && session!=client){IOLockUnlock(gate);return;}
    session=nullptr;
    gpuClient=false;rotationClient=false;
    IOLockWakeup(gate,&swap,false);
    if(committing){
        __atomic_fetch_add(dby35_guard+8,1u,__ATOMIC_RELAXED);
        IOLockUnlock(gate);
        dropKept();
        return; // the committing thread alone owns completion
    }
    if(swap.delivered && targetVersion!=2){
        __atomic_fetch_add(dby35_guard+4,1u,__ATOMIC_RELAXED);
        dby35_stop(2);
    }
    targetVersion=2;
    auto done=swap;swap={};
    IOLockUnlock(gate);
    dropKept();
    if(!done.offered)return;
    OSSafeReleaseNULL(done.map);if(done.memory)done.memory->release();
    __atomic_fetch_add(&native_gop_gpu_abandoned,1,__ATOMIC_RELAXED);
    native_legacy_gpu_complete(done.display,kIOReturnAborted);
}
extern "C" void native_gop_presenter_set_source(IOService *presenter,IOService *nub) {
    if(NativeGOPPresenter *p=OSDynamicCast(NativeGOPPresenter,presenter))p->setMemorySource(nub);
}
extern "C" bool native_gop_gpu_offer(IOService *presenter,void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format) {
    NativeGOPPresenter *p=OSDynamicCast(NativeGOPPresenter,presenter);
    return p && p->offer(display,memory,stride,width,height,format);
}
// Entry points for the GPU client that reaches the hand-off through an already admitted connection (the Adreno accelerator's user client, which
// the original sandbox profiles allow where they do not allow this service): op 0 mode, 2 wait for a frame, 3 complete it (the NGP_METHOD_*
// numbers). Same checks as the service's own methods; sizes are the wire records'.
IOReturn NativeGOPPresenter::handoffCall(void *client,uint32_t op,task_t task,const void *in,size_t inSize,void *out,size_t outSize) {
    NativeGOPPresenter *p=gHandoff;
    if(!p || !p->gpuMode || !p->online)return kIOReturnNotReady;
    if(op==0x3500){p->abandonSwap(client);return kIOReturnSuccess;}
    switch(op) {
    case NGP_METHOD_MODE:
        if(inSize || !out || outSize!=sizeof(NGPMode))return kIOReturnBadArgument;
        memcpy(out,&p->mode,sizeof(NGPMode));return kIOReturnSuccess;
    case NGP_METHOD_WAIT_SWAP: {
        if(in && inSize==sizeof(NGPWait) && out && outSize==sizeof(NGPRotate)){
            NGPWait q={};NGPRotate job={};memcpy(&q,in,sizeof q);
            IOReturn rc=p->waitSwap(client,task,q.timeout_ms,&job.swap,&job);
            if(rc==kIOReturnSuccess)memcpy(out,&job,sizeof job);
            return rc;
        }
        if(!in || inSize!=sizeof(NGPWait) || !out || outSize!=sizeof(NGPSwap))return kIOReturnBadArgument;
        NGPWait q={};NGPSwap swap={};memcpy(&q,in,sizeof(q));
        IOReturn status=p->waitSwap(client,task,q.timeout_ms,&swap);
        if(status==kIOReturnSuccess)memcpy(out,&swap,sizeof(swap));return status;
    }
    case NGP_METHOD_COMPLETE_SWAP: {
        if(in && inSize==sizeof(NGPStage37) && !outSize){
            NGPStage37 t={};memcpy(&t,in,sizeof t);
            if(!ngpCheck37Valid(t)){
                __atomic_fetch_add(dby37_pixels+9,1ULL,__ATOMIC_RELAXED);
                return kIOReturnBadArgument;
            }
            return p->completeSwap(client,t.timing.done.sequence,0,&t.timing,&t.check);
        }
        if(in && inSize==sizeof(NGPStage33) && !outSize){
            NGPStage33 t={};memcpy(&t,in,sizeof t);
            return p->completeSwap(client,t.done.sequence,(int)t.done.status,&t);
        }
        if(!in || inSize!=sizeof(NGPComplete) || outSize)return kIOReturnBadArgument;
        NGPComplete q={};memcpy(&q,in,sizeof(q));
        return p->completeSwap(client,q.sequence,(int)q.status);
    }
    default:return kIOReturnUnsupported;
    }
}
// The scanout as a writable, retained descriptor (GPU mode only); the caller maps it into its task.
IOMemoryDescriptor *NativeGOPPresenter::handoffMemory() {
    NativeGOPPresenter *p=gHandoff;
    if(!p || !p->gpuMode || !p->online || !p->mapping)return nullptr;
    if(__atomic_load_n(dby35_guard+1,__ATOMIC_ACQUIRE))return nullptr;
    if(auto *dual=dby34_pair(p->mapping))return dual;
    if(__atomic_load_n(dby35_guard,__ATOMIC_ACQUIRE))return nullptr;
    IOMemoryDescriptor *memory=p->mapping->getMemoryDescriptor();
    if(memory)memory->retain();
    return memory;
}
extern "C" IOReturn native_gop_handoff_call(void *client,uint32_t op,task_t task,const void *in,size_t inSize,void *out,size_t outSize) {
    return NativeGOPPresenter::handoffCall(client,op,task,in,inSize,out,outSize);
}
extern "C" IOMemoryDescriptor *native_gop_handoff_memory(void) {return NativeGOPPresenter::handoffMemory();}
IOReturn NativeGOPPresenter::newUserClient(task_t task,void *security,UInt32 type,OSDictionary *properties,IOUserClient **out) {
    if(!out || type)return kIOReturnBadArgument;
    *out=nullptr;NativeGOPClient *client=new NativeGOPClient;if(!client)return kIOReturnNoMemory;
    bool attached=false;
    if(!client->initWithTask(task,security,type,properties) || !(attached=client->attach(this)) || !client->start(this)) {
        if(attached)client->detach(this);client->release();return kIOReturnNotOpen;
    }
    *out=client;return kIOReturnSuccess;
}
bool NativeGOPClient::initWithTask(task_t ownerTask,void *security,UInt32 type,OSDictionary *properties) {
    if(!ownerTask || type || clientHasPrivilege(security,kIOClientPrivilegeAdministrator)!=kIOReturnSuccess ||
       !IOUserClient::initWithTask(ownerTask,security,type,properties))return false;
    task=ownerTask;task_reference(task);return true;
}
bool NativeGOPClient::start(IOService *provider) {
    controller=OSDynamicCast(NativeGOPPresenter,provider);
    if(!controller || !IOUserClient::start(provider))return false;
    opened=controller->open(this);return opened;
}
void NativeGOPClient::stop(IOService *provider) {
    if(opened){if(controller)controller->abandonSwap(this);controller->close(this);opened=false;}controller=nullptr;IOUserClient::stop(provider);
}
void NativeGOPClient::free() {if(task){task_deallocate(task);task=TASK_NULL;}IOUserClient::free();}
IOReturn NativeGOPClient::modeAction(OSObject *target,void *,IOExternalMethodArguments *a) {
    NativeGOPClient *client=OSDynamicCast(NativeGOPClient,target);
    if(!client || !client->opened || !client->controller)return kIOReturnNotOpen;
    if(a->structureOutputDescriptor || !a->structureOutput)return kIOReturnUnsupported;
    memcpy(a->structureOutput,&client->controller->mode,sizeof(NGPMode));return kIOReturnSuccess;
}
IOReturn NativeGOPClient::presentAction(OSObject *target,void *,IOExternalMethodArguments *a) {
    NativeGOPClient *client=OSDynamicCast(NativeGOPClient,target);
    if(!client || !client->opened || !client->controller)return kIOReturnNotOpen;
    if(a->structureInputDescriptor || a->structureOutputDescriptor || !a->structureInput || !a->structureOutput)return kIOReturnUnsupported;
    NGPPresent q={};NGPTransfer result={};memcpy(&q,a->structureInput,sizeof(q));
    IOReturn status=client->controller->transfer(client->task,q,&result);
    if(status==kIOReturnSuccess)memcpy(a->structureOutput,&result,sizeof(result));return status;
}
IOReturn NativeGOPClient::waitAction(OSObject *target,void *,IOExternalMethodArguments *a) {
    NativeGOPClient *client=OSDynamicCast(NativeGOPClient,target);
    if(!client || !client->opened || !client->controller)return kIOReturnNotOpen;
    if(a->structureInputDescriptor || a->structureOutputDescriptor || !a->structureInput || !a->structureOutput)return kIOReturnUnsupported;
    NGPWait q={};NGPSwap swap={};memcpy(&q,a->structureInput,sizeof(q));
    IOReturn status=client->controller->waitSwap(client,client->task,q.timeout_ms,&swap);
    if(status==kIOReturnSuccess)memcpy(a->structureOutput,&swap,sizeof(swap));return status;
}
IOReturn NativeGOPClient::completeAction(OSObject *target,void *,IOExternalMethodArguments *a) {
    NativeGOPClient *client=OSDynamicCast(NativeGOPClient,target);
    if(!client || !client->opened || !client->controller)return kIOReturnNotOpen;
    if(a->structureInputDescriptor || a->structureOutputDescriptor || !a->structureInput)return kIOReturnUnsupported;
    NGPComplete q={};memcpy(&q,a->structureInput,sizeof(q));
    return client->controller->completeSwap(client,q.sequence,(int)q.status);
}
IOReturn NativeGOPClient::externalMethod(uint32_t selector,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *) {
    static const IOExternalMethodDispatch methods[]={{modeAction,0,0,0,sizeof(NGPMode)},
                                                    {presentAction,0,sizeof(NGPPresent),0,sizeof(NGPTransfer)},
                                                    {waitAction,0,sizeof(NGPWait),0,sizeof(NGPSwap)},
                                                    {completeAction,0,sizeof(NGPComplete),0,0}};
    if(selector>=4)return kIOReturnUnsupported;
    return IOUserClient::externalMethod(selector,a,const_cast<IOExternalMethodDispatch *>(methods+selector),this,nullptr);
}
IOReturn NativeGOPClient::clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) {
    if(type>NGP_MEMORY_SCANOUT_RW || !options || !memory)return kIOReturnBadArgument;
    *memory=nullptr;if(!opened || !controller || !controller->online)return kIOReturnNotReady;
    // Type 1: the scanout itself, writable, for the GPU to write; only in GPU mode, where no CPU copy exists.
    if(type==NGP_MEMORY_SCANOUT_RW && (!controller->gpuMode || dby_orientation))return kIOReturnUnsupported;
    *memory=controller->mapping->getMemoryDescriptor();if(!*memory)return kIOReturnNoMemory;
    (*memory)->retain();if(type!=NGP_MEMORY_SCANOUT_RW)*options|=kIOMapReadOnly;return kIOReturnSuccess;
}
