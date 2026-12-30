extern "C" {volatile uint32_t native_adreno_stall[2+NativeAdrenoRingStallWords];volatile uint32_t native_adreno_stall_mem[4+3*17+4];}
/* 16 words of the IB at start, from 12 dwords before the dword the thread has reached (size minus what remains). */
static void peekIb(const NativeAdrenoVm *vm,uint64_t start,uint32_t size,uint32_t remaining,volatile uint32_t *slot)
{
    uint32_t words[16]={};
    const uint32_t reached=remaining<=size?size-remaining:0,first=reached>12?reached-12:0;
    if(vm->peekWordsUncached(start+4ull*first,words,16))for(unsigned i=0;i<16;++i)words[i]=0xdeadbeef;
    slot[0]=first;
    for(unsigned i=0;i<16;++i)slot[1+i]=words[i];
}
/* 16 words around a fetch address whose IB start is unknown: from 12 words before it, or nearer when that crosses into no buffer. */
static void peekFetch(const NativeAdrenoVm *vm,uint64_t fetch,volatile uint32_t *slot)
{
    uint32_t words[16]={},before=12;
    while(before && vm->peekWordsUncached(fetch-4*before,words,16))before-=4;
    if(!before && vm->peekWordsUncached(fetch,words,16))for(unsigned i=0;i<16;++i)words[i]=0xdeadbeef;
    slot[0]=0xffff0000u+before;
    for(unsigned i=0;i<16;++i)slot[1+i]=words[i];
}
/* A fence that has been stopped for this long is a GPU hang, not a slow frame: reset through the board's hook. */
enum : uint64_t {StallRestartUs=1500000};
/* How long fences stayed pending from their first timed-out wait to their last: [i] under 1 << i ms for i < 7, [7] 64 ms or more. */
extern "C" {volatile uint32_t native_adreno_fence_pending[8];}
/* What the stall handler tried: [0] attempts, [1] the fence of the last attempt, [2] attempts after which that fence completed, [3] the
 * timed-out waits that fence had seen when it did. */
