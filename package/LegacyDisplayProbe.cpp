// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded offline original lifecycle instrument; no desktop claim.
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSData.h>
#include <kern/task.h>
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#endif
#include <sys/proc.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
// SM8250 linear VIG scanout. Caller serializes access and pins both
// translations for the full lifetime, including uncertain latch states.

#include <stdint.h>
struct DbyLinear34 {
    enum Error : unsigned { Ok, Busy, BadRoute, BadBuffer, NoClock, Changed,
        FlushBusy, BadFence, Timeout, CounterReset, LatchedAddressMismatch, Frozen };
    struct Surface { uint64_t iova, bytes; };
    struct Route {
        unsigned vigMask, ctl, intf, stride, height;
        unsigned size[2], xy[2], format, active, layer[2];
    };
    unsigned front=0, pending=2, firstError=0, lastError=0, failures=0;
    uint64_t submitted=0, latched=0, retired=0, lastSequence=0;
    bool frozen=false;
    uint64_t submitUs=0,clearUs=0,edgeUs[2]={},addressUs=0,retireUs=0;
    static constexpr unsigned pipe(unsigned i){return 0x4000+0x2000*i;}
    Error fail(Error why){
        if(!failures)firstError=why;
        ++failures;lastError=why;
        if(pending!=2)frozen=true;
        return why;
    }
    template<class Hardware>
    Error flip(Hardware &hw,const Route &r,const Surface (&s)[2],unsigned dst,uint64_t seq,bool gpuDone){
        if(frozen)return fail(Frozen);
        if(pending!=2 || dst>1 || dst==front)return fail(Busy);
        if(!gpuDone || seq<=lastSequence)return fail(BadFence);
        if((r.vigMask!=1 && r.vigMask!=3) || r.ctl>1 || r.intf>1 ||
           r.stride<6400 || r.stride>65535 || (r.stride&15) || r.height!=2560 ||
           !r.active || !r.format || !r.size[0] || (r.vigMask==3 && !r.size[1]))return fail(BadRoute);
        const uint64_t bytes=uint64_t(r.stride)*r.height;
        for(auto &a:s)
            if(!a.iova || (a.iova&15) || a.iova>0x100000000ull-bytes || a.bytes<bytes)return fail(BadBuffer);
        if(s[0].iova+bytes>s[1].iova && s[1].iova+bytes>s[0].iova)return fail(BadBuffer);
        const unsigned ctl=0x1000+r.ctl*0x200, intf=0x6a800+r.intf*0x800;
        if(!hw.live())return fail(NoClock);
        if(hw.rd(0)!=0x60000000 || hw.rd(ctl+0xf4)!=r.active ||
           hw.rd(ctl)!=r.layer[0] || hw.rd(ctl+4)!=r.layer[1] ||
           !(hw.rd(intf)&1))return fail(Changed);
        if(hw.rd(ctl+0x18))return fail(FlushBusy);
        for(unsigned i=0;i<2;++i)if(r.vigMask&(1u<<i)){
            unsigned p=pipe(i);
            if(hw.rd(p)!=r.size[i] || hw.rd(p+8)!=r.xy[i] || hw.rd(p+0x14)!=s[front].iova ||
               hw.rd(p+0x24)!=r.stride || hw.rd(p+0x30)!=r.format)return fail(Changed);
        }
        clearUs=edgeUs[0]=edgeUs[1]=addressUs=retireUs=0;
        pending=dst;lastSequence=seq;
        hw.barrier();
        for(unsigned i=0;i<2;++i)if(r.vigMask&(1u<<i))
            hw.wr(pipe(i)+0x14,uint32_t(s[dst].iova));
        hw.barrier();
        hw.wr(ctl+0x18,r.vigMask);
        hw.barrier();
        ++submitted;
        submitUs=hw.us();
        if(!hw.live())return fail(NoClock);
        // Post-doorbell sample. Edges already seen with FLUSH busy cannot retire a page.
        const unsigned lanes=r.vigMask==3?2:1;
        unsigned base[2]={},last[2]={};
        for(unsigned i=0;i<lanes;i++)base[i]=last[i]=hw.rd(intf+0xac+i*0x800);
        hw.barrier();
        do{
            hw.pause();
            if(!hw.live())return fail(NoClock);
            if(hw.us()-submitUs>=50000)return fail(Timeout);
            const unsigned mask=hw.rd(ctl+0x18);
            if(mask&~r.vigMask)return fail(Changed);
            if(!mask && !clearUs)clearUs=hw.us();
            if(mask && clearUs)return fail(FlushBusy);
            bool both=true;
            for(unsigned i=0;i<lanes;i++){
                unsigned now=hw.rd(intf+0xac+i*0x800);
                if(now-last[i]>16 || now-base[i]>16)return fail(CounterReset);
                last[i]=now;
                if(mask)base[i]=now;
                if(now==base[i])both=false;
                else if(!edgeUs[i])edgeUs[i]=hw.us();
            }
            if(mask || !both)continue;
            hw.barrier();
            if(hw.rd(ctl+0x18) || hw.rd(ctl+0xf4)!=r.active ||
               hw.rd(ctl)!=r.layer[0] || hw.rd(ctl+4)!=r.layer[1])return fail(Changed);
            for(unsigned i=0;i<2;++i)if((r.vigMask&(1u<<i)) && hw.rd(pipe(i)+0x14)!=s[dst].iova)
                return fail(LatchedAddressMismatch);
            hw.barrier();
            addressUs=hw.us();
            if(!hw.live())return fail(NoClock);
            if(hw.us()-submitUs>=50000)return fail(Timeout);
            front=pending;pending=2;++latched;++retired;lastError=Ok;
            retireUs=hw.us();
            return Ok;
        }while(hw.us()-submitUs<50000);
        return fail(Timeout);
    }
};

