// DBY-W09 4x4 landscape pass. Original width and height are unchanged.
// High 16 bits of the two strides are tile visibility bounds, zero pair = legacy full overlay.
#pragma once
#include <stdint.h>
static inline void dby38KeysBounds(uint32_t p[4],unsigned mode){
    const uint32_t w=p[0], h=p[1];
    const bool closed=mode==1 || mode==4;
    const uint32_t right=closed?w/6:w;
    const uint32_t top=mode==0?h:(h*(closed?19020u:12518u)/20320u);
    p[2]|=right<<16;
    p[3]|=(top & ~3u)<<16;
}
