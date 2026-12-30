#pragma once
#include <stdint.h>
// Input is panel-relative x in [0,30479], y in [0,20319], as published by DbyTouch.
static inline void dbyLogicalTouch(unsigned rot,int &x,int &y){
 if(rot!=1 && rot!=2)return;
 int sx=x<0?0:(x>30479?30479:x),sy=y<0?0:(y>20319?20319:y);
 int xx=(sy*30479+10159)/20319,yy=(sx*20319+15239)/30479;
 x=rot==1?xx:30479-xx;
 y=rot==1?20319-yy:yy;
}
// Transpose small strips to keep consecutive stores to the uncached GOP.
static inline void dbyPresentRotated(volatile uint32_t *dst,const uint32_t *src,
 unsigned w,unsigned h,unsigned stride,unsigned rot){
 for(unsigned row=0;row<w;row+=16){
  unsigned end=row+16<w?row+16:w;
  for(unsigned x=0;x<h;x+=32){
   unsigned last=x+32<h?x+32:h;
   for(unsigned y=row;y<end;y++){
    volatile uint32_t *out=dst+y*stride;
    unsigned col=rot==1?y:w-1-y;
    for(unsigned i=x;i<last;i++)out[i]=src[(rot==1?h-1-i:i)*w+col];
   }
  }
 }
}
// Exact integer comparison in cached RAM only. Constant-size memcpy avoids
// type-punning and handles an odd source pitch. The compiler may vectorize these comparisons.
static inline bool dbyRowChanged(const uint32_t *a,const uint32_t *b,unsigned n){
 unsigned j=0;
 for(;j+8<=n;j+=8){
  uint64_t delta=0;
  for(unsigned k=0;k<8;k+=2){
   uint64_t x,y;
   __builtin_memcpy(&x,a+j+k,8);
   __builtin_memcpy(&y,b+j+k,8);
   delta|=x^y;
  }
  if(delta)return true;
 }
 for(;j<n;++j)if(a[j]!=b[j])return true;
 return false;
}
// Compare the composited logical frame, including the keyboard. Never read GOP
// memory. The display work loop owns src, previous and the scanout mapping.
static inline unsigned dbyPresentChanges(volatile uint32_t *dst,const uint32_t *src,
 uint32_t *previous,unsigned w,unsigned h,unsigned stride,unsigned rot,bool valid){
 unsigned written=0;
 for(unsigned y=0;y<h;y+=32){
  unsigned rows=h-y<32?h-y:32;
  // Walk the two cached rows linearly. Mark 32x32 tiles before touching
  // the shadow. Bound each group independently of the surface width.
  for(unsigned group=0;group<w;group+=4096){
   unsigned end=w-group<4096?w:group+4096;
   uint8_t dirty[128]={};
   if(valid){
    for(unsigned j=0;j<rows;j++){
     unsigned line=(y+j)*w;
     for(unsigned x=group;x<end;x+=32){
      auto &mark=dirty[(x-group)/32];
      if(mark)continue;
      unsigned off=line+x;
      mark=end-x>=32 ? dbyRowChanged(src+off,previous+off,32)
                     : dbyRowChanged(src+off,previous+off,end-x);
     }
    }
   }
   for(unsigned x=group;x<end;x+=32){
   unsigned cols=end-x<32?end-x:32;
   if(valid && !dirty[(x-group)/32])continue;
   for(unsigned j=0;j<rows;j++){
    unsigned off=(y+j)*w+x;
    __builtin_memcpy(previous+off,src+off,cols*sizeof(uint32_t));
   }
   for(unsigned i=0;i<cols;i++){
    unsigned row=rot==1?x+i:w-1-x-i;
    volatile uint32_t *out=dst+row*stride+(rot==1?h-y-rows:y);
    for(unsigned j=0;j<rows;j++){
     unsigned line=rot==1?y+rows-1-j:y+j;
     out[j]=previous[line*w+x+i];
    }
   }
   written+=rows*cols;
   }
  }
 }
 return written;
}
