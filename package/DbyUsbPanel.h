#pragma once
#include <stdint.h>
#include "QcomXnuUsbDebug/include/QcomXnuUsbDebug.h"

// Worker-only display state. USB transport configuration can persist in HS suspend.
// The monitor queries every 15 s. Require a recent queued reply even if DTR sticks.
struct DbyUsbActivity {
    uint64_t replies,lastReply;
    uint32_t generation;
    bool live(const qcom_usb_debug_status &s,uint64_t now) {
        bool ready=s.host_ready && s.link==0;
        if(!ready || s.rx_generation!=generation)lastReply=0;
        if(ready && s.control_replies!=replies)lastReply=now;
        generation=s.rx_generation;
        replies=s.control_replies;
        return ready && lastReply && now>=lastReply && now-lastReply<=20000000u;
    }
};
// One worker publishes progress. Drawing never touches the device or its guard.
// Words are independently sampled; this display is advisory, not a transaction.
struct DbyUsbPanel {
    uint64_t heartbeat, counts, detail, enumeration;
    uint32_t previous;
    void publish(const qcom_usb_debug_status &s, uint64_t us) {
        uint64_t a=(s.poll_calls/100u)%1000u | ((s.control_replies%1000u)<<10)
                   | (uint64_t(s.host_ready!=0)<<20) | (uint64_t(s.rx_generation%100u)<<21)
                   | (uint64_t(s.link & 15u)<<28) | (uint64_t(s.error%100u)<<32)
                   | (uint64_t((0u-unsigned(s.core_result))%100u)<<40);
        uint64_t b=(s.erratic%100u) | (uint64_t(s.duplicates%100u)<<8)
                   | (uint64_t(s.ep0%10u)<<16) | (uint64_t(s.control_enabled!=0)<<24)
                   | (uint64_t(s.link==0xffu)<<25);
        uint64_t e=(s.resets%100u) | (uint64_t(s.connects%100u)<<8)
                   | (uint64_t(s.setups%1000u)<<16) | (uint64_t(s.setup_flags&15u)<<28)
                  ;
        __atomic_store_n(&enumeration,e,__ATOMIC_RELEASE);
        __atomic_store_n(&detail,b,__ATOMIC_RELAXED);
        __atomic_store_n(&counts,a,__ATOMIC_RELEASE);
        if(previous!=s.poll_calls) {
            previous=s.poll_calls;
            __atomic_store_n(&heartbeat,us,__ATOMIC_RELEASE);
        }
    }
    static void number(char *p, unsigned n, unsigned count) {
        while(count){p[--count]=char('0'+n%10u);n/=10u;}
    }
    static void label(char *p,const char *s) {
        unsigned i=0;
        for(;i<15 && s[i];++i)p[i]=s[i];
        p[i]=0;
    }
    void render(char (*rows)[16],uint64_t now,unsigned indicator) const {
        uint64_t when=__atomic_load_n(&heartbeat,__ATOMIC_ACQUIRE);
        uint64_t a=__atomic_load_n(&counts,__ATOMIC_ACQUIRE);
        uint64_t b=__atomic_load_n(&detail,__ATOMIC_RELAXED);
        label(rows[0],"KB P000 Q000 D0");
        number(rows[0]+4,unsigned(a&1023u),3);
        number(rows[0]+9,unsigned((a>>10)&1023u),3);
        number(rows[0]+14,unsigned((a>>20)&1u),1);
        if(indicator==3)label(rows[0],"KB FAIL");
        else if(!when)label(rows[0],"KB WAIT");
        else if(now>when && now-when>2000000u)label(rows[0],"KB STALE");
        label(rows[1],"G00 L0 E00 C00");
        number(rows[1]+1,unsigned((a>>21)&127u),2);
        rows[1][5]=(!when || (b>>25))?'-':"0123456789ABCDEF"[(a>>28)&15u];
        number(rows[1]+8,unsigned((a>>32)&255u),2);
        number(rows[1]+12,unsigned((a>>40)&255u),2);
        uint64_t e=__atomic_load_n(&enumeration,__ATOMIC_ACQUIRE);
        if(when && !(a&(1ull<<20)) && e && indicator!=3){
            label(rows[2],"B00N00U000H0S0");
            number(rows[2]+1,unsigned(e&255u),2);
            number(rows[2]+4,unsigned((e>>8)&255u),2);
            number(rows[2]+7,unsigned((e>>16)&1023u),3);
            rows[2][11]="0123456789ABCDEF"[(e>>28)&15u];
            number(rows[2]+13,unsigned((b>>16)&255u),1);
            return;
        }
        label(rows[2],"R00 T00 S0 A0");
        number(rows[2]+1,unsigned(b&255u),2);
        number(rows[2]+5,unsigned((b>>8)&255u),2);
        number(rows[2]+9,unsigned((b>>16)&255u),1);
        number(rows[2]+12,unsigned((b>>24)&1u),1);
    }
};
