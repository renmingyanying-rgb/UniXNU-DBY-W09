#include <cassert>
#include <cstdint>
#include <cstdio>
using IOReturn=int;
enum {kIOReturnSuccess=0,kIOReturnBadArgument=-1,kIOReturnError=-2,kIOReturnIOError=-3,kIOReturnAborted=-4,kIOReturnNotReady=-5};
struct NGPStage33 {struct {unsigned reserved;} done;uint64_t prior,encode,commit,wait;};
struct NGPCheck37 {unsigned same,bad,unstable,error;};
uint64_t dby37_pixels[10];
unsigned dby39_retry[4],dby39_reset_epoch,dby39_reset_ok;
struct Ref {int refs=1;void release(){assert(refs==1);refs--;}};
#define OSSafeReleaseNULL(x) do{if(x){(x)->release();(x)=nullptr;}}while(0)
unsigned dby_orientation=1,dby32_stats[6],dby34_flip[16],dby35_guard[9];
uint64_t dby33_stage[9],native_gop_gpu_failures,native_gop_gpu_completions,native_gop_gpu_abandoned;
int callbacks,last,stopped,paints;
bool held;
void IOLockLock(int*){assert(!held);held=true;}
void IOLockUnlock(int*){assert(held);held=false;}
void IOLockWakeup(int*,void*,bool){assert(held);}
void native_legacy_gpu_complete(void*,int rc){assert(!held);++callbacks;last=rc;}
void dby32_painted(unsigned){++paints;}
void dby35_stop(unsigned why){assert(!stopped);stopped=why;}
struct NativeGOPPresenter{
 int lock,*gate=&lock;
 bool online=true,retried39=false;unsigned epoch39=0;uint64_t swapSequence=7;
 bool committing=false,gpuClient=true,rotationClient=true;
 void *session=this;
 unsigned targetVersion=35,paintMode=1;
 Ref m,r;
 struct Swap {bool offered,delivered;uint64_t sequence;Ref *map,*memory;void *display;};
 Swap swap{true,true,7,&m,&r,this};
 void dropKept(){assert(!held);}
 void abandonSwap(void*);
 IOReturn completeSwap(void*,uint64_t,int,const NGPStage33*,const NGPCheck37* = nullptr);
};
NativeGOPPresenter *active;
unsigned mode;
bool dby34_commit(uint64_t seq,unsigned v){
 assert(seq==(mode<7?7u:8u) && v==35 && !held && active->committing);
 assert(active->completeSwap(active,7,0,nullptr)==kIOReturnBadArgument);
 if(mode==1 || mode==2)active->abandonSwap(active);
 assert(active->m.refs && active->r.refs && !callbacks);
 return mode!=2;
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

int main(){
 for(mode=0;mode<7;mode++){
    NativeGOPPresenter p;active=&p;callbacks=last=paints=stopped=0;
    NGPStage33 stage{{(35u<<8)|4},1,2,3,4};
    p.abandonSwap(&mode);
    assert(p.session==&p && !callbacks);
    assert(p.completeSwap(&mode,7,0,&stage)==kIOReturnBadArgument);
    assert(p.completeSwap(&p,6,0,&stage)==kIOReturnBadArgument);
    if(mode==3)p.abandonSwap(&p);
    else{
      if(mode==4)stage.done.reserved=4;
      NGPCheck37 check{94,1,1,0};
      int rc=p.completeSwap(&p,7,mode==5?-2:0,mode==6?nullptr:&stage,&check);
      assert((rc==0)==(mode<2));
    }
    assert(callbacks==1 && !p.r.refs && !p.m.refs && !held && !p.swap.offered);
    assert((last==0)==(mode<2) && paints==int(mode<2));
    assert(stopped==(mode==3?2:mode>=4?1:0));
    p.abandonSwap(&p);
    assert(callbacks==1);
 }
 assert(dby35_guard[8]==2 && dby35_guard[4]==1 && dby35_guard[3]==3);
 assert(dby37_pixels[0]==3 && dby37_pixels[1]==282 && dby37_pixels[2]==3 && dby37_pixels[3]==3 && dby37_pixels[7]==3 && dby37_pixels[8]==7);
 for(unsigned retry=0;retry<4;++retry){
    NativeGOPPresenter p;active=&p;callbacks=last=paints=stopped=0;
    NGPStage33 stage{{(35u<<8)|4},1,2,3,4};
    dby39_reset_epoch=1;dby39_reset_ok=retry==2?0u:1u;
    int rc=p.completeSwap(&p,7,0,&stage);
    if(retry==2)assert(rc==kIOReturnError && stopped==1 && callbacks==1 && !p.r.refs && !p.m.refs);
    else{
      assert(rc==kIOReturnNotReady && !callbacks && !paints && !held && !stopped);
      assert(p.swap.offered && !p.swap.delivered && p.swap.sequence==8 && !p.m.refs && p.r.refs);
      assert(p.completeSwap(&p,7,0,&stage)==kIOReturnBadArgument);
      if(retry==3) {
          p.abandonSwap(&p);
          assert(last==kIOReturnAborted && callbacks==1 && !p.r.refs);
      } else {
          p.epoch39=1;p.targetVersion=35;p.swap.delivered=true;p.swap.map=&p.m;p.m.refs=1;
          if(retry==1)dby39_reset_epoch=dby39_reset_ok=2;
          assert(p.completeSwap(&p,7,0,&stage)==kIOReturnBadArgument);
          rc=p.completeSwap(&p,8,0,&stage);
          assert((rc==0)==(retry==0) && paints==int(retry==0) && stopped==int(retry==1));
          assert(callbacks==1 && !p.m.refs && !p.r.refs && !held);
      }
    }
 }
 assert(dby39_retry[0]==3 && dby39_retry[1]==2 && dby39_retry[2]==7 && dby39_retry[3]==1);
 puts("PASS epoch crossing, retry with new id, old completion rejected, abort, no premature callback");
 puts("PASS actual completeSwap/abandonSwap: unlocked wait, close during success/failure, foreign/stale/duplicate, missing/wrong target, GPU error, refs/callback exactly once");
}