#include "DbyRotation.h"
#include "DbyUsbPanel.h"
extern "C" {
extern int dby_usb_owner_cpu;
extern int dby_usb_ready;
int dby38_flush(void);
void dby_usb_report(const struct qcom_usb_debug_status *);
extern processor_t cpu_to_processor(int);
extern processor_t thread_bind(processor_t);
unsigned dby_orientation=0;
unsigned dby_usb_indicator=0;
static uint32_t *dbyStage,*dbyPrevious;
static uintptr_t dbyLastGop;
// frames, written pixels, skipped pixels, forced full, no shadow, first failure.
uint64_t dby26_damage[6];
unsigned dby26_invalidate,dby26_skip[4];
static void dby26_fault(unsigned reason){
 uint64_t zero=0;
 __atomic_compare_exchange_n(&dby26_damage[5],&zero,(uint64_t)reason,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
}
static unsigned dbyStride,dbyW,dbyH;
int dby_logical_video(PE_Video *v);
uintptr_t dby_destination(uintptr_t va);
bool dby_landscape_init(PE_Video *v);
bool dby_landscape_init(PE_Video *v){
 unsigned arg=0;
 if(!PE_parse_boot_argn("dby-l",&arg,sizeof(arg)) || (arg!=1 && arg!=2))return true;
 if(!v || v->v_width>=v->v_height || v->v_width<720 || v->v_height>4096 || v->v_depth!=32 || v->v_rotate ||
    v->v_rowBytes%4 || v->v_rowBytes<v->v_width*4 || v->v_rowBytes>32768)return true;
 if(!dbyStage){
    unsigned bytes=(unsigned)v->v_height*(unsigned)v->v_width*4u;
    auto *buf=static_cast<uint32_t *>(IOMallocAligned(bytes,16384));
    if(!buf)return true;
    bzero(buf,bytes);
    dbyW=(unsigned)v->v_height;dbyH=(unsigned)v->v_width;dbyStride=(unsigned)v->v_rowBytes/4;
    dbyPrevious=static_cast<uint32_t *>(IOMallocAligned(bytes,16384));
    if(!dbyPrevious)dby26_fault(1);
    dbyStage=buf;
    __atomic_store_n(&dby_orientation,arg,__ATOMIC_RELEASE);
 }
 if(v->v_width!=dbyH||v->v_height!=dbyW||v->v_rowBytes!=dbyStride*4u)return false;
 v->v_width=dbyW;v->v_height=dbyH;v->v_rowBytes=dbyW*4;
 return true;
}
int dby_logical_video(PE_Video *v){
 int rc=PE_current_console(v);
 if(rc||!dbyStage)return rc;
 if(v->v_width!=dbyH||v->v_height!=dbyW||v->v_rowBytes!=dbyStride*4u)return -1;
 v->v_width=dbyW;v->v_height=dbyH;v->v_rowBytes=dbyW*4;
 return 0;
}
uintptr_t dby_destination(uintptr_t va){return dbyStage?(uintptr_t)dbyStage:va;}
}
static uint64_t probeNowUs(void);
static DbyUsbPanel dbyUsbPanel;
extern "C" void dby_usb_panel_text(char (*)[16],unsigned);
void dby_usb_panel_text(char (*rows)[16],unsigned indicator) {
    const uint64_t now=probeNowUs();
    dbyUsbPanel.render(rows,now,indicator);
    // Alternate only the middle line. Always retain heartbeat, failure and EP0.
    if(indicator!=3 && (now/4000000u)&1u){
        extern uint64_t dby37_pixels[10];
        auto count=[](unsigned i){return __atomic_load_n(dby37_pixels+i,__ATOMIC_ACQUIRE);};
        const uint64_t n=count(0),bad=count(2),uncertain=count(3)+count(4)+count(9);
        DbyUsbPanel::label(rows[1],"N0000 M000 U000");
        DbyUsbPanel::number(rows[1]+1,n>9999?9999:unsigned(n),4);
        DbyUsbPanel::number(rows[1]+7,bad>999?999:unsigned(bad),3);
        DbyUsbPanel::number(rows[1]+12,uncertain>999?999:unsigned(uncertain),3);
    }
}

// Single-producer mailbox. The reporter consumes one copy without taking
// usb_busy or the display lock. A late report never stalls EP0.
static struct qcom_usb_debug_status dbyReport;
static unsigned dbyReportPending,dbyReportStop;
static void dbyUSBReports(void *,wait_result_t) {
    while(!__atomic_load_n(&dbyReportStop,__ATOMIC_ACQUIRE)){
        if(dby38_flush() && __atomic_load_n(&dbyReportPending,__ATOMIC_ACQUIRE)){
            const struct qcom_usb_debug_status st=dbyReport;
            __atomic_store_n(&dbyReportPending,0u,__ATOMIC_RELEASE);
            dby_usb_report(&st);
            if(!dby38_flush())continue; // immediately revisit once, then normal 100ms tick
        }
        IOSleep(100);
    }
    thread_terminate(current_thread());
}
static void dbyUSBWorker(void *,wait_result_t){
    processor_t cpu=cpu_to_processor(dby_usb_owner_cpu);
    if(cpu){
        thread_bind(cpu);
        thread_block(THREAD_CONTINUE_NULL);
        unsigned ctl=0;
        bool want=PE_parse_boot_argn("qcom-usb-ctl",&ctl,sizeof(ctl)) && ctl==1;
        bool started=want && qcom_usb_debug_control_start();
        uint64_t nextReport=0;
        DbyUsbActivity activity{};
        for(unsigned step=0;;++step){
            qcom_usb_debug_poll();
            if(step%100u==0){
                struct qcom_usb_debug_status st={};
                qcom_usb_debug_get_status(&st);
                // Failed try-lock leaves phase zero; do not publish false progress.
                if(st.phase!=QCOM_USB_DEBUG_NOT_INITIALIZED){
                    uint64_t now=probeNowUs();
                    auto display=st;
                    display.host_ready=activity.live(st,now);
                    dbyUsbPanel.publish(display,now);
                    if(st.phase!=QCOM_USB_DEBUG_ACTIVE)break;
                    if(want && !started)started=qcom_usb_debug_control_start();
                    __atomic_store_n(&dby_usb_indicator,display.host_ready?2u:1u,__ATOMIC_RELEASE);
                    if(!st.host_ready)nextReport=0;
                    else if(now>=nextReport && st.link==0 && st.transport_pending<4096 &&
                            !st.buffer_pending && !st.rx_pending &&
                            !__atomic_load_n(&dbyReportPending,__ATOMIC_ACQUIRE)){
                        dbyReport=st;
                        __atomic_store_n(&dbyReportPending,1u,__ATOMIC_RELEASE);
                        nextReport=now+2000000u;
                    }
                }
            }
            IOSleep(2);
        }
        thread_bind(PROCESSOR_NULL);
    }
    __atomic_store_n(&dby_usb_indicator,3u,__ATOMIC_RELEASE);
    __atomic_store_n(&dbyReportStop,1u,__ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" volatile uint32_t dby_diag_freeze_display,native_legacy_panel_off;
extern "C" void dby_draw_keys(uintptr_t,uint64_t,unsigned,unsigned);
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");
extern "C" IOService *native_gop_presenter_create(void);
static IOService *pendingLegacyDisplay;
static IOService *activeGOPPresenter,*activeGOPNub;
// GPU hand-off presenter (sheng-fb-gpu=1, phase 4): lives beside the display driver, which offers it frames instead of copying them.
static IOService *gpuHandoffPresenter;
extern "C" bool native_gop_gpu_offer(IOService *,void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);
extern "C" void native_gop_presenter_set_source(IOService *presenter,IOService *nub);
volatile uint32_t native_legacy_gpu_fallbacks,native_legacy_gpu_last_status;
static IOService *activeLegacyDisplay;
// Keep one diagnostic mapping alive until reboot, even after backend stop.
// The pulse is permanently closed before any system-frame copy.
static IOMemoryMap *diagnosticAnchorMapping;
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) __attribute__((weak_import));
static IORegistryEntry *unitScaleChosen;
static bool unitScaleAdded,unitRotationAdded;
static void finishUnitScalePolicy(bool keep) {
    if(unitScaleChosen && !keep) {
        if(unitScaleAdded)unitScaleChosen->removeProperty("display-scale");
        if(unitRotationAdded)unitScaleChosen->removeProperty("display-rotation");
    }
    OSSafeReleaseNULL(unitScaleChosen);unitScaleAdded=false;unitRotationAdded=false;
}
static bool publishOrMatchWord(IORegistryEntry *entry,const char *key,uint32_t value,bool &added) {
    OSObject *previous=entry->getProperty(key);
    if(previous) {
        OSData *data=OSDynamicCast(OSData,previous);uint32_t word=0;
        if(!data || data->getLength()!=sizeof(word))return false;
        memcpy(&word,data->getBytesNoCopy(),sizeof(word));return word==value;
    }
    OSData *data=OSData::withBytes(&value,sizeof(value));
    bool result=data && entry->setProperty(key,data);OSSafeReleaseNULL(data);added=result;return result;
}
extern "C" {
void native_gpu_probe(void);
volatile uint32_t native_legacy_stage;
volatile int native_legacy_meta_status=-1;
volatile uint32_t native_legacy_init_result,native_legacy_start_result,native_legacy_probe_match;
volatile uint32_t native_legacy_parent_match,native_legacy_object_size,native_legacy_released;
volatile uint64_t native_legacy_object,native_legacy_nub,native_legacy_workloop;
volatile uint32_t native_legacy_guard_slot;
volatile uint64_t native_legacy_guard_object,native_legacy_guard_caller;
volatile int native_legacy_surface_status=-1;
volatile uint32_t native_legacy_surface_found;
volatile uint64_t native_legacy_video_base,native_legacy_video_bytes;
volatile uint64_t native_legacy_gop_map,native_legacy_gop_virtual,native_legacy_gop_physical,native_legacy_gop_bytes;
volatile uint32_t native_legacy_gop_width,native_legacy_gop_height;
volatile uint32_t native_legacy_registration_calls,native_legacy_properties_length;
volatile uint32_t native_legacy_dt_attached;
volatile int native_legacy_unit_scale_status=-1;
volatile uint32_t native_legacy_unit_scale_calls,native_legacy_chosen_scale,native_legacy_chosen_rotation;
volatile uint32_t native_legacy_pm_stage,native_legacy_pm_calls,native_legacy_pm_callbacks,native_legacy_pm_ordinal;
volatile int native_legacy_pm_status=-1;
volatile uint32_t native_legacy_swap_validation_calls,native_legacy_swap_validation_result,native_legacy_swap_validation_reason;
volatile uint64_t native_legacy_swap_request,native_legacy_swap_surface;
volatile uint32_t native_legacy_transfer_calls;
volatile int native_legacy_transfer_status=-1;
volatile uint64_t native_legacy_transfer_bytes,native_legacy_transfer_request;
volatile uint32_t native_legacy_retirement_calls,native_legacy_retired_generation,native_legacy_presented_generation,native_legacy_retired_frames;
volatile uint64_t native_legacy_retired_current,native_legacy_retired_pending;
char native_legacy_properties[4096];
volatile uint32_t native_legacy_client_calls,native_legacy_client_type;
volatile int native_legacy_client_pid,native_legacy_client_status=-1;
volatile uint64_t native_legacy_client_task,native_legacy_client_object;
char native_legacy_client_class[64];
char dby_fb_owner[20];
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern int boot_progress_prepare_scanout(void) __attribute__((weak_import));
extern void boot_progress_cancel_scanout(void) __attribute__((weak_import));
extern void boot_progress_stage(const char *) __attribute__((weak_import));
volatile uint32_t native_legacy_prepare_calls,native_legacy_prepare_reason,native_legacy_prepare_attempts;
volatile uint32_t native_legacy_prepare_failures,native_legacy_prepare_retried,native_legacy_prepare_max_attempts;
volatile uint64_t native_legacy_prepare_wait_us;
static uint64_t probeNowUs(void) {uint64_t ns;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
bool native_legacy_prepare_scanout(void) {
    native_legacy_prepare_calls=native_legacy_prepare_calls+1;native_legacy_prepare_reason=0;native_legacy_prepare_attempts=0;
    if (!boot_progress_prepare_scanout) return true;
    if (ml_at_interrupt_context()) {native_legacy_prepare_reason=1;return false;}
    if (!ml_get_interrupts_enabled()) {native_legacy_prepare_reason=2;return false;}
    // Yield to any in-flight diagnostic writer; never spin on a preempted
    // holder or claim a frame that the console can still overwrite.
    const uint64_t began=probeNowUs();
    for (unsigned attempt=0;attempt<100;++attempt) {
        native_legacy_prepare_attempts=attempt+1;
        if (boot_progress_prepare_scanout()) {
            if(attempt) {
                native_legacy_prepare_retried=native_legacy_prepare_retried+1;native_legacy_prepare_wait_us=native_legacy_prepare_wait_us+(probeNowUs()-began);
                if(attempt+1>native_legacy_prepare_max_attempts)native_legacy_prepare_max_attempts=attempt+1;
            }
            return true;
        }
        IOSleep(1);
    }
    native_legacy_prepare_failures=native_legacy_prepare_failures+1;native_legacy_prepare_wait_us=native_legacy_prepare_wait_us+(probeNowUs()-began);
    native_legacy_prepare_reason=3;
    if(boot_progress_cancel_scanout)boot_progress_cancel_scanout();
    return false;
}
__attribute__((noinline)) void native_legacy_display_checkpoint(void) {__asm__ volatile("" ::: "memory");}
__attribute__((noinline)) void native_legacy_gop_mapping_checkpoint(void) {__asm__ volatile("" ::: "memory");}
__attribute__((noinline)) void native_legacy_client_checkpoint(void) {__asm__ volatile("" ::: "memory");}
void native_legacy_pm_observed(unsigned stage,IOReturn status,unsigned long ordinal) {
    native_legacy_pm_stage=stage;native_legacy_pm_status=status;native_legacy_pm_ordinal=(uint32_t)ordinal;
    native_legacy_pm_calls=native_legacy_pm_calls+1;
    if(stage==3)native_legacy_pm_callbacks=native_legacy_pm_callbacks+1;
}
__attribute__((noinline)) void native_legacy_swap_validation_checkpoint(bool,unsigned,const void *,const void *) {__asm__ volatile("" ::: "memory");}
// Last rejected swap request, copied from the original request layout the validator reads (offsets
// qualified in NativeLegacyDisplay::validateSwap). Observation only; nothing here changes the verdict.
volatile uint32_t native_legacy_swap_accepted_count,native_legacy_swap_rejected_count,native_legacy_rej_reason;
volatile uint64_t native_legacy_rej_surfaces[4];
volatile uint32_t native_legacy_rej_state[3],native_legacy_rej_options[3],native_legacy_rej_size[2],native_legacy_rej_rects[2][4];
char native_legacy_rej_class[32];
volatile uint64_t native_legacy_rej_surface[7];   // width, height, format, planes, stride, allocation, descriptor bytes of the last rejected surface
void native_legacy_surface_rejected(uint64_t width,uint64_t height,uint32_t format,uint32_t planes,uint64_t stride,uint64_t allocation,uint64_t bytes) {
    native_legacy_rej_surface[0]=width;native_legacy_rej_surface[1]=height;native_legacy_rej_surface[2]=format;native_legacy_rej_surface[3]=planes;
    native_legacy_rej_surface[4]=stride;native_legacy_rej_surface[5]=allocation;native_legacy_rej_surface[6]=bytes;
}
static void recordRejectedSwap(unsigned reason,const void *request,const void *surface) {
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(request);
    if(!bytes)return;
    native_legacy_rej_reason=reason;
    uint64_t surfaces[4]={};memcpy(surfaces,bytes+2624,sizeof(surfaces));
    for(unsigned i=0;i<4;++i)native_legacy_rej_surfaces[i]=surfaces[i];
    const unsigned stateOffsets[3]={792,796,800},optionOffsets[3]={804,808,812};
    for(unsigned i=0;i<3;++i){uint32_t a=0,b=0;memcpy(&a,bytes+stateOffsets[i],4);memcpy(&b,bytes+optionOffsets[i],4);
        native_legacy_rej_state[i]=a;native_legacy_rej_options[i]=b;}
    uint32_t w=0,h=0;memcpy(&w,bytes+816,4);memcpy(&h,bytes+820,4);native_legacy_rej_size[0]=w;native_legacy_rej_size[1]=h;
    const unsigned rectOffsets[2]={17,81};
    for(unsigned r=0;r<2;++r){uint32_t rect[4]={};memcpy(rect,bytes+rectOffsets[r],sizeof(rect));
        for(unsigned i=0;i<4;++i)native_legacy_rej_rects[r][i]=rect[i];}
    char name[32]={};
    if(surface){const OSObject *object=reinterpret_cast<const OSObject *>(surface);
        const OSMetaClass *meta=object->getMetaClass();const char *cls=meta?meta->getClassName():nullptr;
        if(cls)strlcpy(name,cls,sizeof(name));}
    memcpy(native_legacy_rej_class,name,sizeof(name));
}
// Content statistics of presented frames (copy = kind 0, blank fill = kind 1): the first 32 are kept, with the time
// in seconds since the first frame. A per-frame record shows the animation cadence and when the OS blanks the panel.
#define NATIVE_LEGACY_FRAMES 32
volatile uint32_t native_legacy_frame_count;
volatile uint32_t native_legacy_frame_kind[NATIVE_LEGACY_FRAMES];
volatile uint32_t native_legacy_frame_time[NATIVE_LEGACY_FRAMES];
volatile uint64_t native_legacy_frame_stats[NATIVE_LEGACY_FRAMES][5];
static uint64_t frameEpoch;
void native_legacy_frame_observed(unsigned kind,uint64_t count,uint64_t minx,uint64_t miny,uint64_t maxx,uint64_t maxy) {
    uint32_t n=native_legacy_frame_count;
    uint64_t now,frequency;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(now));__asm__ volatile("mrs %0, cntfrq_el0":"=r"(frequency));
    if(!frameEpoch)frameEpoch=now;
    if(n<NATIVE_LEGACY_FRAMES) {
        native_legacy_frame_kind[n]=kind;
        native_legacy_frame_time[n]=frequency?(uint32_t)((now-frameEpoch)/frequency):0;
        native_legacy_frame_stats[n][0]=count;native_legacy_frame_stats[n][1]=minx;native_legacy_frame_stats[n][2]=miny;
        native_legacy_frame_stats[n][3]=maxx;native_legacy_frame_stats[n][4]=maxy;
    }
    native_legacy_frame_count=n+1;
}
volatile uint32_t native_legacy_frame_colors[8][4];
volatile uint64_t native_legacy_frame_color_counts[8][4],native_legacy_frame_color_other[8];
// Called right after the matching native_legacy_frame_observed(); fills slot count-1 (or the blank slot).
void native_legacy_frame_colors_observed(const uint32_t *colors,const uint64_t *counts,uint64_t other) {
    uint32_t n=native_legacy_frame_count;
    if(!n || n>8)return;   // dominant colours are kept for the first eight frames only
    n-=1;
    for(unsigned i=0;i<4;++i){native_legacy_frame_colors[n][i]=colors[i];native_legacy_frame_color_counts[n][i]=counts[i];}
    native_legacy_frame_color_other[n]=other;
}
// The life of every accepted swap, from the kernel's side: validated (the client submitted it), offered to the GPU copy (or started on the CPU),
// and retired. Times are microseconds since boot; the last 64 are kept.

// U24. No allocation, printing or waiting on the frame path. All durations in us.
extern "C" {
// Independent sequence spaces: swaps (A/O/D), ring fences (S/F), touch (R/T/E/H).
struct U31Event { uint64_t time; unsigned id; char kind; };
static U31Event u31events[2048];
static unsigned u31busy,u31lost,u31read;
static uint64_t u31total;
static void u31event(char kind,unsigned id,uint64_t time){
    if(__atomic_exchange_n(&u31busy,1u,__ATOMIC_ACQUIRE)){
        __atomic_fetch_add(&u31lost,1u,__ATOMIC_RELAXED);
        return;
    }
    uint64_t n=__atomic_load_n(&u31total,__ATOMIC_RELAXED);
    u31events[n%2048]={time,id,kind};
    __atomic_store_n(&u31total,n+1,__ATOMIC_RELEASE);
    __atomic_store_n(&u31busy,0u,__ATOMIC_RELEASE);
}
extern "C" void dby31_touch(unsigned state){
    if(state==0)++u31read; // Only stage5Thread calls this function.
    u31event(state==0?'R':state==1?'T':'E',u31read,probeNowUs());
}
extern "C" uint64_t dby31_end(unsigned *lost){
    *lost=__atomic_load_n(&u31lost,__ATOMIC_RELAXED);
    return __atomic_load_n(&u31total,__ATOMIC_ACQUIRE);
}
extern "C" int dby31_get(uint64_t index,uint64_t *time,unsigned *id){
    if(__atomic_exchange_n(&u31busy,1u,__ATOMIC_ACQUIRE))return -1;
    uint64_t end=__atomic_load_n(&u31total,__ATOMIC_RELAXED);
    U31Event e=u31events[index%2048];
    __atomic_store_n(&u31busy,0u,__ATOMIC_RELEASE);
    if(index>=end || end-index>2048)return -2;
    *time=e.time;*id=e.id;
    return e.kind;
}
uint64_t dby24_stats[6][4];
static uint64_t dby24_pending;
static void dby24_add(unsigned k,uint64_t us){
    auto &a=dby24_stats[k];
    __atomic_fetch_add(a+1,us,__ATOMIC_RELAXED);
    __atomic_store_n(a+2,us,__ATOMIC_RELAXED);
    uint64_t old=__atomic_load_n(a+3,__ATOMIC_RELAXED);
    if(us>old)__atomic_compare_exchange_n(a+3,&old,us,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
    __atomic_fetch_add(a,1ULL,__ATOMIC_RELEASE);
}
void dby24_input(void){uint64_t now=probeNowUs();u31event('H',0,now);__atomic_store_n(&dby24_pending,now,__ATOMIC_RELEASE);}
static void dby24_done(uint64_t now,uint64_t submitted){
    if(now>=submitted)dby24_add(3,now-submitted);
    uint64_t p=__atomic_load_n(&dby24_pending,__ATOMIC_ACQUIRE);
    if(p && p<=submitted && __atomic_compare_exchange_n(&dby24_pending,&p,0ULL,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))
        dby24_add(4,now-p);
}
// Single hardware ring. Only count the latest observed fence once, no interpolation.
struct Dby24Fence {uint64_t start;uint32_t seq;};
static Dby24Fence dby24_fences[256];
unsigned dby39_match[8]; // reset pending, timestamp suppressed, terminal error, unmatched, overwritten, first status, unmatched offer, unmatched done
void dby39_cancel(uint32_t,uint32_t);
__attribute__((noinline)) void dby39_cancel(uint32_t observed,uint32_t last) {
    __atomic_fetch_add(dby39_match,last-observed,__ATOMIC_RELAXED);
    for(auto &f:dby24_fences) {
        uint32_t seq=__atomic_load_n(&f.seq,__ATOMIC_ACQUIRE);
        if(seq && int32_t(seq-observed)>0 && int32_t(seq-last)<=0 &&
           __atomic_compare_exchange_n(&f.seq,&seq,0u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
            __atomic_fetch_add(dby39_match+1,1u,__ATOMIC_RELAXED);
    }
}
static unsigned frame39;
void dby24_submit(uint32_t seq){
    __atomic_add_fetch(&frame39,1u,__ATOMIC_RELEASE);
    auto &e=dby24_fences[seq%256];
    uint64_t now=probeNowUs();u31event('S',seq,now);
    __atomic_store_n(&e.start,now,__ATOMIC_RELAXED);
    __atomic_store_n(&e.seq,seq,__ATOMIC_RELEASE);
}
void dby24_observe(uint32_t seq){
    auto &e=dby24_fences[seq%256];
    if(!seq || __atomic_load_n(&e.seq,__ATOMIC_ACQUIRE)!=seq)return;
    uint64_t t=__atomic_load_n(&e.start,__ATOMIC_RELAXED);
    if(__atomic_compare_exchange_n(&e.seq,&seq,0u,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED)){
        uint64_t now=probeNowUs();if(now>=t){dby24_add(5,now-t);u31event('F',seq,now);}
    }
}
}
struct SwapEvent {uint64_t submitted,offered,done;uint32_t number;const void *request;bool failed;};
static SwapEvent swapEvents[64];static uint32_t swapEventCount;
static void dby39_stage(unsigned stage,const void *request) {
    const uint64_t now=probeNowUs();
    uint32_t total=swapEventCount;
    if(stage==0) {
        SwapEvent &e=swapEvents[total%64];
        if(e.number && !e.done && !e.failed)__atomic_fetch_add(dby39_match+4,1u,__ATOMIC_RELAXED);
        e={now,0,0,total+1,request,false};swapEventCount=total+1;u31event('A',total+1,now);return;
    }
    uint32_t first=total>64?total-64:0;
    for(uint32_t i=first;i<total;++i) {
        SwapEvent &e=swapEvents[i%64];
        if(e.failed || (request && request!=e.request))continue;
        if(stage==3 && !e.done) {
            e.failed=true;__atomic_fetch_add(dby39_match+2,1u,__ATOMIC_RELAXED);return;
        }
        if(stage==1 && !e.offered && !e.done){e.offered=now;u31event('O',e.number,now);return;}
        if(stage==2 && !e.done){e.done=now;u31event('D',e.number,now);dby24_done(now,e.submitted);if(!e.offered)e.offered=now;return;}
    }
    __atomic_fetch_add(dby39_match+(stage==3?3:stage==1?6:7),1u,__ATOMIC_RELAXED);
}
extern "C" void native_legacy_swap_stage(unsigned stage) {dby39_stage(stage,nullptr);}
extern "C" unsigned native_legacy_swap_timeline(char *out,unsigned cap) {
    unsigned at=0;out[0]=0;
    uint32_t total=swapEventCount,first=total>40?total-40:0;
    for(uint32_t i=first;i<total && at+90<cap;++i) {
        const SwapEvent &e=swapEvents[i%64];
        uint64_t previous=i>first?swapEvents[(i-1)%64].submitted:e.submitted;
        at+=snprintf(out+at,cap-at,"W%u t=%llu.%03llus +%llums offer=%lldms done=%lldms\n",e.number,(unsigned long long)(e.submitted/1000000),
            (unsigned long long)((e.submitted/1000)%1000),(unsigned long long)((e.submitted-previous)/1000),
            e.offered?(long long)((e.offered-e.submitted)/1000):-1LL,e.done?(long long)((e.done-e.submitted)/1000):-1LL);
    }
    return at;
}
// The display refresh tick (NativeLegacyDisplay, sheng-vsync): vsync messages sent, arms, idle stops, late ticks, starts, refresh
// properties reported at that rate, and the rate.
static volatile uint64_t vsyncEvents[6];
static volatile unsigned vsyncHz;
extern "C" {
volatile uint64_t native_legacy_vsync_arms,native_legacy_vsync_sent;
volatile unsigned dby_tick[13];
}
void native_legacy_vsync_observed(unsigned event,unsigned hz) {
    if(event==11){ dby_tick[11]=hz; dby_tick[12]=dby_tick[12]|hz; return; }
    if(event<10)dby_tick[event]=dby_tick[event]+1;
    if(event==4)dby_tick[10]=hz;
    if(event<6)vsyncEvents[event]=vsyncEvents[event]+1;
    if(event==0)native_legacy_vsync_arms=native_legacy_vsync_arms+1;
    if(event==1)native_legacy_vsync_sent=native_legacy_vsync_sent+1;
    vsyncHz=hz;
}
extern "C" unsigned native_legacy_prepare_report(char *out,unsigned cap) {
    return snprintf(out,cap,"prepare calls=%u failures=%u retried=%u max_attempts=%u waited_ms=%llu vsync hz=%u sent=%llu arms=%llu idle=%llu late=%llu start=%llu refresh=%llu",
        native_legacy_prepare_calls,native_legacy_prepare_failures,native_legacy_prepare_retried,native_legacy_prepare_max_attempts,
        (unsigned long long)(native_legacy_prepare_wait_us/1000),vsyncHz,(unsigned long long)vsyncEvents[1],(unsigned long long)vsyncEvents[0],
        (unsigned long long)vsyncEvents[2],(unsigned long long)vsyncEvents[3],(unsigned long long)vsyncEvents[4],(unsigned long long)vsyncEvents[5]);
}
void native_legacy_swap_validation_observed(bool accepted,unsigned reason,const void *request,const void *surface) {
    if(accepted)dby39_stage(0,request);
    if(accepted)native_legacy_swap_accepted_count=native_legacy_swap_accepted_count+1;
    else {native_legacy_swap_rejected_count=native_legacy_swap_rejected_count+1;recordRejectedSwap(reason,request,surface);}
    native_legacy_swap_validation_calls=native_legacy_swap_validation_calls+1;
    native_legacy_swap_validation_result=accepted;native_legacy_swap_validation_reason=reason;
    native_legacy_swap_request=(uintptr_t)request;native_legacy_swap_surface=(uintptr_t)surface;
    native_legacy_swap_validation_checkpoint(accepted,reason,request,surface);
}
// Time of the pixel copy into the scanout buffer (counter ticks): swaps completed, last/maximum/sum, for the banner.
volatile uint64_t native_legacy_copy_n,native_legacy_copy_last,native_legacy_copy_max,native_legacy_copy_sum,native_legacy_copy_bytes_last,native_legacy_copy_bytes_sum;
void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes) {
    uint64_t hz;__asm__ volatile("mrs %0, cntfrq_el0":"=r"(hz));
    if(hz)dby24_add(0,ticks*1000000ULL/hz);
    native_legacy_copy_bytes_last=bytes;native_legacy_copy_bytes_sum=native_legacy_copy_bytes_sum+bytes;
    native_legacy_copy_n=native_legacy_copy_n+1;native_legacy_copy_last=ticks;native_legacy_copy_sum=native_legacy_copy_sum+ticks;
    if(ticks>native_legacy_copy_max)native_legacy_copy_max=ticks;
}
extern "C" void native_legacy_transfer_observed(IOReturn,const void *,uint64_t);
extern "C" void dby32_gpu_done(const void *request,uint64_t bytes){
    if(!dbyStage){native_legacy_transfer_observed(kIOReturnSuccess,request,bytes);return;}
    __atomic_store_n(&dby26_invalidate,1u,__ATOMIC_RELEASE);
    native_legacy_transfer_calls=native_legacy_transfer_calls+1;
    dby39_stage(2,request);
    native_legacy_transfer_status=kIOReturnSuccess;
    native_legacy_transfer_request=(uintptr_t)request;
    native_legacy_transfer_bytes=bytes;
}
__attribute__((noinline)) void native_legacy_transfer_observed(IOReturn status,const void *request,uint64_t bytes) {
    extern unsigned dby35_guard[9];
    if(dbyStage && bytes && status==kIOReturnSuccess && __atomic_load_n(dby35_guard,__ATOMIC_ACQUIRE)){
        unsigned zero=0;
        __atomic_fetch_add(dby35_guard+5,1u,__ATOMIC_RELAXED);
        __atomic_compare_exchange_n(dby35_guard+6,&zero,1u,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
        status=kIOReturnNotPermitted;
        bytes=0;
    }
    native_legacy_transfer_calls=native_legacy_transfer_calls+1;
    if(status==kIOReturnSuccess && bytes && !dby_diag_freeze_display && !native_legacy_panel_off &&
       native_legacy_gop_physical==native_legacy_video_base && native_legacy_gop_bytes==native_legacy_video_bytes){
        uint64_t t24=probeNowUs();bool rotated24=false;
        if(dbyStage && native_legacy_gop_virtual && native_legacy_gop_bytes==4ull*dbyStride*dbyW){
            dby_draw_keys((uintptr_t)dbyStage,4ull*dbyW*dbyH,dbyW,dbyH);
            uint64_t keyEnd=probeNowUs();dby24_add(1,keyEnd-t24);
            t24=probeNowUs();rotated24=true;
            uintptr_t va=native_legacy_gop_virtual;
            auto *out=(volatile uint32_t *)va;
            unsigned pixels=dbyW*dbyH,written=pixels;
            bool invalidate=__atomic_exchange_n(&dby26_invalidate,0u,__ATOMIC_ACQ_REL)!=0;
            if(dbyPrevious){
                bool valid=!invalidate && va==dbyLastGop;
                if(!valid)__atomic_fetch_add(dby26_damage+3,1ULL,__ATOMIC_RELAXED);
                written=dbyPresentChanges(out,dbyStage,dbyPrevious,dbyW,dbyH,dbyStride,dby_orientation,valid);
                dbyLastGop=va;
            }else{
                __atomic_fetch_add(dby26_damage+4,1ULL,__ATOMIC_RELAXED);
                dbyPresentRotated(out,dbyStage,dbyW,dbyH,dbyStride,dby_orientation);
            }
            __atomic_fetch_add(dby26_damage+1,(uint64_t)written,__ATOMIC_RELAXED);
            __atomic_fetch_add(dby26_damage+2,(uint64_t)(pixels-written),__ATOMIC_RELAXED);
            __atomic_fetch_add(dby26_damage,1ULL,__ATOMIC_RELEASE);
        }else if(!dbyStage)dby_draw_keys(native_legacy_gop_virtual,native_legacy_gop_bytes,native_legacy_gop_width,native_legacy_gop_height);
        __asm__ volatile("dsb st" ::: "memory");
        if(rotated24 || !dbyStage)dby24_add(rotated24?2:1,probeNowUs()-t24);
    }
    if(dbyStage && (status!=kIOReturnSuccess || !bytes || dby_diag_freeze_display || native_legacy_panel_off))
        __atomic_store_n(&dby26_invalidate,1u,__ATOMIC_RELEASE);
    if(status==kIOReturnSuccess)dby39_stage(2,request);
    else {
        dby39_stage(3,request);
        unsigned zero=0;
        __atomic_compare_exchange_n(dby39_match+5,&zero,unsigned(status),false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
        u31event('B',(unsigned)status,probeNowUs());
    }
    native_legacy_transfer_status=status;native_legacy_transfer_request=(uintptr_t)request;native_legacy_transfer_bytes=bytes;
    if(status!=kIOReturnSuccess && boot_progress_stage) {
        char message[120];snprintf(message,sizeof(message),"DISPLAY COPY FAILED status=%08x prepare=%u tries=%u",
          (unsigned)status,native_legacy_prepare_reason,native_legacy_prepare_attempts);
        boot_progress_stage(message);
    }
}
bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format) {
    return gpuHandoffPresenter && native_gop_gpu_offer(gpuHandoffPresenter,display,memory,stride,width,height,format);
}
void native_legacy_gpu_fallback_observed(int status) {
    native_legacy_gpu_last_status=(uint32_t)status;native_legacy_gpu_fallbacks=native_legacy_gpu_fallbacks+1;
}
__attribute__((noinline)) void native_legacy_retirement_observed(IOService *display) {
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(display);
    uint64_t current=0,pending=0;uint32_t completed=0,presented=0,frames=0;
    memcpy(&current,bytes+5472,8);memcpy(&pending,bytes+5480,8);
    memcpy(&completed,bytes+5820,4);memcpy(&presented,bytes+5824,4);memcpy(&frames,bytes+252,4);
    native_legacy_retired_current=current;native_legacy_retired_pending=pending;
    native_legacy_retired_generation=completed;native_legacy_presented_generation=presented;native_legacy_retired_frames=frames;
    native_legacy_retirement_calls=native_legacy_retirement_calls+1;
}
// The display object's properties as they are now (the registration copy above predates setDisplayRefreshProperties and the rest): for the
// UFS log. Returns the bytes written (NUL-terminated).
extern "C" unsigned native_legacy_properties_now(char *out,unsigned cap) {
    if(!out || !cap)return 0;
    out[0]=0;
    IOService *display=reinterpret_cast<IOService *>(native_legacy_object);
    if(!display)return 0;
    OSSerialize *xml=OSSerialize::withCapacity(8192);
    unsigned size=0;
    if(xml && display->serializeProperties(xml)) {
        size=xml->getLength();if(size>=cap)size=cap-1;
        memcpy(out,xml->text(),size);out[size]=0;
    }
    OSSafeReleaseNULL(xml);
    return size;
}
void native_legacy_registration_observed(IOService *display) {
    native_legacy_registration_calls=native_legacy_registration_calls+1;
    OSSerialize *xml=OSSerialize::withCapacity(2048);
    if(xml && display->serializeProperties(xml)) {
        unsigned size=xml->getLength();if(size>=sizeof(native_legacy_properties))size=sizeof(native_legacy_properties)-1;
        memcpy(native_legacy_properties,xml->text(),size);native_legacy_properties[size]=0;native_legacy_properties_length=size;
    }
    OSSafeReleaseNULL(xml);
}
void native_legacy_client_enter(task_t task,uint32_t type) {
    native_legacy_client_calls=native_legacy_client_calls+1;native_legacy_client_task=(uintptr_t)task;
    native_legacy_client_type=type;native_legacy_client_pid=task?proc_pid((proc_t)get_bsdtask_info(task)):0;
    proc_name(native_legacy_client_pid,dby_fb_owner,sizeof dby_fb_owner);
    IOLog("NativeLegacyDisplay: client open #%u pid=%d type=0x%x\n",
          (unsigned)native_legacy_client_calls,native_legacy_client_pid,(unsigned)type);
}
// Every framebuffer user client seen (object, pid), with what it does: the original client's vtable is copied and two entries (externalMethod, slot 168,
// and registerNotificationPort(port,type,refCon), slot 175) are pointed at wrappers that count and forward to the original function. The original code
// is not touched; only this object's vptr names the copy. XNU's ARM64 vptr points at slot 0 (the original code dispatches with ldr x8,[vptr,#slot*8]).
#if !(defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS)
enum {kSeenClients=8,kSelectors=96,kRegEvents=8,kVtableSlots=256};
struct ClientStat {
    uintptr_t object;int pid;uint32_t calls,fails;uint32_t selector_calls[kSelectors],selector_fails[kSelectors],selector_status[kSelectors];
    unsigned regs;struct {uint32_t type;uint64_t port;uint32_t ref,status;} reg[kRegEvents];
    uint64_t sel6_first[3],sel6_last[3];uint32_t sel6_distinct;uint64_t sel6_seen[8][3];uint32_t sel6_calls[8],sel6_fails[8],sel6_status[8];
    uint32_t seq_count;struct {uint32_t a,b,c,status,done,presented;} seq[24];
    uintptr_t original_external,original_register;
};
static ClientStat seenClients[kSeenClients];static unsigned seenClientCount;
typedef IOReturn (*ExternalFn)(IOUserClient *,uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch *,OSObject *,void *);
typedef IOReturn (*RegisterFn)(IOUserClient *,mach_port_t,UInt32,UInt32);
static ClientStat *statFor(IOUserClient *client) {
    for(unsigned i=0;i<seenClientCount;++i)if(seenClients[i].object==(uintptr_t)client)return &seenClients[i];
    return nullptr;
}
static IOReturn wrappedExternal(IOUserClient *client,uint32_t selector,IOExternalMethodArguments *args,IOExternalMethodDispatch *dispatch,OSObject *target,void *ref) {
    ClientStat *stat=statFor(client);
    IOReturn status=stat?reinterpret_cast<ExternalFn>(stat->original_external)(client,selector,args,dispatch,target,ref):kIOReturnNotAttached;
    if(stat) {
        if(selector==6 && args && args->scalarInput && args->scalarInputCount>=3) {
            const uint64_t *in=args->scalarInput;
            if(!stat->sel6_distinct && !stat->sel6_first[0] && !stat->sel6_first[1])memcpy(stat->sel6_first,in,sizeof stat->sel6_first);
            memcpy(stat->sel6_last,in,sizeof stat->sel6_last);
            int at=-1;
            for(unsigned k=0;k<stat->sel6_distinct && k<8;++k)if(!memcmp(stat->sel6_seen[k],in,24))at=(int)k;
            if(at<0 && stat->sel6_distinct<8){at=(int)stat->sel6_distinct++;memcpy(stat->sel6_seen[at],in,24);}
            if(stat->seq_count<24){
                auto &e=stat->seq[stat->seq_count++];e.a=(uint32_t)in[0];e.b=(uint32_t)in[1];e.c=(uint32_t)in[2];e.status=(uint32_t)status;
                const unsigned char *object=reinterpret_cast<const unsigned char *>(native_legacy_object);
                e.done=e.presented=0;if(object){memcpy(&e.done,object+5820,4);memcpy(&e.presented,object+5824,4);}
            }
            if(at>=0){++stat->sel6_calls[at];if(status)++stat->sel6_fails[at];stat->sel6_status[at]=(uint32_t)status;}
        }
        ++stat->calls;if(status)++stat->fails;
        if(selector<kSelectors){++stat->selector_calls[selector];if(status)++stat->selector_fails[selector];stat->selector_status[selector]=(uint32_t)status;}
    }
    return status;
}
static IOReturn wrappedRegister(IOUserClient *client,mach_port_t port,UInt32 type,UInt32 refCon) {
    ClientStat *stat=statFor(client);
    IOReturn status=stat?reinterpret_cast<RegisterFn>(stat->original_register)(client,port,type,refCon):kIOReturnNotAttached;
    if(stat && stat->regs<kRegEvents){auto &e=stat->reg[stat->regs++];e.type=type;e.port=(uint64_t)(uintptr_t)port;e.ref=refCon;e.status=(uint32_t)status;}
    return status;
}
static void interpose(IOUserClient *client,int pid) {
    if(seenClientCount>=kSeenClients)return;
    ClientStat &stat=seenClients[seenClientCount];
    memset(&stat,0,sizeof stat);
    uintptr_t *vtable=*reinterpret_cast<uintptr_t **>(client);
    uintptr_t *copy=static_cast<uintptr_t *>(IOMalloc(kVtableSlots*sizeof(uintptr_t)));
    if(!copy)return;
    memcpy(copy,vtable,kVtableSlots*sizeof(uintptr_t));
    stat.object=(uintptr_t)client;stat.pid=pid;stat.original_external=copy[168];stat.original_register=copy[175];
    copy[168]=(uintptr_t)&wrappedExternal;copy[175]=(uintptr_t)&wrappedRegister;
    ++seenClientCount;
    *reinterpret_cast<uintptr_t **>(client)=copy;
}
#endif
// The display object's state words the original wait selector tests (offsets 5832..5864, as dwords), for the log.
extern "C" unsigned native_legacy_state_words(char *out,unsigned cap) {
    out[0]=0;
    const unsigned char *object=reinterpret_cast<const unsigned char *>(native_legacy_object);
    if(!object)return 0;
    unsigned at=snprintf(out,cap,"d+5808:");
    for(unsigned o=5808;o<5872 && at+16<cap;o+=4){uint32_t v;memcpy(&v,object+o,4);at+=snprintf(out+at,cap-at," %x",v);}
    return at;
}
extern "C" unsigned native_legacy_clients_dump(char *out,unsigned cap) {
    unsigned at=0;out[0]=0;
#if !(defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS)
    for(unsigned c=0;c<seenClientCount && at+120<cap;++c) {
        const ClientStat &s=seenClients[c];
        at+=snprintf(out+at,cap-at,"C%u pid=%d calls=%u fails=%u regs=%u",c,s.pid,s.calls,s.fails,s.regs);
        for(unsigned r=0;r<s.regs && r<kRegEvents && at+60<cap;++r)
            at+=snprintf(out+at,cap-at," reg(t%u,p%llx,r%x)=%x",s.reg[r].type,(unsigned long long)s.reg[r].port,s.reg[r].ref,s.reg[r].status);
        at+=snprintf(out+at,cap-at,"\n");
        for(unsigned k=0;k<s.sel6_distinct && k<8 && at+100<cap;++k)
            at+=snprintf(out+at,cap-at,"  sel6 args %llx %llx %llx: %u calls %u fails last %x\n",(unsigned long long)s.sel6_seen[k][0],(unsigned long long)s.sel6_seen[k][1],(unsigned long long)s.sel6_seen[k][2],s.sel6_calls[k],s.sel6_fails[k],s.sel6_status[k]);
        for(unsigned k=0;k<s.seq_count && at+90<cap;++k)
            at+=snprintf(out+at,cap-at,"  s6#%u %x %x %x -> %x [5820]=%x [5824]=%x\n",k,s.seq[k].a,s.seq[k].b,s.seq[k].c,s.seq[k].status,s.seq[k].done,s.seq[k].presented);
        unsigned n=0;
        for(unsigned sel=0;sel<kSelectors && at+40<cap;++sel) {
            if(!s.selector_calls[sel])continue;
            if(!n)at+=snprintf(out+at,cap-at,"  sel");
            at+=snprintf(out+at,cap-at," %u:%u/%u/%x",sel,s.selector_calls[sel],s.selector_fails[sel],s.selector_status[sel]);
            if(++n%6==0)at+=snprintf(out+at,cap-at,"\n  sel");
        }
        if(n)at+=snprintf(out+at,cap-at,"\n");
    }
#endif
    return at;
}
void native_legacy_client_observed(IOReturn status,IOUserClient *client) {
#if !(defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS)
    if(client && !status)interpose(client,native_legacy_client_pid);
#endif
    native_legacy_client_status=status;native_legacy_client_object=(uintptr_t)client;
    if(client)strlcpy(native_legacy_client_class,client->getMetaClass()->getClassName(),sizeof(native_legacy_client_class));
    IOLog("NativeLegacyDisplay: client #%u pid=%d -> status=0x%x class=%s\n",
          (unsigned)native_legacy_client_calls,native_legacy_client_pid,(unsigned)status,
          client?native_legacy_client_class:"(null)");
    native_legacy_client_checkpoint();
}
extern "C" unsigned dby32_stats[6];
// The USB service only reads physical GOP on explicit capture, never on a frame tick.
// Retain the registered mapping for the provider lifetime. Reject changed mappings.
static int dby32_capture(void *cookie,uint8_t *rgb,size_t cap,uint32_t *width,uint32_t *height){
    auto *map=static_cast<IOMemoryMap *>(cookie);
    const unsigned w=dbyW,h=dbyH,pitch=dbyStride,rot=dby_orientation;
    if((rot!=1 && rot!=2) || !w || !h || pitch<h || !rgb || !width || !height ||
       map->getVirtualAddress()!=native_legacy_gop_virtual || map->getLength()!=4ull*pitch*w || cap<3ull*w*h){
        __atomic_fetch_add(dby32_stats+5,1u,__ATOMIC_RELAXED);
        return 0;
    }
    const auto *pixels=reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress());
    for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
        const unsigned row=rot==1?x:w-1-x,col=rot==1?h-1-y:y;
        uint32_t v=pixels[row*pitch+col];
        size_t i=3ull*(y*w+x);rgb[i]=v>>16;rgb[i+1]=v>>8;rgb[i+2]=v;
    }
    *width=w;*height=h;return 1;
}
__attribute__((noinline)) bool native_legacy_gop_mapping_observed(IOService *object,IOMemoryMap *mapping,uint32_t width,uint32_t height) {
    if((uintptr_t)object!=native_legacy_object)panic("NativeLegacyDisplay: wrong mapping owner");
    __atomic_store_n(&dby26_invalidate,1u,__ATOMIC_RELEASE);
    native_legacy_gop_map=(uintptr_t)mapping;native_legacy_gop_virtual=mapping->getVirtualAddress();
    native_legacy_gop_physical=mapping->getPhysicalAddress();native_legacy_gop_bytes=mapping->getLength();
    native_legacy_gop_width=width;native_legacy_gop_height=height;
    if(boot_progress_pulse_anchor && !diagnosticAnchorMapping) {
        PE_Video anchorVideo={};
        if(!PE_current_console(&anchorVideo) && anchorVideo.v_depth==32 &&
           anchorVideo.v_rowBytes<=65536 &&
           anchorVideo.v_width==width && anchorVideo.v_height==height &&
           anchorVideo.v_baseAddr==mapping->getPhysicalAddress() && !anchorVideo.v_rotate) {
            mapping->retain();
            if(boot_progress_pulse_anchor(mapping->getVirtualAddress(),mapping->getLength(),width,height,
                (unsigned)anchorVideo.v_rowBytes))diagnosticAnchorMapping=mapping;
            else mapping->release();
        }
    }
    if(dbyStage && dby_usb_ready){
        mapping->retain();
        if(!qcom_usb_debug_register_screenshot(dby32_capture,mapping)){
            mapping->release();__atomic_fetch_add(dby32_stats+5,1u,__ATOMIC_RELAXED);
        }
    }
    native_legacy_gop_mapping_checkpoint();
    unsigned enabled=0;PE_parse_boot_argn("offline-legacy-unit-scale",&enabled,sizeof(enabled));
    if(!enabled)return true;
    native_legacy_unit_scale_calls=native_legacy_unit_scale_calls+1;native_legacy_unit_scale_status=1;
    unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
    PE_Video video={};
    // The value is the UI scale: logical points = actual scanout pixels / scale (1..3). It changes
    // only the published display-scale; the scanout copy still moves one actual pixel per pixel.
    if(enabled<1 || enabled>3 || phase!=4 || unitScaleChosen || dby_logical_video(&video) ||
       video.v_width!=width || video.v_height!=height || video.v_rotate ||
       mapping->getPhysicalAddress()!=video.v_baseAddr)return false;
    // Explicit offline UI policy: `enabled` actual GOP scanout pixels per logical
    // point in each direction (1 = native pixels). This is not physical pixel density,
    // panel timing, an Apple device identity or a synthesized mode list.
    uint32_t desiredRotation=video.v_rotate;
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
    desiredRotation=0u;
#endif
    {
        unsigned rotArg=0;
        if(PE_parse_boot_argn("dby-rot",&rotArg,sizeof(rotArg)) || PE_parse_boot_argn("pipa-rot",&rotArg,sizeof(rotArg))) {
            desiredRotation=(rotArg==0u||rotArg==90u||rotArg==180u||rotArg==270u)?rotArg:0u;
        }
    }
    unitScaleChosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
    if(!unitScaleChosen || !publishOrMatchWord(unitScaleChosen,"display-scale",enabled,unitScaleAdded) ||
       !publishOrMatchWord(unitScaleChosen,"display-rotation",desiredRotation,unitRotationAdded)) {
        finishUnitScalePolicy(false);return false;
    }
    OSData *scale=OSDynamicCast(OSData,unitScaleChosen->getProperty("display-scale"));
    OSData *rotation=OSDynamicCast(OSData,unitScaleChosen->getProperty("display-rotation"));
    uint32_t actualScale=0,actualRotation=0;
    if(!scale || !rotation || scale->getLength()!=4 || rotation->getLength()!=4) {
        finishUnitScalePolicy(false);return false;
    }
    memcpy(&actualScale,scale->getBytesNoCopy(),4);memcpy(&actualRotation,rotation->getBytesNoCopy(),4);
    native_legacy_chosen_scale=actualScale;native_legacy_chosen_rotation=actualRotation;
    native_legacy_unit_scale_status=actualScale==enabled && actualRotation==desiredRotation?0:2;
    IOLog("LegacyDisplayProbe: display-scale=%u display-rotation=%u\n",actualScale,actualRotation);
    if(native_legacy_unit_scale_status){finishUnitScalePolicy(false);return false;}
    return true;
}
__attribute__((noreturn,noinline)) void native_legacy_backend_guard(unsigned slot,void *object,void *caller) {
    native_legacy_guard_slot=slot;native_legacy_guard_object=(uintptr_t)object;native_legacy_guard_caller=(uintptr_t)caller;
    panic("NativeLegacyDisplay: leaf=%u caller=%llx stage=%u PM=%u swap=%u/%u copy=%08x bytes=%llu retire=%u handoff=%u/%u",
      slot,(uint64_t)(uintptr_t)caller,native_legacy_stage,native_legacy_pm_stage,
      native_legacy_swap_validation_result,native_legacy_swap_validation_reason,
      (unsigned)native_legacy_transfer_status,native_legacy_transfer_bytes,native_legacy_retirement_calls,
      native_legacy_prepare_reason,native_legacy_prepare_attempts);
}
void native_legacy_display_probe(void);
void native_legacy_display_probe(void) {
    // The registration path and optional original-userclient inspection both
    // reach this boot-thread entry. Run class constructors only once; a second
    // postModLoad would attempt to register the same metaclasses again.
    if(native_legacy_stage)return;
    native_legacy_stage=1;void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if(!handle){native_legacy_display_checkpoint();return;}
    native_legacy_display_static_init();native_gop_presenter_static_init();native_legacy_meta_status=OSMetaClass::postModLoad(handle);
    if(native_legacy_meta_status){native_legacy_display_checkpoint();return;}
    PE_Video video={};native_legacy_stage=2;
    if(PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height || video.v_depth!=32
        || video.v_rotate || video.v_width>16384 || video.v_height>16384 || video.v_rowBytes<video.v_width*4
        || video.v_rowBytes>UINT64_MAX/video.v_height){native_legacy_display_checkpoint();return;}
    IOService *display=native_legacy_display_allocate();native_legacy_object=(uintptr_t)display;
    if(!display){native_legacy_display_checkpoint();return;}
    native_legacy_object_size=display->getMetaClass()->getClassSize();
    native_legacy_parent_match=(display->metaCast("IOMobileFramebufferLegacy") && display->metaCast("IOMobileFramebuffer") && display->metaCast("IOService"));
    native_legacy_stage=3;native_legacy_init_result=display->init();
    unsigned phase=1;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
    if(native_legacy_init_result && (phase==2 || phase==3 || phase==4)) {
        // IOSurface matches the real IOBSD resource, published by bsd_autoconf.
        // Retain this actual object until that normal lifecycle boundary.
        pendingLegacyDisplay=display;return;
    }
    native_legacy_stage=7;display->release();native_legacy_released=1;native_legacy_stage=8;
    native_legacy_display_checkpoint();
}
void native_legacy_display_late_probe(void);
extern void native_hid_input_probe(void);
extern void native_keystore_probe(void);
extern void native_touch_probe(void);
extern "C" void sheng_cpufreq_probe(void);
extern void sheng_gpu_power_probe(void);
extern void sheng_wifi_probe(void);
extern void sheng_adsp_probe(void);
extern void sheng_battery_probe(void);
extern void sheng_audio_probe(void);
extern void sheng_buttons_probe(void);
extern void sheng_backlight_probe(void);
extern "C" void sheng_dpu_probe(void);
extern "C" void pipa_source_storage_probe(void);
extern "C" void pipa_swpac_patcher_init(void);
extern "C" void pipa_swpac_probe(void);
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
extern "C" void pipa_software_aes_probe(void);
extern "C" void pipa_ethernet_probe(void);
extern "C" {
volatile int native_legacy_apple_display_attached;
volatile int native_legacy_apple_display_kext=-1;
}
static void attachAppleDisplayObject(void *context,wait_result_t) {
    IOService *parent=static_cast<IOService *>(context);
    const OSReturn loaded=OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
    native_legacy_apple_display_kext=(int)loaded;
    OSObject *object=(loaded==kOSReturnSuccess || loaded==kOSKextReturnStartStopError)?OSMetaClass::allocClassWithName("AppleDisplay"):nullptr;
    IOService *iodisp=OSDynamicCast(IOService,object);
    OSData *edid=OSDynamicCast(OSData,parent->getProperty("NativeDisplayEDID"));
    bool attached=false;
    if(iodisp && edid && edid->getLength()>=12 && iodisp->init()) {
        const uint8_t *bytes=static_cast<const uint8_t *>(edid->getBytesNoCopy());
        iodisp->setProperty("IODisplayEDID",edid);
        iodisp->setProperty("DisplayVendorID",(unsigned long long)((bytes[8]<<8)|bytes[9]),32);
        iodisp->setProperty("DisplayProductID",(unsigned long long)(bytes[10]|(bytes[11]<<8)),32);
        iodisp->setName("NativeDisplay");
        attached=iodisp->attach(parent);
    }
    native_legacy_apple_display_attached=attached?1:0;
    IOLog("LegacyDisplayProbe: AppleDisplay (IODisplay) %s (kext %d)\n",attached?"attached":"not attached",(int)loaded);
    OSSafeReleaseNULL(object);
    parent->release();
    thread_terminate(current_thread());
}
#endif
// DBY SM8250. Read once at boot. No clock votes, scanout writes or page table changes.
unsigned dby34_route[80];
static IOMemoryMap *dby34_map(uint64_t pa,unsigned size){
    IODeviceMemory *mem=IODeviceMemory::withRange(pa,size);
    if(!mem)return nullptr;
    IOMemoryMap *map=mem->map(kIOMapAnywhere|kIOMapInhibitCache);
    mem->release();
    return map;
}
static unsigned dby34_read(IOMemoryMap *map,unsigned off){
    return *reinterpret_cast<const volatile unsigned *>(map->getVirtualAddress()+off);
}
// DBY-W09 live FDT /soc/qcom,cpufreq-hw and tsens@c222000, tsens@c223000.
// EPSS layout: qcom-cpufreq-hw-epss, LUT stride 4. TSENS v2.4 status is
// signed deci-Celsius. Read only TM registers within the two 0x1ff apertures.
extern "C" uint32_t processor_avail_count;
extern "C" unsigned dby38_contacts;
extern "C" unsigned dby38_gpu[10];
static IOMemoryMap *power38[5];
static unsigned mapBad38;
static uint64_t perfTime38;
struct Perf38 {
    unsigned online,total,valid,flags,first,errors,samples,mask0,mask1;
    unsigned state[3],level[3],request[3],ceiling[3],en[3],perCore[3];
    int cpuMc,gpuMc;
};
static Perf38 perf38;
static Perf38 published38;
static uint64_t publishedTime38;
static unsigned publishGuard38,missed38;
static bool dby38Temperature(unsigned raw,int &mc){
    if(raw==~0u || !(raw&(1u<<21)))return false;
    int t=int(raw&0xfffu);
    if(t>=2048)t-=4096;
    if(t< -400 || t>1500)return false;
    mc=t*100;
    return true;
}
static unsigned dby38KHz(unsigned row){
    if(!row || row==~0u)return 0;
    return row>>30?(row&255u)*19200u:300000u;
}
static void dby38ReadDomain(Perf38 &r,unsigned d){
    IOMemoryMap *m=power38[d];
    r.state[d]=r.level[d]=r.request[d]=r.en[d]=r.perCore[d]=0;
    if(!m)return;
    const unsigned en=dby34_read(m,0);
    if(en==~0u || !(en&1u)){r.flags|=1u<<(5+d);return;}
    r.en[d]=1;
    const unsigned state=dby34_read(m,0x20), level=dby34_read(m,0x320), ctrl=dby34_read(m,0xb0);
    if(state==~0u || !(state&255u) || level>=40 || ctrl==~0u){
        r.flags|=1u<<(8+d);
        return;
    }
    r.state[d]=(state&255u)*19200u;
    r.level[d]=level;
    r.perCore[d]=ctrl&1u;
    r.request[d]=dby38KHz(dby34_read(m,0x100+4*level));
    if(!r.ceiling[d]){
        unsigned last=0;
        for(unsigned i=0;i<40;++i){
            const unsigned f=dby38KHz(dby34_read(m,0x100+4*i));
            if(!f || f<last)break;
            if(f==last){r.ceiling[d]=last;break;}
            last=f;
        }
    }
    if(!r.request[d] || !r.ceiling[d] || r.request[d]>r.ceiling[d])r.flags|=1u<<(11+d);
}
extern "C" int dby38_sample(unsigned update,int *gpu);
static uint64_t gpuHealth39;
// This file is inserted at the legacy display probe, already inside extern "C".
extern "C++" {
#include "DbyPerf39.h"
struct DbyHardware39 {
    unsigned read(unsigned d,unsigned offset){
        if(d>=3 || (offset!=0x320 && (offset<0x100 || offset>=0x1a0 || (offset&3))))__builtin_trap();
        return dby34_read(power38[d],offset);
    }
    void write(unsigned d,unsigned offset,unsigned row){
        if(d>=3 || offset!=0x320 || row>=40)__builtin_trap();
        *reinterpret_cast<volatile uint32_t *>(power38[d]->getVirtualAddress()+offset)=row;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};
}
static DbyBoost39 boost39,visible39;
static unsigned worker39,trdy39[2],badTrdy39[2],valid39[2];
static void dby39Worker(void *,wait_result_t){
    DbyHardware39 hw;
    thread_set_thread_name(current_thread(),"dby_perf");
    __atomic_store_n(&worker39,1u,__ATOMIC_RELEASE);
    for(;;){
        int gpu;
        (void)dby38_sample(1,&gpu);
        boost39.step(hw,perf38,__atomic_load_n(&dby38_contacts,__ATOMIC_ACQUIRE),
                     __atomic_load_n(&frame39,__ATOMIC_ACQUIRE),probeNowUs());
        IOSleep(32);
    }
}

static void dby38ReadSensors(Perf38 &r){
    r.gpuMc=r.cpuMc=-40001;r.mask0=r.mask1=0;
    for(unsigned b=0;b<2;++b){
        auto *m=power38[b+3];
        if(!m)continue;
        const unsigned ready=dby34_read(m,0xe4);
        if(ready==~0u){
            __atomic_fetch_add(&badTrdy39[b],1u,__ATOMIC_RELAXED);
            r.flags|=1u<<(14+b);continue;
        }
        // v2.4 conversion readiness can pulse low with individual STATUS.VALID
        // still set. Keep the transport observation, require each VALID bit.
        if(!(ready&1u))__atomic_fetch_add(&trdy39[b],1u,__ATOMIC_RELAXED);
        // Phandles 0x1a:1..14 CPU and clusters, 0x1a:15 / 0x1b:8 GPU.
        for(unsigned j=b?8u:1u;j<=(b?8u:15u);++j){
            int temp;
            bool ok=false;
            for(unsigned k=0;k<3;++k){
                unsigned raw=dby34_read(m,0xa0+4*j);
                if(dby38Temperature(raw,temp)){ok=true;break;}
                if(raw==~0u || (raw&(1u<<21)))break;
            }
            if(!ok){__atomic_fetch_add(&valid39[b],1u,__ATOMIC_RELAXED);continue;}
            (b?r.mask1:r.mask0)|=1u<<j;
            int &highest=(b || j==15)?r.gpuMc:r.cpuMc;
            if(temp>highest)highest=temp;
        }
    }
    if((r.mask0&0x7ffe)!=0x7ffe)r.flags|=1u<<16;
    if(!(r.mask0&0x8000) || !(r.mask1&0x100))r.flags|=1u<<17;
    r.valid=(r.flags&(1u<<17))==0;
}
// Only startup then the independent governor write the sample. GPU reads
// temperature and age together in a single atomic word, never a stale tier.
extern "C" __attribute__((noinline)) int dby38_sample(unsigned update,int *gpu){
    if(update){
        Perf38 &r=perf38;
        r.flags=mapBad38;
        r.online=__atomic_load_n(&processor_avail_count,__ATOMIC_ACQUIRE);
        r.total=ml_get_cpu_count();
        if(!r.online || !r.total || r.online>r.total || r.total>8)r.flags|=1u<<18;
        for(unsigned i=0;i<3;++i)dby38ReadDomain(r,i);
        dby38ReadSensors(r);
        if(r.flags){++r.errors;if(!r.first)r.first=r.flags;}
        ++r.samples;
        perfTime38=probeNowUs();
        const uint64_t pack=(perfTime38<<20)|(uint64_t(r.valid)<<19)|uint64_t(r.gpuMc+40001);
        __atomic_store_n(&gpuHealth39,pack,__ATOMIC_RELEASE);
        if(!__atomic_exchange_n(&publishGuard38,1u,__ATOMIC_ACQUIRE)){
            published38=r;visible39=boost39;
            publishedTime38=perfTime38;
            __atomic_store_n(&publishGuard38,0u,__ATOMIC_RELEASE);
        }else __atomic_fetch_add(&missed38,1u,__ATOMIC_RELAXED);
    }
    const uint64_t sample=__atomic_load_n(&gpuHealth39,__ATOMIC_ACQUIRE);
    const uint64_t elapsed=(probeNowUs()-(sample>>20))&((1ull<<44)-1);
    if(!sample || elapsed>250000u)return -2;
    if(sample&0x7ffffu)*gpu=int(sample&0x7ffffu)-40001;
    if(!(sample&(1u<<19)))return -1;
    return 1;
}
extern "C" __attribute__((noinline)) void sheng_cpufreq_probe(void){
    const unsigned pa[]={0x18591000,0x18592000,0x18593000,0xc263000,0xc265000};
    for(unsigned i=0;i<5;++i){
        auto *m=dby34_map(pa[i],i<3?0x1000:0x1ff);
        if(!m || !m->getVirtualAddress() || m->getLength()<(i<3?0x1000u:0x1ffu)){
            mapBad38|=1u<<i;
            if(m)m->release();
        }else power38[i]=m;
    }
    int gpu;
    (void)dby38_sample(1,&gpu);
    thread_t w=THREAD_NULL;
    kern_return_t status=kernel_thread_start(dby39Worker,nullptr,&w);
    if(status==KERN_SUCCESS)thread_deallocate(w);
    else __atomic_store_n(&worker39,0x80000000u|unsigned(status),__ATOMIC_RELEASE);
}
extern "C" void dby38_perf_status(char *,unsigned,unsigned);
extern "C" void dby38_perf_status(char *out,unsigned cap,unsigned part){
    if(__atomic_exchange_n(&publishGuard38,1u,__ATOMIC_ACQUIRE)){
        snprintf(out,cap,"DBY-U39 POWER: busy=1 part=%u",part);
        return;
    }
    const Perf38 r=published38;
    const DbyBoost39 gov=visible39;
    const uint64_t time=publishedTime38;
    __atomic_store_n(&publishGuard38,0u,__ATOMIC_RELEASE);
    const uint64_t age=probeNowUs()-time;
    if(part==0){
        snprintf(out,cap,"DBY-U39 CPUS: online=%u total=%u n=%u miss=%u ageMs=%llu flags=%x errors=%u first=%x kHz=%u/%u/%u",
            r.online,r.total,r.samples,__atomic_load_n(&missed38,__ATOMIC_RELAXED),(unsigned long long)(age/1000),r.flags,r.errors,r.first,r.state[0],r.state[1],r.state[2]);
    }else if(part==1){
        snprintf(out,cap,"DBY-U39 EPSS: lvl=%u/%u/%u req=%u/%u/%u max=%u/%u/%u en=%u%u%u split=%u%u%u",
            r.level[0],r.level[1],r.level[2],r.request[0],r.request[1],r.request[2],r.ceiling[0],r.ceiling[1],r.ceiling[2],
            r.en[0],r.en[1],r.en[2],r.perCore[0],r.perCore[1],r.perCore[2]);
    }else if(part==3){
        snprintf(out,cap,"DBY-U39 BOOST: work=%x state=%u on=%u goal=%u/%u/%u last=%u/%u/%u moves=%u/%u/%u n=%u down=%u",
            __atomic_load_n(&worker39,__ATOMIC_ACQUIRE),gov.state,gov.active,gov.top[0],gov.top[1],gov.top[2],
            gov.current[0],gov.current[1],gov.current[2],gov.changes[0],gov.changes[1],gov.changes[2],gov.demand,gov.restores);
    }else if(part==4){
        snprintf(out,cap,"DBY-U39 LIMIT: reason=%x errors=%u first=%x stop=%u hot=%u tripped=%u invalid=%u slow=%u low=%u/%u lost=%u/%u bad=%u/%u",
            gov.flags,gov.errors,gov.first,gov.blocked,gov.hot,gov.thermal,gov.sensorFail,gov.limited,
            __atomic_load_n(trdy39,__ATOMIC_RELAXED),__atomic_load_n(trdy39+1,__ATOMIC_RELAXED),
            __atomic_load_n(valid39,__ATOMIC_RELAXED),__atomic_load_n(valid39+1,__ATOMIC_RELAXED),
            __atomic_load_n(badTrdy39,__ATOMIC_RELAXED),__atomic_load_n(badTrdy39+1,__ATOMIC_RELAXED));
    }else{
        unsigned g[10];for(unsigned i=0;i<10;++i)g[i]=__atomic_load_n(dby38_gpu+i,__ATOMIC_ACQUIRE);
        snprintf(out,cap,"DBY-U39 TEMP: valid=%u cpuMc=%d gpuMc=%d mask=%x/%x dcvs=%u lv=%u load=%u changes=%u err=%u first=%x safe=%u why=%u contact=%u",
            unsigned(r.valid && age<=250000u),r.cpuMc,r.gpuMc,r.mask0,r.mask1,g[0],g[1],g[2],g[3],g[4],g[5],g[6],g[7],
            __atomic_load_n(&dby38_contacts,__ATOMIC_ACQUIRE));
    }
}

static unsigned dby34_clocks(IOMemoryMap *gcc,IOMemoryMap *cc,unsigned *r){
    r[1]=dby34_read(gcc,0xb00c);
    r[2]=dby34_read(gcc,0xb034);
    if((r[1]|r[2])>>31)return 2;
    r[3]=dby34_read(cc,0x3000);
    if(!(r[3]>>31)||r[3]==~0u)return 3;
    r[4]=dby34_read(cc,0x2080);
    r[5]=dby34_read(cc,0x200c);
    if((r[4]|r[5])>>31)return 4;
    return 0;
}
static unsigned dby34_sample(IOMemoryMap *gcc,IOMemoryMap *cc,IOMemoryMap *mdp,unsigned *r){
    if(!gcc||!cc||!mdp)return 1;
    unsigned rc=dby34_clocks(gcc,cc,r);
    if(rc)return rc;
    r[6]=dby34_read(mdp,0);
    if(r[6]!=0x60000000u)return 5;
    for(unsigned i=0;i<8;++i){
        unsigned pipe=(i<4?0x4000:0x24000)+(i%4)*0x2000;
        const unsigned offsets[]={0,8,0x14,0x24,0x30,0x38};
        for(unsigned j=0;j<6;++j)r[8+6*i+j]=dby34_read(mdp,pipe+offsets[j]);
    }
    for(unsigned i=0;i<2;++i){
        unsigned ctl=0x1000+i*0x200, intf=0x6a800+i*0x800;
        unsigned *v=r+56+i*6;
        v[0]=dby34_read(mdp,ctl);
        v[1]=dby34_read(mdp,ctl+4);
        v[2]=dby34_read(mdp,ctl+0xf4);
        v[3]=dby34_read(mdp,intf);
        v[4]=dby34_read(mdp,intf+0xac);
    }
    IOSleep(40);
    rc=dby34_clocks(gcc,cc,r);
    if(rc)return rc+10;
    for(unsigned i=0;i<2;++i)r[61+i*6]=dby34_read(mdp,0x6a8ac+i*0x800);
    if(r[61]==r[60] && r[67]==r[66])return 6;
    return 7; // observed counter change only, no proof of buffer latch
}
extern "C" __attribute__((noinline)) void dby34_probe(void){
    unsigned *r=dby34_route;
    IOMemoryMap *s=dby34_map(0x15000000,0x4000);
    if(s){
        r[68]=dby34_read(s,0x20);
        unsigned n=r[68]&255;
        if(n && n<=128){
            for(unsigned i=0;i<n;++i){
                unsigned smr=dby34_read(s,0x800+i*4);
                if(!(smr>>31))continue;
                for(unsigned k=0;k<2;++k){
                    if(((smr^(0x820+k*32))&0xffff)&~((smr>>16)&0x7fff))continue;
                    ++r[69+k*3];
                    r[70+k*3]=smr;
                    r[71+k*3]=dby34_read(s,0xc00+i*4);
                }
            }
        }else r[75]=2;
        s->release();
    }else r[75]=1;
    IOMemoryMap *gcc=dby34_map(0x100000,0xc000);
    IOMemoryMap *cc=dby34_map(0xaf00000,0x4000);
    IOMemoryMap *mdp=dby34_map(0xae01000,0x8f000);
    unsigned state=dby34_sample(gcc,cc,mdp,r);
    if(mdp)mdp->release();
    if(cc)cc->release();
    if(gcc)gcc->release();
    __atomic_store_n(r,state,__ATOMIC_RELEASE);
}

// DBY U34D: firmware-owned linear splash region 0x9c000000..0x9e300000.
// Hold all mappings for the boot lifetime. Do not change the IOMMU or panel mode.
unsigned dby34_flip[16];
static DbyLinear34 dbyLinear{};
unsigned dby35_vaCount;
char dby35_vaLines[8][192];
// Serialized by Adreno g.lock. Publish immutable first eight records.
extern "C" __attribute__((noinline)) void dby35_va(const char *name,unsigned pid,unsigned slot,
    uint64_t bytes,uint64_t used,uint64_t peak,uint64_t capacity,unsigned cause){
    unsigned n=__atomic_load_n(&dby35_vaCount,__ATOMIC_RELAXED);
    if(n<8){
        char clean[21]={};
        for(unsigned i=0;i<20 && name[i];++i)clean[i]=(name[i]>' ' && name[i]<127)?name[i]:'_';
        snprintf(dby35_vaLines[n],192,"DBY-U39 VA: n=%u us=%llu pid=%u slot=%u size=%llu used=%llu peak=%llu cap=%llu why=%u name=%s",
            n+1,(unsigned long long)probeNowUs(),pid,slot,(unsigned long long)bytes,
            (unsigned long long)used,(unsigned long long)peak,(unsigned long long)capacity,cause,clean);
    }
    __atomic_store_n(&dby35_vaCount,n+1,__ATOMIC_RELEASE);
}
// serial writer: presenter gate or exclusive in-flight commit. Read via epoch.
uint64_t dby35_trace[17]; // epoch, q, gpu, submit, clear, lane1, lane2, addr, retire, next, sums[7]
unsigned dby35_guard[9]; // owned, stopped, reason, GPU, exit, CPU refused, first CPU, rejected, close during wait
extern "C" __attribute__((noinline)) void dby35_stop(unsigned why){
    unsigned zero=0;
    __atomic_compare_exchange_n(dby35_guard+2,&zero,why,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    __atomic_store_n(dby35_guard+1,1u,__ATOMIC_RELEASE);
}
extern "C" __attribute__((noinline)) void dby35_begin(){
    __atomic_store_n(dby35_guard,1u,__ATOMIC_RELEASE);
    const auto prev=__atomic_load_n(dby35_trace+8,__ATOMIC_ACQUIRE);
    if(prev && !__atomic_load_n(dby35_trace+9,__ATOMIC_ACQUIRE)){
        const auto now=probeNowUs();
        __atomic_fetch_add(dby35_trace,1ULL,__ATOMIC_SEQ_CST);
        __atomic_store_n(dby35_trace+9,now,__ATOMIC_RELAXED);
        __atomic_fetch_add(dby35_trace+16,now-prev,__ATOMIC_RELAXED);
        __atomic_fetch_add(dby35_trace,1ULL,__ATOMIC_RELEASE);
    }
}
static IOMemoryMap *dg,*dc,*dm,*ds;
static unsigned cb4,streamSlot,initialFsr;
static IODeviceMemory *pair34;
struct DbyHardware {
    unsigned rd(unsigned offset){return dby34_read(dm,offset);}
    void wr(unsigned offset,unsigned x){
        *reinterpret_cast<volatile unsigned *>(dm->getVirtualAddress()+offset)=x;
    }
    void barrier(){__asm__ volatile("dsb sy" ::: "memory");}
    uint64_t us(){return probeNowUs();}
    void pause(){IOSleep(1);}
    bool live(){
        unsigned clocks[6]={};
        if(dby34_clocks(dg,dc,clocks) ||
           dby34_read(ds,0x800+4*streamSlot)!=0x84020820 ||
           dby34_read(ds,0xc00+4*streamSlot)!=4)return false;
        const unsigned ctl=dby34_read(ds,cb4),fsr=dby34_read(ds,cb4+0x58);
        __atomic_store_n(dby34_flip+10,ctl,__ATOMIC_RELEASE);
        __atomic_store_n(dby34_flip+11,fsr,__ATOMIC_RELEASE);
        // SMMUv2 FSR[10:9] FORMAT. Reject every other set bit and format drift.
        return ctl==0xe0 && fsr==initialFsr && !(fsr&~0x600u);
    }
};
static unsigned dby34_init_pair(){
    unsigned *r=dby34_route;
    if(__atomic_load_n(r,__ATOMIC_ACQUIRE)!=7 || r[69]!=1 || r[70]!=0x84020820 || r[71]!=4)return 1;
    if(r[56]!=0x1000005 || r[57]!=0x1000028 || r[58]!=6 || r[59]!=1 ||
       r[60]==r[61] || r[66]==r[67] || r[64])return 2;
    for(unsigned k=0;k<2;++k){
        unsigned *p=r+8+6*k;
        if(p[0]!=0xa000320 || p[1]!=800*k || p[2]!=0x9c000000 ||
           p[3]!=6400 || p[4]!=0x237ff || p[5]!=0x80000000)return 3;
    }
    dg=dby34_map(0x100000,0xc000);dc=dby34_map(0xaf00000,0x4000);
    dm=dby34_map(0xae01000,0x8f000);ds=dby34_map(0x15000000,0x100000);
    if(!dg || !dc || !dm || !ds)return 4;
    unsigned id=dby34_read(ds,0x24),n=id&255,stride=(id>>31)?65536:4096;
    unsigned pages=1u<<(((id>>28)&7)+1);
    if(n<=4 || n>128 || (pages+n)*stride>0x100000 || r[68]!=0x4c017e57)return 5;
    cb4=(pages+4)*stride;
    for(streamSlot=0;streamSlot<(r[68]&255);++streamSlot)
        if(dby34_read(ds,0x800+4*streamSlot)==r[70])break;
    if(streamSlot==(r[68]&255))return 6;
    dby34_flip[10]=dby34_read(ds,cb4);
    initialFsr=dby34_flip[11]=dby34_read(ds,cb4+0x58);
    DbyHardware hw;
    if(!hw.live())return 7;
    pair34=IODeviceMemory::withRange(0x9c000000,32768000);
    if(!pair34)return 8;
    return 9;
}
extern "C" IOMemoryDescriptor *dby34_pair(IOMemoryMap *m){
    if(!dby_orientation || m->getPhysicalAddress()!=0x9c000000 || m->getLength()!=16384000 ||
       dbyW!=2560 || dbyH!=1600 || dbyStride!=1600){
        __atomic_fetch_add(dby34_flip+12,1u,__ATOMIC_RELAXED);
        return nullptr;
    }
    if(__atomic_load_n(dby34_flip,__ATOMIC_ACQUIRE)!=9)return nullptr;
    pair34->retain();
    __atomic_store_n(dby34_flip+1,1u,__ATOMIC_RELEASE);
    return pair34;
}
extern "C" unsigned dby34_next(){
    if(__atomic_load_n(dby35_guard+1,__ATOMIC_ACQUIRE) || dbyLinear.frozen){
        __atomic_fetch_add(dby35_guard+7,1u,__ATOMIC_RELAXED);
        return 0; // invalid wire version; presenter refuses delivery
    }
    if(!__atomic_load_n(dby34_flip+1,__ATOMIC_ACQUIRE)){
        __atomic_fetch_add(dby34_flip+2,1u,__ATOMIC_RELAXED);
        unsigned zero=0;
        __atomic_compare_exchange_n(dby34_flip+3,&zero,10u,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
        return 2;
    }
    dby35_begin();
    return 35-dbyLinear.front;
}
extern "C" __attribute__((noinline)) bool dby34_commit(uint64_t seq,unsigned version){
    DbyHardware hw;
    const DbyLinear34::Route route={3,0,0,6400,2560,{0xa000320,0xa000320},{0,800},0x237ff,6,{0x1000005,0x1000028}};
    const DbyLinear34::Surface surfaces[]={{0x9c000000,16384000},{0x9cfa0000,16384000}};
    static_assert(0x9c000000ull+16384000==0x9cfa0000ull,"linear page");
    const auto start=hw.us();
    auto rc=dbyLinear.flip(hw,route,surfaces,version-34,seq,true);
    __atomic_fetch_add(dby35_trace,1ULL,__ATOMIC_SEQ_CST);
    if(rc!=DbyLinear34::Ok){
        dbyLinear.frozen=true;
        dby35_stop(100u+unsigned(rc));
    }else{
        const auto &d=dbyLinear;
        const uint64_t t[]={seq,start,d.submitUs,d.clearUs,d.edgeUs[0],d.edgeUs[1],d.addressUs,d.retireUs,0};
        for(unsigned i=0;i<9;i++)__atomic_store_n(dby35_trace+1+i,t[i],__ATOMIC_RELAXED);
        for(unsigned i=2;i<=7;i++)__atomic_fetch_add(dby35_trace+8+i,t[i]-t[i==2?1:2],__ATOMIC_RELAXED);
    }
    unsigned v[]={unsigned(dbyLinear.submitted),unsigned(dbyLinear.latched),unsigned(dbyLinear.retired),
                  dbyLinear.front,dbyLinear.failures,dbyLinear.firstError};
    for(unsigned k=0;k<6;++k)__atomic_store_n(dby34_flip+4+k,v[k],__ATOMIC_RELAXED);
    __atomic_store_n(dby34_flip+13,unsigned(rc),__ATOMIC_RELEASE);
    __atomic_fetch_add(dby34_flip+14,unsigned(hw.us()-start),__ATOMIC_RELAXED);
    __atomic_fetch_add(dby35_trace,1ULL,__ATOMIC_RELEASE);
    return rc==DbyLinear34::Ok;
}

void native_legacy_display_late_probe(void) {
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
    pipa_software_aes_probe();
#endif
    pipa_swpac_patcher_init();
    pipa_swpac_probe();
    pipa_source_storage_probe();
    native_keystore_probe();
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
    {
        unsigned eth=1;
        PE_parse_boot_argn("pipa-eth",&eth,sizeof(eth));
        if(eth) pipa_ethernet_probe();
    }
#endif
    sheng_cpufreq_probe();
    sheng_gpu_power_probe();
    native_gpu_probe();
    dby34_probe();
    __atomic_store_n(dby34_flip,dby34_init_pair(),__ATOMIC_RELEASE);
    unsigned usbRequested=0;
    if(PE_parse_boot_argn("qcom-usb-debug",&usbRequested,sizeof(usbRequested)) && usbRequested)
        __atomic_store_n(&dby_usb_indicator,dby_usb_ready?1u:3u,__ATOMIC_RELEASE);
    if(dby_usb_ready){
        thread_t ut=THREAD_NULL;
        if(kernel_thread_start(dbyUSBWorker,nullptr,&ut)==KERN_SUCCESS){
            thread_deallocate(ut);
            // Create from the unbound probe, not the owner-CPU poll thread.
            thread_t reporter=THREAD_NULL;
            if(kernel_thread_start(dbyUSBReports,nullptr,&reporter)==KERN_SUCCESS)
                thread_deallocate(reporter);
        }else __atomic_store_n(&dby_usb_indicator,3u,__ATOMIC_RELEASE);
    }
    native_touch_probe();
    sheng_wifi_probe();
    sheng_adsp_probe();
    sheng_battery_probe();
    sheng_audio_probe();
    sheng_buttons_probe();
    sheng_backlight_probe();
    sheng_dpu_probe();
    native_hid_input_probe();
    IOService *display=pendingLegacyDisplay;if(!display)return;pendingLegacyDisplay=nullptr;
    native_legacy_surface_status=OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
    OSDictionary *matching=IOService::nameMatching("IOSurfaceRoot");
    IOService *surface=matching?IOService::waitForMatchingService(matching,10000000000ULL):nullptr;
#else
    OSDictionary *matching=IOService::nameMatching("IOCoreSurfaceRoot");
    IOService *surface=matching?IOService::waitForMatchingService(matching,60000000000ULL)/* TCG: IOSurfaceRoot publishes just past 5s; the original Apple wait is UINT64_MAX */:nullptr;
#endif
    native_legacy_surface_found=surface!=nullptr;OSSafeReleaseNULL(surface);OSSafeReleaseNULL(matching);
    PE_Video video={};
    if(!native_legacy_surface_status && native_legacy_surface_found && !PE_current_console(&video)
        && video.v_baseAddr && video.v_width && video.v_height && video.v_depth==32
        && !video.v_rotate && video.v_width<=16384 && video.v_height<=16384
        && video.v_rowBytes>=video.v_width*4 && video.v_rowBytes<=UINT64_MAX/video.v_height) {
        native_legacy_video_base=video.v_baseAddr;native_legacy_video_bytes=video.v_rowBytes*video.v_height;
        // A real firmware framebuffer resource, with addresses and extent
        // obtained from the actual GOP handoff. It has no invented compatible,
        // display list, panel timing, GPU/fence completion or vendor registers.
        native_legacy_stage=4;IOPlatformDevice *nub=new IOPlatformDevice;
        native_legacy_nub=(uintptr_t)nub;bool nubAttached=false,nubStarted=false,attached=false,started=false;
        IORegistryEntry *displayTreeParent=nullptr;bool dtAttached=false;
        IOService *parent=IOService::getResourceService();
        IODeviceMemory *memory=IODeviceMemory::withRange(video.v_baseAddr,video.v_rowBytes*video.v_height);
        OSArray *ranges=OSArray::withCapacity(1);
        if(nub && memory && ranges && parent && nub->init()) {
            ranges->setObject(memory);nub->setDeviceMemory(ranges);nub->setName("NativeGOPFramebuffer");
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
            {
                const uint32_t dotsPerInch=275;
                if(OSData *pitch=OSData::withBytes(&dotsPerInch,sizeof(dotsPerInch))){nub->setProperty("dot-pitch",pitch);pitch->release();}
                uint32_t nubRot=0u;
                unsigned rotArg=0;
                if(PE_parse_boot_argn("dby-rot",&rotArg,sizeof(rotArg)) || PE_parse_boot_argn("pipa-rot",&rotArg,sizeof(rotArg))) {
                    nubRot=(rotArg==0u||rotArg==90u||rotArg==180u||rotArg==270u)?rotArg:0u;
                }
                if(OSData *rotData=OSData::withBytes(&nubRot,sizeof(nubRot))){nub->setProperty("display-rotation",rotData);rotData->release();}
            }
#endif
            nubAttached=nub->attach(parent);if(nubAttached)nubStarted=nub->start(parent);
            if(nubStarted) {
                unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
                if(phase==4) {
                    // This is the actually implemented GOP display subsystem,
                    // attached to its real IOPlatformDevice memory resource.
                    // No Apple/vendor compatible or panel timing is supplied.
                    displayTreeParent=IORegistryEntry::fromPath("/arm-io",gIODTPlane);
                    const char type[]="display-subsystem";OSData *data=OSData::withBytes(type,sizeof(type));
                    if(displayTreeParent && data && nub->setProperty("device_type",data)) {
                        nub->setName("gop-display",gIODTPlane);dtAttached=nub->attachToParent(displayTreeParent,gIODTPlane);
                    }
                    OSSafeReleaseNULL(data);native_legacy_dt_attached=dtAttached;
                }
                if(phase==3) {
                    IOService *presenter=native_gop_presenter_create();bool presenterAttached=false;
                    if(presenter && presenter->init() && (presenterAttached=presenter->attach(nub)) && presenter->start(nub)) {
                        // Explicit own transport service only. The incomplete
                        // original framebuffer backend is never published.
                        activeGOPPresenter=presenter;activeGOPNub=nub;nub=nullptr;nubAttached=false;nubStarted=false;
                    } else {if(presenterAttached)presenter->detach(nub);OSSafeReleaseNULL(presenter);}
                } else {
                    SInt32 score=0;native_legacy_probe_match=(phase!=4 || dtAttached) && display->probe(nub,&score)==display;
                    if(native_legacy_probe_match)attached=display->attach(nub);
                    if(attached){native_legacy_stage=5;started=display->start(nub);native_legacy_start_result=started;}
                    if(started && phase==4) {
                        activeLegacyDisplay=display;activeGOPNub=nub;native_legacy_stage=10;
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
                        {
                            unsigned char *base=reinterpret_cast<unsigned char *>(display);
                            uint32_t req=*reinterpret_cast<volatile uint32_t *>(base+8652);
                            uint32_t pow=*reinterpret_cast<volatile uint32_t *>(base+8656);
                            if(!req)*reinterpret_cast<volatile uint32_t *>(base+8652)=1;
                            if(!pow)*reinterpret_cast<volatile uint32_t *>(base+8656)=1;
                            __asm__ volatile("dsb ishst" ::: "memory");
                            IOLog("dby-fb: power state req=%u->1 pow=%u (26C5035r +8652/+8656)\n",req,pow);
                        }
                        display->retain();
                        thread_t dt=nullptr;
                        if(kernel_thread_start(attachAppleDisplayObject,display,&dt)==KERN_SUCCESS)thread_deallocate(dt);
                        else display->release();
#endif
                        {
                            unsigned gpu=0;PE_parse_boot_argn("fb-gpu",&gpu,sizeof gpu);if(!gpu)PE_parse_boot_argn("sheng-fb-gpu",&gpu,sizeof gpu);
                            if(gpu==1) {
                                IOService *handoff=native_gop_presenter_create();
                                // Not a child of the display subsystem's node: the original display code enumerates that node's children (int-075/077:
                                // SpringBoard found no display and crashed with the presenter attached there, registered or not).
                                IOService *home=IOService::getResourceService();
                                bool handoffAttached=false;
                                if(handoff && home)native_gop_presenter_set_source(handoff,nub);
                                if(handoff && home && handoff->init() && (handoffAttached=handoff->attach(home)) && handoff->start(home))gpuHandoffPresenter=handoff;
                                else {if(handoffAttached)handoff->detach(home);OSSafeReleaseNULL(handoff);}
                            }
                        }
                        finishUnitScalePolicy(true);
                        OSSafeReleaseNULL(displayTreeParent);
                        native_legacy_display_checkpoint();return;
                    }
                }
            }
        }
        native_legacy_stage=6;finishUnitScalePolicy(false);
        if(started)display->stop(nub);if(attached)display->detach(nub);
        if(dtAttached)nub->detachFromParent(displayTreeParent,gIODTPlane);
        if(nubStarted)nub->stop(parent);if(nubAttached)nub->detach(parent);
        OSSafeReleaseNULL(ranges);OSSafeReleaseNULL(memory);OSSafeReleaseNULL(nub);
        OSSafeReleaseNULL(displayTreeParent);
    }
    native_legacy_stage=7;display->release();native_legacy_released=1;native_legacy_stage=8;
    native_legacy_display_checkpoint();
}
}
