#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
struct Perf38 {
    unsigned online=8,total=8,valid=1,flags=0,first=0,errors=0,samples=0,mask0=0xfffe,mask1=0x100;
    unsigned state[3]={1516800,710400,844800},level[3]={13,0,0},request[3]={1516800,710400,844800},ceiling[3]={1804800,2419200,2841600},en[3]={1,1,1},perCore[3]={};
    int cpuMc=42000,gpuMc=38400;
};
static unsigned dby38KHz(unsigned row){
    if(!row || row==~0u)return 0;
    return row>>30?(row&255u)*19200u:300000u;
}
#include "DbyPerf39.h"
struct Hardware{
    unsigned perf[3]={13,0,0},ops=0;
    int fail=-1,bad=-1;
    unsigned read(unsigned d,unsigned offset){
        assert(d<3);
        if(offset==0x320)return perf[d];
        assert(offset>=0x100 && offset<0x1a0 && !(offset&3));
        unsigned i=(offset-0x100)/4;
        if(int(d)==bad && i==2)return ~0u;
        unsigned mult=d==0?std::min(14+5*i,94u):d==1?std::min(37+5*i,126u):std::min(44+5*i,148u);
        return (1u<<30)|((d==0?4u:d==1?3u:1u)<<16)|mult;
    }
    void write(unsigned d,unsigned off,unsigned row){
        assert(d<3 && off==0x320 && row<40);
        ++ops;
        if(int(d)!=fail)perf[d]=row;
    }
};
int main(){
    for(int mode=0;mode<=12;++mode){
        DbyBoost39 g;Hardware h;Perf38 r;
        if(mode==1)r.online=7;
        if(mode==2)r.valid=0;
        if(mode==3)r.perCore[0]=1;
        if(mode==4)r.ceiling[2]++;
        if(mode==5)h.bad=1;
        if(mode==6)r.request[0]=600000;
        if(mode==7)h.fail=1;
        if(mode==8)r.cpuMc=76000;
        if(mode==9)r.gpuMc=75000;
        for(unsigned i=1;i<=4;++i)g.step(h,r,i,i,i*32000);
        if(mode>0 && mode<10){
            assert(!g.active && g.errors && g.first && !h.perf[1] && h.perf[0]==13 && !h.perf[2]);
            if(mode==7)assert(h.ops==3 && g.restores==1 && g.blocked);
            else assert(!h.ops);
            continue;
        }
        assert(g.active && g.state==2 && h.perf[0]==16 && h.perf[1]==18 && h.perf[2]==21);
        if(mode==10){
            h.perf[2]=3;
            g.step(h,r,5,5,160000);
            assert(g.blocked && g.state==3 && h.perf[2]==3 && h.perf[0]==13 && !h.perf[1]);continue;
        }
        for(unsigned d=0;d<3;++d)r.state[d]=r.request[d]=r.ceiling[d];
        if(mode==11){
            r.state[1]=710400;
            for(unsigned i=5;i<=10;++i)g.step(h,r,i,i,i*32000);
            assert(!g.active && g.limited==1 && g.restores==3);continue;
        }
        if(mode==12){
            r.en[1]=0;r.flags=64;g.step(h,r,5,5,160000);assert(g.state==4 && g.blocked && h.perf[1]==18 && g.restores==2);
            r.en[1]=1;r.flags=0;g.step(h,r,5,5,192000);assert(g.state==3 && g.restores==3 && !h.perf[1]);continue;
        }
        for(unsigned i=5;i<50;++i)g.step(h,r,4,4,i*32000);
        assert(!g.active && g.restores==3 && !g.errors && h.ops==6);
        g.step(h,r,5,5,1600000);assert(g.active);
        r.mask0&=~2;g.step(h,r,5,6,1632000);assert(!g.active && g.sensorFail==1);
        r.mask0=0xfffe;
        std::mt19937 rng(8250);
        for(unsigned i=52;i<100052;++i){
            if(!(rng()%23))r.cpuMc=30000+rng()%55000;
            r.valid=rng()%43!=0;
            g.step(h,r,i/7,i/5,i*32000ull);
            if(!r.valid || g.hot || r.cpuMc>=75000)assert(!g.active);
            if(g.active)assert(g.good==4 && r.valid && r.cpuMc<75000 && !g.hot);
            for(unsigned d=0;d<3;d++)assert(h.perf[d]==(g.active?g.top[d]:g.base[d]));
        }
    }
    puts("PASS 100000 thermal transitions, non-turbo selection, peak votes, idle, rollback, readback, unplug, foreign owner, mitigation");
}