/* [4] bus drains, [5] client halt acknowledge, [6] arbiter halt acknowledge, [7] the fence of the last drain, [8] drains after which that fence completed */
extern "C" {volatile uint32_t native_adreno_unstick[15];}
extern "C" uint64_t dby39_watch_stats[24];
extern "C" void dby39_cancel(uint32_t,uint32_t);
static void dby39_recovery(unsigned index, IOReturn status) {
    __atomic_fetch_add(dby39_watch_stats+index,1ULL,__ATOMIC_RELAXED);
    if(status) {
        __atomic_fetch_add(dby39_watch_stats+20,1ULL,__ATOMIC_RELAXED);
        uint64_t zero=0;
        __atomic_compare_exchange_n(dby39_watch_stats+21,&zero,(uint64_t(index)<<32)|uint32_t(status),false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
    }
}
static bool stage_due(uint32_t stage,uint32_t before,uint64_t pending,uint64_t after_us)
{
    return stage==before && pending>=after_us;
}
/* The CP snapshot is taken at 50 ms and at 1 s of one stall. */
static bool snapshot_due(uint32_t *taken,uint64_t pending)
{
    const uint32_t want=pending>=1000000?2:pending>=50000?1:0;
    if(want<=*taken)return false;
    *taken=want;return true;
}
void NativeAdrenoSubmit::noteStall(uint32_t observed,const NativeAdrenoRingClock *clock)
{
    const uint32_t next=observed+1;   /* the fence the CP is working on */
    /* Pattern B guard: if the CP already retired `next` between timeout expiry and entering noteStall, do not record or unstick a finished fence. */
    uint32_t live=0;
    const uint32_t last=ring_->lastSubmitted();
    if(ring_->fenceValue(&live)==kIOReturnSuccess && static_cast<int32_t>(live-next)>=0 && static_cast<int32_t>(live-last)<=0)return;
    const uint64_t now=clock && clock->now_us?clock->now_us(clock->cookie):0;
    if(next!=stall_fence_) {
        if(stall_timeouts_ && now) {
            const uint64_t ms=(stall_last_us_-stall_began_us_)/1000;
            uint32_t bucket=0;while(bucket<7 && ms>=(1ull<<bucket))++bucket;
            native_adreno_fence_pending[bucket]=native_adreno_fence_pending[bucket]+1;
        }
        stall_began_us_=now;stall_hard_began_us_=now;stall_snapshots_=0;
        /* The CP moved on: what the stall that just ended took to clear. [9] first-stage recoveries, [10] second, [11] third, [12] timeouts of the longest. */
        if(stall_stage_ && stall_timeouts_) {
            /* Stages 1..3 have their own [9..11] counters; stage 4 is the restart and must not alias [12]. */
            if(stall_stage_<4)native_adreno_unstick[8+stall_stage_]=native_adreno_unstick[8+stall_stage_]+1;
            if(stall_timeouts_>native_adreno_unstick[12])native_adreno_unstick[12]=stall_timeouts_;
        }
        stall_fence_=next;stall_timeouts_=0;stall_stage_=0;
        uint32_t cp[NativeAdrenoRingStallWords]={};
        if(!ring_->stallState(cp)) {
            stall_last_rptr_=cp[8];stall_last_ib1_=cp[10];stall_last_rem_=cp[12];stall_cp_valid_=true;
        } else {
            stall_cp_valid_=false;
        }
    }
    stall_last_us_=now;
    uint64_t pending=now-stall_began_us_;
    /* Pattern A guard: before issuing a disruptive TLB invalidation + kick at 50 ms, check whether the CP is still
     * making forward progress (RPTR, IB1 base, or IB1 remaining size changed). Defer up to a 250 ms hard cap so
     * heavy-but-live frames finish cleanly without stalling, while real livelocks still escalate to stage 1 -> 3 -> 4. */
    if(now && stage_due(stall_stage_,0,pending,50000)) {
        uint32_t cp[NativeAdrenoRingStallWords]={};
        const bool cp_ok=stall_cp_valid_ && !ring_->stallState(cp);
        const bool cp_moving=cp_ok && (cp[8]!=stall_last_rptr_ || cp[10]!=stall_last_ib1_ || cp[12]!=stall_last_rem_);
        if(cp_moving && (now-stall_hard_began_us_)<250000ull) {
            stall_last_rptr_=cp[8];stall_last_ib1_=cp[10];stall_last_rem_=cp[12];
            stall_began_us_=now;
            pending=0;
        } else {
            native_adreno_unstick[0]=native_adreno_unstick[0]+1;native_adreno_unstick[1]=stall_fence_;stall_stage_=1;
            dby39_recovery(16,vm_->invalidateTlb());dby39_recovery(17,ring_->kick());
        }
    }
    // Before disruptive stages, require both CP and timestamp to stay put.
    // A large IB that is still advancing gets another full observation window.
    if(now && (stage_due(stall_stage_,1,pending,750000) || stage_due(stall_stage_,3,pending,StallRestartUs))) {
        uint32_t cp[NativeAdrenoRingStallWords]={};
        const IOReturn snapshot=ring_->stallState(cp);
        uint32_t actual=0;
        const IOReturn sense=ring_->fenceValue(&actual);
        if(snapshot || sense || int32_t(actual-last)>0) {
            dby39_recovery(22,snapshot?snapshot:sense?sense:kIOReturnIOError);
            return;
        }
        if(actual!=observed)return; // progressed while sampling
        if(!stall_cp_valid_ || cp[8]!=stall_last_rptr_ || cp[10]!=stall_last_ib1_ || cp[12]!=stall_last_rem_) {
            stall_last_rptr_=cp[8];stall_last_ib1_=cp[10];stall_last_rem_=cp[12];stall_cp_valid_=true;
            stall_began_us_=now;
            __atomic_fetch_add(dby39_watch_stats+23,1ULL,__ATOMIC_RELAXED);
            return;
        }
    }
    /* Still stopped well after that: the way a6xx drains the bus before a reset, which lets a write that was never acknowledged end. */
    if(now && stage_due(stall_stage_,1,pending,750000)) {
        uint32_t ack[2]={};
        native_adreno_unstick[4]=native_adreno_unstick[4]+1;native_adreno_unstick[7]=stall_fence_;stall_stage_=3;
        dby39_recovery(18,ring_->drainBus(ack));
        native_adreno_unstick[5]=ack[0];native_adreno_unstick[6]=ack[1];
    }
    /* The bus is drained and the CP still has not moved: invoke the board's GPU restart, which resets the GPU and
     * brings the CP up on the same ring. Without a hook the hang is only recorded. */
    if(now && stage_due(stall_stage_,3,pending,StallRestartUs)) {
        stall_stage_=4;
        if(restart_) {
            NativeAdrenoRecovery result{};
            dby39_recovery(19,recover(restart_,restart_cookie_,clock,&result,0));
            return;
        }
    }
    ++stall_timeouts_;
    if(!now || !snapshot_due(&stall_snapshots_,pending))return;
    uint32_t words[NativeAdrenoRingStallWords]={},fault[4]={};
    if(ring_->stallState(words))return;
    (void)vm_->faultState(fault);
    for(uint32_t i=0;i<4;++i)native_adreno_stall_mem[i]=fault[i];
    uint64_t ib=0;uint32_t size=0;
    if(!ring_->ibBefore(words[8],&ib,&size))peekIb(vm_,ib,size,words[12],&native_adreno_stall_mem[4]);
    else peekFetch(vm_,(uint64_t)words[11]<<32|words[10],&native_adreno_stall_mem[4]);
    const bool has_bv=ring_->generation()!=6;
    if(has_bv) {
        if(!ring_->ibBefore(words[16],&ib,&size))peekIb(vm_,ib,size,words[18],&native_adreno_stall_mem[4+17]);
        else peekFetch(vm_,(uint64_t)words[11]<<32|words[17],&native_adreno_stall_mem[4+17]);   /* BV IB1 base: the low word only */
        peekFetch(vm_,(uint64_t)words[21]<<32|words[20],&native_adreno_stall_mem[4+34]);
    } else {
        for(uint32_t i=0;i<34;++i)native_adreno_stall_mem[4+17+i]=0;
    }
    {
        const Job *job=find(next);
        uint64_t brIb=(uint64_t)words[11]<<32|words[10];
        if(!ring_->ibBefore(words[8],&ib,&size))brIb=ib;
        native_adreno_stall_mem[55]=job?(uint32_t)job->vm_next:0;
        native_adreno_stall_mem[56]=(uint32_t)vm_->handleAt(brIb);
        if(has_bv) {
            uint64_t bvIb=(uint64_t)words[11]<<32|words[17];
            if(!ring_->ibBefore(words[16],&ib,&size))bvIb=ib;
            native_adreno_stall_mem[57]=(uint32_t)vm_->handleAt(bvIb);
            native_adreno_stall_mem[58]=(uint32_t)vm_->handleAt((uint64_t)words[21]<<32|words[20]);
        } else {
            native_adreno_stall_mem[57]=0;
            native_adreno_stall_mem[58]=0;
        }
    }
    for(uint32_t i=0;i<NativeAdrenoRingStallWords;++i)native_adreno_stall[2+i]=words[i];
    native_adreno_stall[1]=stall_timeouts_;
    native_adreno_stall[0]=next;
}
