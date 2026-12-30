/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoSubmit.h"
#include "AdrenoPM4.h"
#include <IOKit/IOLib.h>
extern "C" {
int pipa_gpu_spare_acquire(void) __attribute__((weak_import));
void pipa_gpu_spare_release(int slot) __attribute__((weak_import));
}

/* CP_INDIRECT_BUFFER is opcode 0x3f with a 3-word payload: 64-bit GPU address
 * and IB_SIZE in dwords (bits 0..19), exactly as the pinned adreno_pm4.xml
 * domain states and Linux msm_gem_submit.c converts the userspace byte size. */
enum : uint32_t {SubmitIndirectBuffer=0x3f,SubmitIbWords=3,SubmitMaxJobs=8,
    SubmitMaxBuffers=(uint32_t)NativeAdrenoSubmitMaxBuffers,SubmitMaxIbBytes=0xfffffu*4u,
    SubmitAuditBytes=256u*1024u};   /* IB bytes the write-combine audit compares per submission */
extern "C" {volatile uint32_t native_adreno_coherence[8];}
/* IBs per submission: [0] submissions, [1] IBs, [2] the most in one, [3] submissions with more than 16 (one frame was several before). */
extern "C" {volatile uint32_t native_adreno_submit_ibs[4];}
/* The submission (1-based count) at which the write-combine audit found a dirty IB line or failed; 0 = never. */
extern "C" {volatile uint32_t native_adreno_wc_distrusted;}
/* The write-combine audit before each submission while trusted: [0] submissions audited, [1] IB lines compared, [2] dirty lines,
 * [3] stale clean lines, [4] the last audit failure (any failure also ends the trust), [5] pages found back at the default attribute
 * and write-combined again. */
extern "C" {volatile uint32_t native_adreno_wc_audit[6];}
/* Fence waits: [0] calls, [1] timeouts, [2] the fence of the last timed-out wait, [3] the fence value the GPU had written then, [4] the newest fence handed out,
 * [5] the newest completed, [6] waits for a fence no job holds (observeFence path), [7] the last fence refused as never submitted. */
extern "C" {volatile uint32_t native_adreno_fence_wait[8];}
/* The CP's state once a fence stopped advancing (NativeAdrenoRing::stallState): [0] the fence, [1] the timed-out waits of it so far, then
 * the ring's words. Taken at the 10th and again at the 1000th timed-out wait of the fence that is the next to complete. native_adreno_stall_mem
 * holds, from the same moment, the SMMU context's FSR, FAR (lo, hi) and FSYNR0, then for the BR IB1, the BV IB1 and the BV IB2 17 words: the
 * dword index in the IB where the 16 words that follow start (the IB1s are found from the ring packet before each read pointer, so the index
 * counts from the IB's start; for the BV IB2 only the fetch address is known and the index is 0xffff0000 + words before it), then the words.
 * The last 4: the map handle that was next when the stalled job was submitted, then the handles of the mappings under the BR IB1, the BV IB1
 * and the BV IB2 (0: unmapped). A handle at or above the first was mapped after the submission: its memory was freed and reused under the GPU. */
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
/* The IBs of the last submissions: [slot] fence, iova low/high, bytes, then the first 28 dwords of the first IB (read as the kernel maps it). */
extern "C" {volatile uint32_t native_adreno_ib_log[4][4+28];volatile uint32_t native_adreno_ib_log_count;}
/* Where a submission's time goes, in mach_absolute_time ticks summed over the successful ones (pipa 2026-10-25: Turnip's Submit call took
 * about 1 to 1.4 ms on the render thread): [0] the buffers' validation, [1] the sweep of completed jobs and the job references, [2] the
 * write-combine re-assertion and audit, [3] the BO publication (cache maintenance), [4] the coherence sample after it (the TLB
 * invalidation until upstream dropped it), [5] the IB record and the ring write; [6] the count. */
