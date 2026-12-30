#pragma once
#include <stdint.h>
#include "DbyGlyphs.h"
// Lower 32% in panel coordinates. Shared layout for painted keys and hit testing.
struct DbyKeys {
 enum : unsigned { Off=0, Closed=1, Open=2, Shift=3, Armed=4, Cmd=5, NoKey=99, Toggle=60 };
 unsigned mode=Off, painted=Off, usb=0;
 bool held=false, retry=false;
 static unsigned hit(unsigned m,int x,int y){
    if(!m||x<0||x>=30480||y<0||y>=20320)return NoKey;
    if(m==Closed||m==Armed)return x<5080 && y>=19020 ? Toggle:NoKey;
    if(y<12518)return NoKey;
    if(y<13818)return 61+(unsigned)x/5080;
    unsigned i=(unsigned)(y-13818)*5/6502*12+(unsigned)x/2540;
    return i==47?Toggle:i;
 }
 static uint8_t usage(unsigned i){
    static const uint8_t map[60]={
      30,31,32,33,34,35,36,37,38,39,45,42,
      20,26,8,21,23,28,24,12,18,19,47,48,
      4,22,7,9,10,11,13,14,15,51,52,40,
      0,29,27,6,25,5,17,16,54,55,56,0,
      53,46,49,43,44,44,44,44,44,44,80,79};
    return i<60?map[i]:0;
 }
 void set(unsigned m){__atomic_store_n(&mode,m,__ATOMIC_RELEASE);}
 template<class Send> bool update(unsigned n,int x,int y,Send send){
    if(retry)retry=!send(0,0);
    if(!n){held=false;return false;}
    if(held)return true;
    unsigned m=__atomic_load_n(&painted,__ATOMIC_ACQUIRE);
    unsigned i=hit(m,x,y);
    if(i==NoKey)return false;
    held=true;
    if(n!=1 || retry || m!=__atomic_load_n(&mode,__ATOMIC_ACQUIRE))return true;
    if(i==Toggle)set(m==Closed?Open:Closed);
    else if(i==64)set(Armed);
    else if(i>=61 && i<=66){
       // Cmd-Space, Cmd-Shift-A, Cmd-O, reserved, PgUp, PgDn.
       static const uint8_t code[]={44,4,18,0,75,78};
       unsigned mod=i==62?10u:(i<=63?8u:0u);
       if(send(mod,code[i-61]))retry=!send(0,0);
       set(i==62||i==63?Closed:Open);
    }
    else if(i==52)set(m==Cmd?Open:Cmd);
    else if(i==57){if(send(0,41))retry=!send(0,0);set(Open);}
    else if(i==36)set(m==Shift?Open:Shift);
    else {
       bool shifted=m==Shift && usage(i)!=42 && usage(i)!=40 && usage(i)!=43 && usage(i)<80;
       if(send(m==Cmd?8:(shifted?2:0),usage(i)))retry=!send(0,0);
       if(m==Shift||m==Cmd)set(Open);
    }
    return true;
 }
 void draw(volatile uint32_t *fb,uint64_t len,unsigned w,unsigned h,unsigned pitch,const char (*panel)[16]=nullptr){
    unsigned m=__atomic_load_n(&mode,__ATOMIC_ACQUIRE);
    if(!m || !fb || w<720 || h<960 || w>4096 || h>4096 || pitch<w || pitch>8192 || len<4ull*pitch*h)return;
    static const char normal[]="1234567890- " "qwertyuiop[]" "asdfghjkl;' " " zxcvbnm,./ " "\x60=\\         ";
    static const char upper[]="!@#$%^&*()_ " "QWERTYUIOP{}" "ASDFGHJKL:\" " " ZXCVBNM<>? " "~+|         ";
    static_assert(sizeof normal==61 && sizeof upper==61,"keyboard rows");
    bool collapsed=m==Closed||m==Armed;
    unsigned top=h*13818/20320;
    for(unsigned i=collapsed?unsigned(Toggle):0u;i<=(collapsed?unsigned(Toggle):66u);++i){
       if((i>53 && i<57)||(!collapsed && i==Toggle))continue;
       unsigned l=i==Toggle?0:i%12*w/12,r=i==Toggle?w/6:(i==53?9:i%12+1)*w/12;
       unsigned t=i==Toggle?h*19020/20320:top+i/12*(h-top)/5;
       unsigned b=i==Toggle?h:top+(i/12+1)*(h-top)/5;
       if(i>Toggle){l=(i-61)*w/6;r=(i-60)*w/6;t=h*12518/20320;b=top;}
       const char *s=nullptr;
       switch(i){
        case 11:s="Back";break;case 35:s="Enter";break;case 36:s="Shift";break;
        case 47:s="Hide";break;case 51:s="Tab";break;case 52:s="Cmd";break;case 53:s="Space";break;case 57:s="Esc";break;
        case 61:s="Search";break;case 62:s="Apps";break;case 63:s="Open";break;
        case 64:s="2x";break;case 65:s="PgUp";break;case 66:s="PgDn";break;
        case 58:s="<";break;case 59:s=">";break;case Toggle:s=m==Armed?"2x":(usb==1?"KB USB?":usb==2?"KB USB+":usb==3?"KB USB!":"KB");break;
       }
       unsigned n=0;if(s){while(s[n])++n;}else n=1;
       unsigned z=(r-l-8)/(16*n);if(z>2)z=2;if(z*30>b-t-6)z=1;
       if(!z || n*16*z>r-l || 30*z>b-t)continue;
       unsigned cx=l+(r-l-n*16*z)/2,cy=t+(b-t-30*z)/2;
       uint32_t color=(i==35 || i==61 || (i==52 && m==Cmd) || i==Toggle || (i==36 && m==Shift))?0xff2573c8u:(s?0xff38495fu:0xff243144u);
       if(i==64||m==Armed)color=0xff9b5320u;
       for(unsigned y=t;y<b;y++){
          volatile uint32_t *row=fb+y*pitch;
          bool border=y<t+2 || y+2>=b;
          for(unsigned x=l;x<r;x++)row[x]=(border||x<l+2||x+2>=r)?0xff101924u:color;
       }
       if(i==Toggle && m==Closed && panel && r-l>=244u && b-t>=94u){
          for(unsigned line=0;line<3;line++){
             unsigned length=0;
             while(length<15 && panel[line][length])++length;
             unsigned x0=l+(r-l-16u*length)/2u, y0=t+(b-t-90u)/2u+line*30u;
             for(unsigned j=0;j<length;j++){
                unsigned c=(uint8_t)panel[line][j];
                if(c<32 || c>126)continue;
                for(unsigned y=0;y<30;y++){
                   unsigned bits=dbyFont[c-32][y];
                   volatile uint32_t *row=fb+(y0+y)*pitch+x0+j*16u;
                   for(unsigned x=0;x<16;x++)if(bits&(1u<<x))row[x]=0xffffffffu;
                }
             }
          }
          continue;
       }
       for(unsigned j=0;j<n;j++){
          unsigned c=s?s[j]:(m==Shift?upper:normal)[i];
          if(c<32||c>126)continue;
          for(unsigned y=0;y<30*z;y++){
             unsigned bits=dbyFont[c-32][y/z];
             volatile uint32_t *row=fb+(cy+y)*pitch+cx+j*16*z;
             for(unsigned x=0;x<16*z;x++)if(bits&(1u<<(x/z)))row[x]=0xffffffff;
          }
       }
    }
    __atomic_store_n(&painted,m,__ATOMIC_RELEASE);
 }
};
