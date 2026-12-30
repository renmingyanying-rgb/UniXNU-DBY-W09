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
