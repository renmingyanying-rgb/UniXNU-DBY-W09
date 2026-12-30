#pragma once
#include <stdint.h>
// Shared Metal buffer after command completion, before COMPLETE_SWAP.
// Never touch the other page. CPU observation only, not proof of GPU cache coherency.
static inline unsigned dbyCheck37(const NGPRotate &job,const void *base,uint64_t bytes,NGPCheck37 &out){
    out={};
    auto check=job;
    check.version=2;
    if((job.version!=34 && job.version!=35) || !ngpValidRotate(check,1600,2560,6400))return 1;
    if(!base || (uintptr_t(base)&3) || bytes!=32768000)return 2;
    if(job.swap.address>UINTPTR_MAX-job.swap.bytes || uintptr_t(base)>UINTPTR_MAX-bytes)return 3;
    const auto *src=reinterpret_cast<const volatile uint32_t *>(job.swap.address);
    const auto *dst=static_cast<const volatile uint32_t *>(base)+(job.version-34)*4096000u;
    // Stratify across the upper 960 rows. Keyboard starts at row 985.
    const unsigned phase=unsigned(job.swap.sequence/31);
    for(unsigned i=0;i<96;++i){
        const unsigned x=(i%12)*213+(phase*37+i*53)%213;
        const unsigned y=(i/12)*120+(phase*29+i*17)%120;
        const unsigned row=job.rot==1?x:2559-x;
        const unsigned col=job.rot==1?1599-y:y;
        const uint32_t before=src[y*(job.swap.stride/4)+x];
        const uint32_t actual=dst[row*1600+col];
        const uint32_t after=src[y*(job.swap.stride/4)+x];
        if(before!=after)++out.unstable;
        else if((before^actual)&0xffffffu)++out.bad;
        else ++out.same;
    }
    return 0;
}
