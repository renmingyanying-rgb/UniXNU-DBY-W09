// DBY-W09 live FDT /soc/qcom,cpufreq-hw 3 x 0x1000 EPSS, shared DCVS.
// U38 real hardware: 8 online, initial rows 13/0/0, ceilings below.
// CPU 1-x 75 C passive trip, 5 C release in live.fdt. No regulator or L3 writes.
#pragma once
#include <stdint.h>
struct DbyBoost39 {
    unsigned base[3]{},current[3]{},top[3]{},changes[3]{};
    unsigned state=0,flags=0,first=0,errors=0,thermal=0,hot=0,active=0,restores=0;
    unsigned prevFinger=0,prevFrame=0,demand=0,good=0,blocked=0,sensorFail=0;
    unsigned low[3]{},limit=0,limited=0;
    uint64_t until=0,prior=0,release=0;
    // Bit flags: topology, domain, mode, LUT, baseline, ownership, readback,
    // invalid sensor, temperature, delayed worker, hardware mitigation.
    void fail(unsigned f){
        flags|=f;
        if(!first)first=f;
        ++errors;
    }
    template<class HW> bool discover(HW &hw,const Perf38 &r){
        static constexpr unsigned maxKHz[]={1804800,2419200,2841600};
        static constexpr unsigned defaultKHz[]={1516800,710400,844800};
        for(unsigned d=0;d<3;++d){
            if(!r.en[d] || r.perCore[d] || r.ceiling[d]!=maxKHz[d]){fail(4u);return false;}
            unsigned last=0,pick=0;
            bool end=false;
            for(unsigned i=0;i<40;++i){
                unsigned row=hw.read(d,0x100+4*i),khz=dby38KHz(row);
                if(!khz || khz<last || khz>maxKHz[d]){fail(8u);return false;}
                if(last==khz){end=true;break;}
                last=khz;
                // The single-core domain can use its own one-core OPP.
                // Do not select a one-core-only row on a shared cluster.
                if(d==2 || ((row>>16)&7u)!=1u)pick=i;
            }
            if(!end || last!=r.ceiling[d] || pick<=r.level[d]){fail(8u);return false;}
            if(r.request[d]!=defaultKHz[d] || r.level[d]!=(d?0u:13u) || hw.read(d,0x320)!=r.level[d]){fail(16u);return false;}
            base[d]=current[d]=r.level[d];top[d]=pick;
        }
        state=1;
        return true;
    }
    template<class HW> bool apply(HW &hw,unsigned d,unsigned level){
        // Never overwrite a request changed by a different power owner.
        if(hw.read(d,0x320)!=current[d]){fail(32u<<d);return false;}
        if(current[d]==level)return true;
        hw.write(d,0x320,level);
        const unsigned got=hw.read(d,0x320);
        if(got!=level){fail(256u<<d);return false;}
        current[d]=level;++changes[d];
        return true;
    }
    template<class HW> void step(HW &hw,const Perf38 &r,unsigned finger,unsigned frame,uint64_t now){
        flags=0;
        if(finger!=prevFinger || frame!=prevFrame){
            prevFinger=finger;prevFrame=frame;until=now+1250000; ++demand;
        }
        const bool late=prior && (now<prior || now-prior>250000);
        prior=now;
        const bool topology=r.online==8 && r.total==8;
        const bool domains=!(r.flags&0x3fffu) && !r.perCore[0] && !r.perCore[1] && !r.perCore[2];
        if(!topology)fail(1);
        if(!domains)fail(2);
        if(late)fail(8192u);
        const bool sensors=r.valid && (r.mask0&0xfffe)==0xfffe && (r.mask1&0x100) &&
            r.cpuMc>= -40000 && r.gpuMc>= -40000 && r.cpuMc<=150000 && r.gpuMc<=150000;
        if(!sensors){++sensorFail;fail(2048u);}
        if(r.cpuMc>=75000 || r.gpuMc>=75000){
            if(!hot)++thermal;
            hot=1;fail(4096u);
        }else if(sensors && r.cpuMc<=70000 && r.gpuMc<=70000)hot=0;
        if(!flags && !hot){if(good<4)++good;}else good=0;
        if(!state && good==4 && !blocked){
            if(!discover(hw,r)){blocked=1;state=3;return;}
        }
        if(!state || state==3)return;
        if(!domains){
            // A disabled domain is inaccessible. Revisit restore for this domain
            // after it is valid again. Do not leave the other clusters boosted.
            blocked=1;
        }
        if(active && domains){
            for(unsigned d=0;d<3;++d){
                if(r.state[d]+38400u<r.request[d])++low[d];else low[d]=0;
                if(low[d]>=6){limit|=1u<<d;low[d]=0;}
            }
            if(limit){fail(16384u);release=now+2000000;limit=0;++limited;}
        }
        bool on=!blocked && good==4 && now<until && now>=release;
        if(on){
            for(unsigned d=0;d<3;++d){
                if(!apply(hw,d,top[d])){blocked=1;on=false;break;}
            }
        }
        if(!on){
            unsigned pending=0;
            for(unsigned d=0;d<3;++d){
                low[d]=0;
                if(current[d]==base[d])continue;
                if(!r.en[d] || r.perCore[d] || (r.flags&((1u<<d)|(1u<<(5+d))|(1u<<(8+d))))) {
                    pending|=1u<<d;continue;
                }
                if(!apply(hw,d,base[d])){
                    blocked=1;
                    if(hw.read(d,0x320)==current[d])pending|=1u<<d;
                }else ++restores;
            }
            state=pending?4u:blocked?3u:1u;
        }else state=2;
        active=on;
    }
};
