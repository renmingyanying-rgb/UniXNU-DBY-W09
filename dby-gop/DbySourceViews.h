// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Display work loop only. Keep a bounded reference so IOMemoryDescriptor::makeMapping
// can call copyCompatible on a later frame. The caller owns an independent map()
// reference through the whole transfer, including flush_dcache64 and the pixel copy.
template<class View> class DbySourceViews {
    View *recent[4]={};
public:
    __attribute__((noinline)) void observe(View *view,uint64_t *stats){
        if(view->getLength()>(16ull<<20)){
            __atomic_fetch_add(stats+3,1ull,__ATOMIC_RELAXED);
            uint64_t zero=0;
            __atomic_compare_exchange_n(stats+4,&zero,1ull,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
            return;
        }
        unsigned pos=0;
        while(pos<4 && recent[pos]!=view)++pos;
        if(pos==4){
            view->retain();
            pos=3;
            View *victim=recent[pos];
            if(victim){
                victim->release();
                __atomic_fetch_add(stats+2,1ull,__ATOMIC_RELAXED);
            }
            __atomic_fetch_add(stats+1,1ull,__ATOMIC_RELAXED);
        }else{
            __atomic_fetch_add(stats,1ull,__ATOMIC_RELAXED);
        }
        for(;pos;--pos)recent[pos]=recent[pos-1];
        recent[0]=view;
        __atomic_fetch_add(stats+5,view->getLength(),__ATOMIC_RELAXED);
    }
    void clear(){
        for(auto &v:recent){
            if(v){v->release();v=nullptr;}
        }
    }
};
