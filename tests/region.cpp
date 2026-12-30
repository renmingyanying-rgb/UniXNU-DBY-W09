#include <cassert>
#include <cstdint>
#include <random>
#include <vector>
#include <cstdio>
#include "NativeAdrenoClientAllocator.h"
using Pool=NativeAdrenoClientAllocator;
constexpr uint64_t MiB=1ull<<20,lo=0x4000000,end=0x78000000,hi=0x80000000,top=0xf0000000;
struct Win{uint32_t slot;uint64_t a,len;};
int main(){
 Pool x; x.init(lo,end-lo);
 for(unsigned bits=1;bits<32;bits++)assert(!x.extendDby(bits));
 assert(!x.extendDby(33));x.init(lo+4096,end-lo-4096);assert(!x.extendDby(32));
 x.init(lo,end-lo);assert(x.extendDby(32) && !x.extendDby(32));
 assert(x.totalFreeBytes()==3648*MiB && x.freeIntervalCount()==2);
 for(unsigned late:{0u,17u,31u}) {
    std::vector<Win> v;
    for(unsigned i=0;i<32;++i) {
       Win w{};const bool rs=i==late;
       assert(x.allocate(rs,&w.slot,&w.a,&w.len,true,false,!rs && i%5==1));
       if(rs)assert(w.slot==0 && w.a==lo && w.len==768*MiB);
       else assert(w.len==(i%5==1?128:64)*MiB);
       assert((w.a>=lo && w.a+w.len<=end) || (w.a>=hi && w.a+w.len<=top));
       for(auto z:v)assert(w.a+w.len<=z.a || z.a+z.len<=w.a);
       v.push_back(w);
    }
    Win q{};assert(!x.allocate(false,&q.slot,&q.a,&q.len,true));
    for(auto w:v)x.release(w.slot,w.a,w.len);
    assert(x.totalFreeBytes()==3648*MiB && x.freeIntervalCount()==2);
 }
 std::mt19937 r(390039);std::vector<Win> live;
 unsigned large=0,fails=0,high=0;
 for(unsigned k=0;k<500000;++k) {
    if(!live.empty() && r()%100<41) {
       const auto j=r()%live.size();auto w=live[j];
       x.release(w.slot,w.a,w.len);live.erase(live.begin()+j);
    } else {
       Win w{};bool rs=(r()%20==1);bool big=(r()%3!=0);
       if(x.allocate(rs,&w.slot,&w.a,&w.len,true,!big&&r()%3==0,big)) {
           assert(w.a%4096==0 && w.len>=32*MiB && w.len%4096==0);
           assert((w.a>=lo && w.a+w.len<=end) || (w.a>=hi && w.a+w.len<=top));
           if(rs)assert(w.a<end);
           for(auto z:live)assert(w.slot!=z.slot && (w.a+w.len<=z.a || z.a+z.len<=w.a));
           high+=w.a>=hi;large+=w.len==128*MiB;
           live.push_back(w);
       }else{assert(w.slot==32 && !w.a && !w.len);++fails;}
    }
    uint64_t t=x.totalFreeBytes();for(auto w:live)t+=w.len;
    assert(t==3648*MiB && x.activeClients()==live.size());
 }
 for(auto w:live)x.release(w.slot,w.a,w.len);
 assert(x.totalFreeBytes()==3648*MiB && x.freeIntervalCount()==2 && !x.activeClients() && large && high && fails);
 printf("PASS 500000 split-bank operations, 32 slots, protected gaps, exact conservation. high=%u large=%u refused=%u\n",high,large,fails);
}