extern "C" {volatile uint64_t native_adreno_submit_phase[7];}
extern "C" uint64_t mach_absolute_time(void);
IOReturn NativeAdrenoSubmit::poison()
{
    poisoned_=true;return kIOReturnIOError;
}
NativeAdrenoSubmit::Job *NativeAdrenoSubmit::find(uint32_t fence)
{
    if(fence)for(auto &job:jobs_)if(job.active && job.fence==fence)return &job;
    return nullptr;
}
NativeAdrenoSubmit::Job *NativeAdrenoSubmit::free()
{
    for(auto &job:jobs_)if(!job.active)return &job;
    return nullptr;
}
IOReturn NativeAdrenoSubmit::attach(NativeAdrenoVm *vm,NativeAdrenoRing *ring)
{
    if(attached_ || poisoned_ || vm_ || ring_)return kIOReturnBusy;
    if(!vm || !ring || vm->poisoned() || ring->poisoned())return kIOReturnBadArgument;
    vm_=vm;ring_=ring;attached_=true;stats_={};
    stall_fence_=0;stall_timeouts_=0;stall_stage_=0;stall_snapshots_=0;
    stall_began_us_=0;stall_last_us_=0;stall_hard_began_us_=0;
    stall_last_rptr_=0;stall_last_ib1_=0;stall_last_rem_=0;stall_cp_valid_=false;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSubmit::release(Job &job)
{
    IOReturn status=kIOReturnSuccess;
    for(size_t i=0;i<job.count;++i) {
        IOReturn retired=vm_->retireJobAfterCompletion(job.handles[i]);
        if(retired)status=retired;else ++stats_.references_retired;
    }
    if(status)return poison();
    if(vm_->acquireImported())return poison();
    job={};return kIOReturnSuccess;
}
IOReturn NativeAdrenoSubmit::detach()
{
    if(poisoned_ || outstanding())return kIOReturnBusy;
    if(!attached_)return kIOReturnNotReady;
    attached_=false;vm_=nullptr;ring_=nullptr;
    stall_fence_=0;stall_timeouts_=0;stall_stage_=0;stall_snapshots_=0;
    stall_began_us_=0;stall_last_us_=0;stall_hard_began_us_=0;
    stall_last_rptr_=0;stall_last_ib1_=0;stall_last_rem_=0;stall_cp_valid_=false;
    return kIOReturnSuccess;
}
bool NativeAdrenoSubmit::queueOutstanding(uint32_t queue) const
{
    return rangeOutstanding(queue,1);
}
bool NativeAdrenoSubmit::rangeOutstanding(uint32_t first,uint32_t count) const
{
    for(const auto &job:jobs_)if(job.active && job.queue-first<count)return true;
    return false;
}
size_t NativeAdrenoSubmit::outstanding() const
{
    size_t count=0;for(const auto &job:jobs_)if(job.active)++count;return count;
}
IOReturn NativeAdrenoSubmit::submit(const NativeAdrenoSubmitBuffer *buffers,size_t count,
    uint32_t queue,uint32_t *fence)
{
    if(!fence)return kIOReturnBadArgument;*fence=0;
    if(!attached_ || poisoned_)return kIOReturnNotReady;
    if(!buffers || !count || count>SubmitMaxBuffers)return kIOReturnBadArgument;
    const bool sample_phase=!(phase_turn_++&63);
    uint64_t phase[7]={};if(sample_phase)phase[0]=mach_absolute_time();
    native_adreno_submit_ibs[0]=native_adreno_submit_ibs[0]+1;native_adreno_submit_ibs[1]=native_adreno_submit_ibs[1]+(uint32_t)count;
    if(count>native_adreno_submit_ibs[2])native_adreno_submit_ibs[2]=(uint32_t)count;
    if(count>16)native_adreno_submit_ibs[3]=native_adreno_submit_ibs[3]+1;
    /* Every buffer is validated against the live VM before any reference. */
    uint64_t *handles=scratch_handles_;size_t handle_count=0;
    uint32_t *words=scratch_words_;size_t word_count=0;
    static_assert(sizeof(scratch_words_)/sizeof(scratch_words_[0])>=SubmitMaxBuffers*(1+SubmitIbWords),"ring words");
    for(size_t i=0;i<count;++i) {
        const NativeAdrenoSubmitBuffer &buffer=buffers[i];
        if(!buffer.handle || !buffer.bytes || (buffer.bytes&3) || buffer.bytes>SubmitMaxIbBytes)
            return kIOReturnBadArgument;
        uint64_t iova=0;size_t bytes=0;unsigned permissions=0;
        IOReturn status=vm_->describe(buffer.handle,&iova,&bytes,&permissions);
        if(status)return status;
        if(!(permissions&ArmSmmu4KRead) || buffer.iova<iova ||
            buffer.iova-iova>bytes || buffer.bytes>bytes-(buffer.iova-iova))return kIOReturnBadArgument;
        uint32_t header=0;
        if(AdrenoPM4Type7(SubmitIndirectBuffer,SubmitIbWords,&header)!=AdrenoPM4Success)
            return poison();
        words[word_count++]=header;
        words[word_count++]=(uint32_t)buffer.iova;
        words[word_count++]=(uint32_t)(buffer.iova>>32);
        words[word_count++]=(uint32_t)(buffer.bytes/4);
        bool known=false;
        for(size_t j=0;j<handle_count;++j)if(handles[j]==buffer.handle) {known=true;break;}
        if(!known)handles[handle_count++]=buffer.handle;
    }
    if(sample_phase)phase[1]=mach_absolute_time();
    IOReturn swept=retireCompleted();
    if(swept)return swept;
    Job *job=free();
    if(!job) {
        int spare=(&pipa_gpu_spare_acquire!=nullptr)?pipa_gpu_spare_acquire():-1;
        if(spare>=0 && &pipa_gpu_spare_release!=nullptr)pipa_gpu_spare_release(spare);
        return kIOReturnBusy;
    }
    for(size_t i=0;i<handle_count;++i) {
        IOReturn status=vm_->holdJob(handles[i]);
        if(status) {
            while(i) {vm_->retireJobAfterCompletion(handles[--i]);++stats_.references_retired;}
            return status;
        }
        ++stats_.references_held;
    }
    if(sample_phase)phase[2]=mach_absolute_time();
    uint32_t value=0;
    /* int-070: the first IB word as the kernel's cacheable alias and DRAM see it before any maintenance, then DRAM after the CPU
     * caches over every mapped BO are cleaned and invalidated. The board shows the last submission's record on a stall. */
    uint32_t cached=~0u,before=~0u,ignored=0,after=~0u;
    /* Write-combined stores this CPU made before the call (the client's command words) complete before anything below. */
    __asm__ volatile("dsb sy":::"memory");
    /* int-098/099: with write-combined user BOs and no maintenance the CP stopped at the end of the first IB, as in int-065..069 when an
     * IB sat in a CPU cache. While write-combined BOs are trusted, every line of this submission's IBs is compared as a CPU cache and
     * DRAM hold it (bounded). A dirty line means a client view still caches its BOs: maintain every BO from now on, this submission
     * included (the audit already wrote the IB lines back; the rest of the BOs may hold more). */
    if(vm_->writeCombinedTrusted()) {
        /* int-100: the dirty IB page was back at XNU's default (cacheable) attribute. Write-combine every such page again first; the
         * pmap writes its lines back on the way, so the audit below should then find none. */
        uint32_t reset=0;
        IOReturn audited=vm_->reassertWriteCombined(&reset);
        native_adreno_wc_audit[5]=native_adreno_wc_audit[5]+reset;
        uint32_t lines=0,dirty=0,stale=0;size_t budget=SubmitAuditBytes;
        /* The re-assertion above is the correction and runs every time; the audit only detects. It found no dirty line in int-141's
         * 133798 nor in i566's 2765132 (1358 audits of every eighth submission, about 2 ms each under the publish lock, so every eighth
         * frame of every client waited), so only the first 16 submissions are compared now. */
        ++audit_tick_;
        const bool audit_now=audit_tick_<=16;
        if(!audit_now)budget=0;
        for(size_t i=0;i<count && budget && !audited;++i) {   /* a failed re-assertion skips the audit and ends the trust */
            const size_t bytes=buffers[i].bytes<budget?(size_t)buffers[i].bytes:budget;
            audited=vm_->auditRange(buffers[i].iova,bytes,&lines,&dirty,&stale);budget-=bytes;
        }
        if(audit_now && audited!=kIOReturnUnsupported) {   /* no board hook (host): nothing to compare */
            native_adreno_wc_audit[0]=native_adreno_wc_audit[0]+1;
            native_adreno_wc_audit[1]=native_adreno_wc_audit[1]+lines;
            native_adreno_wc_audit[2]=native_adreno_wc_audit[2]+dirty;
            native_adreno_wc_audit[3]=native_adreno_wc_audit[3]+stale;
            if(audited)native_adreno_wc_audit[4]=audited;
        }
        if(dirty || (audited && audited!=kIOReturnUnsupported)) {
            vm_->distrustWriteCombined();
            native_adreno_wc_distrusted=native_adreno_coherence[0]+1;
        }
    }
    if(sample_phase)phase[3]=mach_absolute_time();
    /* The coherence sample reads the first IB's word through a fresh uncached mapping before and after the publication: every 64th
     * submission only (two such mappings per submission were CPU time on every frame). */
    static uint32_t coherence_turn;
    /* Cap routine coherence sampling to the first 16 sampled submits (unless WC was distrusted)
     * to avoid ~180 us of uncached IODeviceMemory map/unmap spikes on every 64th frame. */
    const uint32_t turn=coherence_turn++;
    const bool sample=!(turn&63) && (turn<1024u || native_adreno_wc_distrusted!=0);
    if(sample)(void)vm_->sampleWord(buffers[0].iova,&cached,&before);
    IOReturn status=vm_->publishMapped();
    if(sample_phase)phase[4]=mach_absolute_time();
    if(!status && sample) {
        (void)vm_->sampleWord(buffers[0].iova,&ignored,&after);
        native_adreno_coherence[0]=native_adreno_coherence[0]+1;
        native_adreno_coherence[1]=cached;native_adreno_coherence[2]=before;native_adreno_coherence[3]=after;
        if(cached!=before || before!=after) {
            if(!native_adreno_coherence[4]) {
                native_adreno_coherence[5]=cached;native_adreno_coherence[6]=before;native_adreno_coherence[7]=after;
            }
            native_adreno_coherence[4]=native_adreno_coherence[4]+1;
        }
    }
    /* No TLB invalidation before a submission: a map fills only invalid leaves (no TLB holds an invalid descriptor), an unmap drops
     * its own pages before it returns, and the tables above the leaves never change. The TLBIALL here emptied the GPU's TLB on every
     * submission (10944 in i568), so each frame began with page walks. A stalled fence still invalidates (below). */
    if(sample_phase)phase[5]=mach_absolute_time();
    if(status) {
        for(size_t i=0;i<handle_count;++i) {vm_->retireJobAfterCompletion(handles[i]);++stats_.references_retired;}
        return status;
    }
    {
        const uint32_t slot=native_adreno_ib_log_count&3;uint32_t head[28];
        (void)vm_->peekWordsByHandle(buffers[0].handle,buffers[0].iova,head,28);
        native_adreno_ib_log[slot][0]=ring_->lastSubmitted()+1;native_adreno_ib_log[slot][1]=(uint32_t)buffers[0].iova;
        native_adreno_ib_log[slot][2]=(uint32_t)(buffers[0].iova>>32);native_adreno_ib_log[slot][3]=(uint32_t)buffers[0].bytes;
        for(unsigned i=0;i<28;++i)native_adreno_ib_log[slot][4+i]=head[i];
        native_adreno_ib_log_count=native_adreno_ib_log_count+1;
    }
    status=ring_->submitFramed(words,word_count,&value);
    if(status) {
        /* A poisoned ring may already have consumed the WPTR write, so the
         * referenced buffers cannot be retired here. */
        if(ring_->poisoned()) {
            *job=Job{};++stats_.poisoned_jobs;
            for(size_t i=0;i<handle_count;++i)job->handles[i]=handles[i];
            job->count=handle_count;job->queue=queue;job->active=true;job->vm_next=vm_->nextHandle();
            return poison();
        }
        while(handle_count) {vm_->retireJobAfterCompletion(handles[--handle_count]);++stats_.references_retired;}
        return status;
    }
    for(size_t i=0;i<handle_count;++i)job->handles[i]=handles[i];
    job->count=handle_count;job->fence=value;job->queue=queue;job->active=true;job->vm_next=vm_->nextHandle();
    ++stats_.submissions;
    if(sample_phase) {
        phase[6]=mach_absolute_time();
        for(unsigned i=0;i<6;++i)native_adreno_submit_phase[i]=native_adreno_submit_phase[i]+(phase[i+1]-phase[i]);
        native_adreno_submit_phase[6]=native_adreno_submit_phase[6]+1;
    }
    if(outstanding()>stats_.peak_jobs)stats_.peak_jobs=outstanding();
    *fence=value;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSubmit::observeFence(uint32_t fence,const NativeAdrenoRingClock *clock,
    uint32_t timeout_us)
{
    if(!attached_ || poisoned_)return kIOReturnNotReady;
    if(!fence)return kIOReturnBadArgument;
    const NativeAdrenoRingFence result=ring_->observeFence(fence,clock,timeout_us,nullptr);
    if(result==NativeAdrenoRingFencePoisoned)return poison();
    if(result==NativeAdrenoRingFenceArgument)return kIOReturnBadArgument;
    if(result==NativeAdrenoRingFenceTimeout)return kIOReturnTimeout;
    return kIOReturnSuccess;
}
/* A stage runs once per stalled fence: when the stage before it has run and the fence has been pending long enough. */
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
IOReturn NativeAdrenoSubmit::recover(NativeAdrenoRestart restart,void *cookie,const NativeAdrenoRingClock *,
    NativeAdrenoRecovery *out,uint32_t fault_status)
{
    if(!out)return kIOReturnBadArgument;
    *out={};
    if(!attached_)return kIOReturnNotReady;
    if(!restart)return kIOReturnUnsupported;
    const uint32_t last=ring_->lastSubmitted();
    if(!last) {out->status=kIOReturnSuccess;return kIOReturnSuccess;}
    uint32_t fence=0;
    const IOReturn fr=ring_->fenceValue(&fence);
    if(fr || static_cast<int32_t>(fence-last)>0) {out->status=uint32_t(fr?fr:kIOReturnIOError);return poison();}
    out->fence=static_cast<int32_t>(fence-last)<0?fence+1:fence;
    out->completed=last;
    if(static_cast<int32_t>(fence-last)>=0) {   /* the CP already passed every submission: retire what it finished, no reset needed */
        for(auto &job:jobs_)if(job.active) {
            const IOReturn status=release(job);
            if(status) {out->status=uint32_t(status);return status;}
            ++stats_.completed;
        }
        out->status=kIOReturnSuccess;
        return kIOReturnSuccess;
    }
    Job *guilty=find(fence+1);
    out->guilty=guilty?vm_:nullptr;
    /* Retire what the CP already finished before the reset clears its state. */
    for(auto &job:jobs_)if(job.active && static_cast<int32_t>(fence-job.fence)>=0) {
        const IOReturn status=release(job);
        if(status) {out->status=uint32_t(status);return status;}
        ++stats_.completed;
    }
    /* Capture the SMMU fault record before the reset clears it, and end the fault as a6xx_recover does. */
    uint32_t fault[4]={};
    if(vm_)(void)vm_->faultState(fault);
    if(!fault_status)fault_status=fault[0];
    out->fault_status=fault_status;
    if(native_adreno_bank_fault_end)(void)native_adreno_bank_fault_end(0);
    // A restart releases job references, but cancelled timestamps are not
    // evidence of an executed IB and must never be counted as real GPU work.
    dby39_cancel(fence,last);
    const IOReturn status=restart(cookie,ring_,last);
    out->status=status;
    if(status)return poison();
    poisoned_=false;
    stall_stage_=0;stall_fence_=0;stall_timeouts_=0;stall_snapshots_=0;
    /* No replay on the single-ring A650 path: the ring's newest number is `last`, so retire every remaining job now that
     * the GPU is idle again. Its buffers can be quiesced and returned safely. */
    for(auto &job:jobs_)if(job.active) {
        const IOReturn released=release(job);
        if(released) {out->status=uint32_t(released);return released;}
        ++stats_.completed;
    }
    if(post_reset_)post_reset_(post_reset_cookie_);
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSubmit::wait(uint32_t fence,const NativeAdrenoRingClock *clock,
    uint32_t timeout_us)
{
    if(!attached_ || poisoned_)return kIOReturnNotReady;
    Job *job=find(fence);
    uint32_t observed=0;
    native_adreno_fence_wait[0]=native_adreno_fence_wait[0]+1;native_adreno_unstick[13]=timeout_us;
    if(!job) {
        /* Fast path: a fence whose job was already retired by another waiter or submit()'s retireCompleted() sweep
         * is already past the CP timestamp. Return immediately without counting a spurious no-job wait. */
        const uint32_t last=ring_->lastSubmitted();
        if(fence && static_cast<int32_t>(fence-last)<=0 && ring_->fenceValue(&observed)==kIOReturnSuccess &&
            static_cast<int32_t>(observed-fence)>=0 && static_cast<int32_t>(observed-last)<=0)return kIOReturnSuccess;
        native_adreno_fence_wait[6]=native_adreno_fence_wait[6]+1;
        const NativeAdrenoRingFence passed=ring_->observeFence(fence,clock,timeout_us,&observed);
        if(passed==NativeAdrenoRingFencePoisoned)return poison();
        if(passed==NativeAdrenoRingFenceArgument) {native_adreno_fence_wait[7]=fence;return kIOReturnBadArgument;}
        if(passed==NativeAdrenoRingFenceTimeout) {
            if(timeout_us) {
                ++stats_.timeouts;
                native_adreno_fence_wait[1]=native_adreno_fence_wait[1]+1;native_adreno_fence_wait[2]=fence;native_adreno_fence_wait[3]=observed;
                native_adreno_fence_wait[4]=ring_->lastSubmitted();native_adreno_fence_wait[5]=ring_->completedFence();
                noteStall(observed,clock);
            }
            return kIOReturnTimeout;
        }
        return kIOReturnSuccess;
    }
    const NativeAdrenoRingFence result=ring_->wait(fence,clock,timeout_us,&observed);
    if(result==NativeAdrenoRingFencePoisoned)return poison();
    if(result==NativeAdrenoRingFenceArgument) {native_adreno_fence_wait[7]=fence;return kIOReturnBadArgument;}
    if(result==NativeAdrenoRingFenceTimeout) {
        if(timeout_us) {
            ++stats_.timeouts;
            native_adreno_fence_wait[1]=native_adreno_fence_wait[1]+1;native_adreno_fence_wait[2]=fence;native_adreno_fence_wait[3]=observed;
            native_adreno_fence_wait[4]=ring_->lastSubmitted();native_adreno_fence_wait[5]=ring_->completedFence();
            noteStall(observed,clock);
        }
        return kIOReturnTimeout;
    }
    IOReturn status=release(*job);
    if(status)return status;
    ++stats_.completed;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSubmit::waitAll(const NativeAdrenoRingClock *clock,uint32_t timeout_us)
{
    if(!attached_ || poisoned_)return kIOReturnNotReady;
    while(outstanding()) {
        Job *oldest=nullptr;
        for(auto &job:jobs_)if(job.active && (!oldest || job.fence-oldest->fence>0x80000000u))oldest=&job;
        const IOReturn status=wait(oldest->fence,clock,timeout_us);
        if(status)return status;
    }
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSubmit::waitRange(uint32_t first,uint32_t count,const NativeAdrenoRingClock *clock,uint32_t timeout_us)
{
    if(!attached_ || poisoned_)return kIOReturnNotReady;
    while(rangeOutstanding(first,count)) {
        Job *oldest=nullptr;
        for(auto &job:jobs_)if(job.active && job.queue-first<count && (!oldest || job.fence-oldest->fence>0x80000000u))oldest=&job;
        const IOReturn status=wait(oldest->fence,clock,timeout_us);
        if(status)return status;
    }
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSubmit::retireCompleted()
{
    if(!attached_ || poisoned_)return kIOReturnNotReady;
    for(auto &job:jobs_) {
        if(!job.active)continue;
        const NativeAdrenoRingFence state=ring_->observeFence(job.fence,nullptr,0,nullptr);
        if(state==NativeAdrenoRingFencePoisoned)return poison();
        if(state!=NativeAdrenoRingFenceComplete)continue;
        const IOReturn status=release(job);
        if(status)return status;
        ++stats_.completed;
    }
    return kIOReturnSuccess;
}
