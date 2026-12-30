#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
using IOReturn=int;
enum {kIOReturnSuccess=0,kIOReturnTimeout=-1,kIOReturnBusy=-2,kIOReturnNotReady=-3,kIOReturnAborted=-4,kIOReturnIOError=-5};
enum : uint32_t {NativeAdrenoRingStallWords=22};
static bool held;
static bool IOLockTryLock(int*){if(held)return false;return held=true;}
static void IOLockLock(int*){assert(!held);held=true;}
static void IOLockUnlock(int*){assert(held);held=false;}
extern "C" {unsigned dby39_reset_epoch;}
struct NativeAdrenoRingClock {
 void *cookie;
 uint64_t (*now_us)(void *);
 int (*idle)(void*);
 int (*sleep_fence)(void*,bool(*)(void*),void*,uint32_t);
};
struct NativeAdrenoRing {
 uint32_t hw=5969,end=5977,progress=0,drains=0,kicks=0;
 int readerr=0,cperr=0,kickerr=0,drainerr=0;
 uint32_t lastSubmitted(){return end;}
 IOReturn fenceValue(uint32_t *f){assert(held);*f=hw;return readerr;}
 bool fencePassed(uint32_t f){return int32_t(hw-f)>=0;}
 IOReturn stallState(uint32_t *cp){assert(held);cp[8]=42;cp[10]=0x68662000;cp[12]=progress;return cperr;}
 IOReturn kick(){assert(held);++kicks;return kickerr;}
 IOReturn drainBus(uint32_t *ack){assert(held);++drains;ack[0]=ack[1]=0x01;return drainerr;}
 IOReturn ibBefore(uint32_t addr,uint64_t *ib,uint32_t *sz){assert(addr==42);*ib=0x68662000;*sz=32;return kIOReturnSuccess;}
 unsigned generation(){return 6;}
} ring;
struct NativeAdrenoVm {
 uint32_t invalidations=0;
 IOReturn faultState(uint32_t *fault){fault[0]=7;return kIOReturnSuccess;}
 IOReturn invalidateTlb(){assert(held);++invalidations;return kIOReturnSuccess;}
 IOReturn peekWordsUncached(uint64_t a,uint32_t *p,unsigned n) const {assert(n==16 && a>=0x68662000);memset(p,42,4*n);return kIOReturnSuccess;}
 uint64_t handleAt(uint64_t a){assert(a==0x68662000);return 1;}
} vm;
struct NativeAdrenoRecovery{int status;};
struct NativeAdrenoSubmit {
 NativeAdrenoVm *vm_=&vm;
 NativeAdrenoRing *ring_=&ring;
 unsigned resets=0,rooms=8;
 int sweep=0,result=0;
 bool poison=false,restart_=true;
 void *restart_cookie_=nullptr;
 uint32_t stall_fence_=0,stall_timeouts_=0,stall_stage_=0,stall_snapshots_=0;
 uint64_t stall_began_us_=0,stall_last_us_=0,stall_hard_began_us_=0;
 uint32_t stall_last_rptr_=0,stall_last_ib1_=0,stall_last_rem_=0;
 bool stall_cp_valid_=false;
 struct Job{unsigned vm_next=105;} job;
 Job *find(unsigned id){assert(id==ring.hw+1);return &job;}
 void noteStall(uint32_t,const NativeAdrenoRingClock *);
 int recover(bool restart,void*,const NativeAdrenoRingClock*,NativeAdrenoRecovery *out,unsigned){
    assert(held && restart && ring.drains);++resets;
    ++dby39_reset_epoch;
    if(result)poison=true;else ring.hw=ring.end;
    return out->status=result;
 }
 bool poisoned(){return poison;}
 unsigned outstanding(){assert(held);return rooms;}
 int retireCompleted(){assert(held);rooms=ring.end-ring.hw;return sweep;}
 int wait(uint32_t f,const NativeAdrenoRingClock *clock,unsigned budget) {
    assert(held && !clock->sleep_fence && !clock->idle && budget==1 && f==ring.hw+1);
    noteStall(ring.hw,clock);return kIOReturnTimeout;
 }
} sub;
static uint64_t tm;
static bool live=true,closing=false;
static int how=0;
static uint64_t getclock(void*){return tm;}
static int sleepfn(void*,bool(*passed)(void*),void *ctx,uint32_t us){
 assert(!held && us && us<=2000 && !passed(ctx));
 tm+=us;
 if(how==1 && tm==7000)++ring.hw;
 if(how==2)closing=true;
 if(how==3)++dby39_reset_epoch;
 if(how==4)return -1;
 if(how==5)live=false;
 if(how==6)ring.readerr=-8;
 if(how==7)sub.sweep=-9;
 return kIOReturnSuccess;
}
struct Published{
 int lockv=0,*lock=&lockv;
 NativeAdrenoRingClock clock{nullptr,getclock,nullptr,sleepfn};
 NativeAdrenoRing *ring=nullptr;
 NativeAdrenoSubmit *submit=&sub;
} g;
#include "watch.inc"
#include "extracted-stall.inc"
int main(){
 g.ring=&ring;
 // A2971: 8 IB batches, no user waits long enough to trigger hangcheck.
 const uint64_t began=202779677;
 for(tm=began;tm<began+22139476;tm+=32000) {
   uint32_t old=sub.resets;
   dby39_watch();assert(!held);
   if(old!=sub.resets){
     assert(tm-began>=1500000 && tm-began<1700000);
     printf("PASS stalled CP restarted at %llu us in model, jobs %u..%u, without application timeouts\n",
       (unsigned long long)(tm-began),5970,5977);
   }
 }
 assert(vm.invalidations==1 && ring.kicks==1 && ring.drains==1 && sub.resets==1);
 assert(dby39_watch_stats[4]>=22 && dby39_watch_stats[8]==0 && dby39_watch_stats[20]==0);
 assert(native_adreno_stall[0]==5970 && native_adreno_stall_mem[0]==7);
 for(unsigned m=0;m<100000;++m) {
   ++ring.end;tm+=32000;dby39_watch();ring.hw=ring.end;
 }
 assert(ring.kicks==1 && ring.drains==1 && sub.resets==1);
 ++ring.end;
 for(unsigned m=0;m<200;++m){
    ++ring.progress;tm+=32000;dby39_watch();
 }
 assert(ring.drains==1 && sub.resets==1 && dby39_watch_stats[23]>4);
 held=true;dby39_watch();assert(held && dby39_watch_stats[1]==1);held=false;
 ring.readerr=-8;dby39_watch();assert(dby39_watch_stats[2]==1);
 ring.readerr=0;ring.hw=ring.end+1;dby39_watch();assert(dby39_watch_stats[2]==2);
 ring.hw=ring.end;dby39_watch();ring.end++;
 ring.kickerr=-14;ring.drainerr=-15;sub.result=-16;
 for(unsigned i=0;i<60;++i){tm+=32000;dby39_watch();}
 assert(sub.resets==2 && sub.poison && dby39_watch_stats[20]==3);
 assert(dby39_watch_stats[21]==((17ull<<32)|uint32_t(-14)));
 puts("PASS progress, 100000 normal fences, moving CP, busy lock, invalid fence, kick/drain/restart errors, poison");
 for(how=0;how<=7;++how){
    ring={};sub={};held=true;live=true;closing=false;tm=1000;
    const int result=dby39_room(live,closing);assert(held && tm<=25000);
    const int expect[]={kIOReturnBusy,kIOReturnSuccess,kIOReturnNotReady,kIOReturnAborted,
       kIOReturnAborted,kIOReturnNotReady,-8,-9};
    assert(result==expect[how]);
    if(how==0)assert(tm==25000);
    if(how==1)assert(tm==7000 && sub.rooms==7);
 }
 assert(dby39_watch_stats[9]==8 && dby39_watch_stats[10]==1 && dby39_watch_stats[13]==1 && dby39_watch_stats[14]==1);
 puts("PASS 24 ms full budget, 6 ms IRQ slot, closing/reset/interrupted/disconnect/counter/sweep errors");
}
