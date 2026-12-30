// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// Ranges published by DbyTouch.cpp. U19 device test: panel and pointer both run top to bottom.
struct DbyPointer {
    bool down=false, blocked=false, dragging=false;
    bool pair=false,cancel=false;
    int finger=-1;
    template<class Send> bool pairTap(bool armed,unsigned n,int id,int rx,int ry,Send send){
        if(!pair){
            if(!armed || !n || down || blocked)return false;
            pair=true;cancel=n!=1;finger=id;x=scale(rx,30480);y=scale(ry,20320);
        }
        if(n){
            int dx=(int)scale(rx,30480)-x,dy=(int)scale(ry,20320)-y;
            if(n!=1 || id!=finger || dx>460 || dx< -460 || dy>600 || dy< -600)cancel=true;
            return true;
        }
        pair=false;
        if(!cancel && send(0,x,y)){
            for(unsigned k=0;k<2;k++){
                if(!send(1,x,y))break;
                if(!send(0,x,y)){down=true;blocked=true;break;}
            }
        }
        return true;
    }
    uint16_t x=0,y=0;
    static uint16_t scale(int v,int range) {
        if(v<=0)return 0;
        if(v>=range-1)return 32767;
        return (uint16_t)(((unsigned)v*32767u)/(unsigned)(range-1));
    }
    template<class Send> void update(unsigned n,int id,int rx,int ry,Send send) {
        if(n>1 || (down && n && finger!=id)) blocked=true;
        if(!n || blocked) {
            if(down && send(0,x,y)){down=false;dragging=false;}
            if(!n && !down)blocked=false;
            return;
        }
        uint16_t nx=scale(rx,30480), ny=scale(ry,20320);
        // Filter touch jitter so a tap does not become a tiny drag.
        // Keep the original tap slop until a drag is successfully sent. Once dragging,
        // a displacement of about one logical display pixel should suffice.
        const int dx=dragging?12:90, dy=dragging?20:140;
        if(down && (int)nx-x<=dx && (int)x-nx<=dx && (int)ny-y<=dy && (int)y-ny<=dy)return;
        if(!down && !send(0,nx,ny))return;
        if((!down || x!=nx || y!=ny) && send(1,nx,ny)){
            dragging=down;down=true;finger=id;x=nx;y=ny;
        }
    }
};
