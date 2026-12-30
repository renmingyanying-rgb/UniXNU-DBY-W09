#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
enum {kIOReturnNotPermitted=-1,kIOReturnBadArgument=-2,kIOReturnNotReady=-3,kIOReturnNoMemory=-4,kIOReturnIOError=-5};
using addr64_t=uintptr_t;
using IOReturn=int;
using OriginalLegacySwapRequest=int;
struct PE_Video{unsigned v_width,v_height,v_depth,v_rotate,v_rowBytes,v_baseAddr;};
static int kernel_task,kIODirectionInOut=1,kIOMemoryKernelUserShared=2,NGP_BGRX8888=3;
unsigned dby39_blank_stats[8],dby35_guard[9]={1},dby_orientation=1;
static int mode;
static unsigned failed,offered,notes,prepares,successful,flushed;
static int lastStatus;
static std::vector<unsigned char> blankbuf(16384000,123);
struct IOBufferMemoryDescriptor{
 unsigned refs=1;
 static IOBufferMemoryDescriptor *inTaskWithOptions(int,int f,uint64_t n,unsigned a);
 void *getBytesNoCopy(){return mode==7?nullptr:blankbuf.data();}
 uint64_t getLength(){return mode==8?1:16384000;}
} descriptor;
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(int,int f,uint64_t n,unsigned a){
 assert(f==3 && n==16384000 && a==4096);return mode==6?nullptr:&descriptor;
}
static void flush_dcache64(addr64_t p,unsigned n,bool b){
 assert(p==(uintptr_t)blankbuf.data() && n==16384000 && !b);++flushed;
}
static bool native_legacy_surface_bounds(unsigned w,unsigned h,unsigned stride,uint64_t length,uint64_t alloc){
 return mode!=3 && w==2560 && h==1600 && stride==10240 && length==16384000 && alloc==length;
}
static bool native_legacy_prepare_scanout(){++prepares;return mode!=5;}
static int dby_logical_video(PE_Video *v){*v={2560,1600,32,0,10240,0x9c000000};return mode==2;}
static void native_legacy_transfer_observed(int rc,const int *req,unsigned bytes){assert(rc<0 && req && !bytes);++failed;lastStatus=rc;}
static void native_legacy_swap_stage(unsigned stage){assert(stage==1);++successful;}
static bool native_legacy_gpu_offer(void *,IOBufferMemoryDescriptor *m,unsigned stride,unsigned w,unsigned h,unsigned f){
 assert(flushed==1 && m==&descriptor && stride==10240 && w==2560 && h==1600 && f==3);
 for(auto z:blankbuf)assert(z==0);
 ++offered;if(mode==9)return false;
 ++m->refs;return true;
}
struct Display{
 struct {bool deferFallbackKickIfActive(){return mode==4;}}snapshotPin;
 struct Mapping{
  unsigned getPhysicalAddress(){return 0x9c000000;}
  unsigned getLength(){return 16384000;}
 } mapping,*bootMapping=&mapping;
 IOBufferMemoryDescriptor *blank39=nullptr;
 bool shadowValid=true,gpuBypass=false,transferred=false,activeBlank39=false;
 const int *gpuRequest=nullptr;
 unsigned gpuTraceRequest=0,gpuLength=0;
 const int scanBlank=0;
 unsigned traceId(const int *q){return *q;}
 void getDisplayDimensions(unsigned *w,unsigned *h){*w=2560;*h=mode==1?2560:1600;}
 void directToBoot(){assert(flushed && prepares==1);}
 void noteScanTaken(const int *q,const int *p){assert(p==&scanBlank && *q==2985);++notes;}
#include "blank.inc"
};
int main(){
 for(mode=0;mode<14;++mode){
   Display d;int q=2985;
   if(mode==10)d.gpuBypass=true;
   dby35_guard[1]=mode==11;dby_orientation=mode==12?0:mode==13?2:1;
   failed=offered=notes=prepares=successful=flushed=0;lastStatus=0;descriptor.refs=1;
   memset(blankbuf.data(),0x55,blankbuf.size());
   d.dby39_blank(&q);
   if(mode==0 || mode==13){
     assert(!failed && d.transferred && d.activeBlank39 && !d.shadowValid && d.gpuRequest==&q && d.gpuTraceRequest==2985);
     assert(d.gpuLength==16384000 && notes==1 && successful==1 && offered==1 && descriptor.refs==2);
   }else{
     assert(!d.transferred && !d.activeBlank39 && d.shadowValid && !d.gpuRequest && !successful && descriptor.refs==1);
     assert(failed==unsigned(mode!=4) && (lastStatus<0)==(mode!=4));
     assert(offered==unsigned(mode==9));
   }
 }
 assert(dby39_blank_stats[0]==14 && dby39_blank_stats[1]==1 && dby39_blank_stats[2]==2 && dby39_blank_stats[3]==11);
 assert(dby39_blank_stats[4]==2);
 puts("PASS blank actual source, both orientations, pin, dimensions, inactive gate, bad map, no memory, offer failure");
}
