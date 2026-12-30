// SPDX-License-Identifier: BSD-2-Clause-Patent
// DBY-W09 single pointer. Keep macOS IOHIDDevice ABI and upstream class name, no donor board hardware.
#include "OriginalHidDeviceMacABI.h"
#include "DbyPointer.h"
#include "DbyRotation.h"
extern "C" unsigned dby_orientation,dby_usb_indicator;
extern "C" void dby_usb_panel_text(char (*)[16],unsigned);
#include "DbyKeys.h"
static DbyKeys keys;
extern "C" unsigned dby32_keys(unsigned *usb,char (*panel)[16]){
    *usb=__atomic_load_n(&dby_usb_indicator,__ATOMIC_ACQUIRE);
    if(*usb)dby_usb_panel_text(panel,*usb);
    return __atomic_load_n(&keys.mode,__ATOMIC_ACQUIRE);
}
extern "C" void dby32_painted(unsigned mode){
    __atomic_store_n(&keys.painted,mode,__ATOMIC_RELEASE);
}
static const uint8_t keyDescriptor[]={
 0x05,1,0x09,6,0xa1,1,0x85,4,0x05,7,
 0x19,0xe0,0x29,0xe7,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,
 0x75,8,0x95,1,0x81,3,0x19,0,0x29,0x65,0x15,0,0x25,0x65,0x95,6,0x81,0,0xc0
};
extern "C" void dby_draw_keys(uintptr_t,uint64_t,unsigned,unsigned);
extern "C" void dby_draw_keys(uintptr_t base,uint64_t len,unsigned w,unsigned h){
    if(!h || !base || (base&3) || len>128ull*1024*1024 || len%(4ull*h))return;
    unsigned state=__atomic_load_n(&dby_usb_indicator,__ATOMIC_ACQUIRE);
    char panel[3][16];
    if(state)dby_usb_panel_text(panel,state);
    keys.draw(reinterpret_cast<volatile uint32_t *>(base),len,w,h,(unsigned)(len/(4ull*h)),state?panel:nullptr);
}
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSString.h>
extern "C" {
void native_hid_input_observed(unsigned,int);
void native_touch_set_sink(void (*)(void *),void *);
extern volatile uint32_t native_touch_count;
extern volatile int native_touch_xs[12],native_touch_ys[12],native_touch_ids[12];
extern "C" void dby24_input(void);
volatile uint32_t dbyPointerStats[5];
IOService *native_hid_input_allocate(void);
}
static const unsigned char pointerDescriptor[]={
    // Report 3: Absolute Mouse / Pointer
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x02,       // Usage (Mouse)
    0xa1, 0x01,       // Collection (Application)
    0x09, 0x01,       //   Usage (Pointer)
    0xa1, 0x00,       //   Collection (Physical)
    0x85, 0x03,       //     Report ID (3)
    0x05, 0x09,       //     Usage Page (Button)
    0x19, 0x01,       //     Usage Minimum (Button 1)
    0x29, 0x03,       //     Usage Maximum (Button 3)
    0x15, 0x00,       //     Logical Minimum (0)
    0x25, 0x01,       //     Logical Maximum (1)
    0x75, 0x01,       //     Report Size (1)
    0x95, 0x03,       //     Report Count (3)
    0x81, 0x02,       //     Input (Data, Var, Abs)
    0x75, 0x05,       //     Report Size (5)
    0x95, 0x01,       //     Report Count (1)
    0x81, 0x03,       //     Input (Const, Var, Abs)
    0x05, 0x01,       //     Usage Page (Generic Desktop)
    0x09, 0x30,       //     Usage (X)
    0x09, 0x31,       //     Usage (Y)
    0x15, 0x00,       //     Logical Minimum (0)
    0x26, 0xff, 0x7f, //     Logical Maximum (32767)
    0x35, 0x00,       //     Physical Minimum (0)
    0x46, 0xff, 0x7f, //     Physical Maximum (32767)
    0x75, 0x10,       //     Report Size (16)
    0x95, 0x02,       //     Report Count (2)
    0x81, 0x02,       //     Input (Data, Var, Abs)
    0xc0,0xc0
};
class PipaMacHidInput : public IOHIDDevice {
    OSDeclareDefaultStructors(PipaMacHidInput)
    IOWorkLoop *loop=nullptr;
    DbyPointer pointer;
    bool keyboardOnly=false;
    PipaMacHidInput *keyboard=nullptr;
    bool keyReport(unsigned mods,unsigned key){
        uint8_t report[9]={4,(uint8_t)mods,0,(uint8_t)key,0,0,0,0,0};
        auto *buf=IOBufferMemoryDescriptor::withBytes(report,sizeof report,kIODirectionNone);
        IOReturn rc=buf?handleReport(buf,kIOHIDReportTypeInput,0):kIOReturnNoMemory;
        OSSafeReleaseNULL(buf);
        return rc==kIOReturnSuccess;
    }
    // Invoked synchronously on the single publishing worker, after its release store.
    static void touch(void *ctx){
        auto *self=static_cast<PipaMacHidInput *>(ctx);
        if(!self)return;
        unsigned n=native_touch_count;
        int lx=n?native_touch_xs[0]:0,ly=n?native_touch_ys[0]:0;
        dbyLogicalTouch(__atomic_load_n(&dby_orientation,__ATOMIC_ACQUIRE),lx,ly);
        dbyPointerStats[0]++;
        if(n)dbyPointerStats[1]++;
        if(self->keyboard && !self->pointer.pair && !self->pointer.down && !self->pointer.blocked &&
           keys.update(n,lx,ly,
            [self](unsigned mods,unsigned key){return self->keyboard->keyReport(mods,key);}))return;
        auto pointerReport=[self](unsigned button,uint16_t x,uint16_t y){
            unsigned char data[6]={3,(uint8_t)button,(uint8_t)x,(uint8_t)(x>>8),(uint8_t)y,(uint8_t)(y>>8)};
            auto *buf=IOBufferMemoryDescriptor::withBytes(data,sizeof data,kIODirectionNone);
            IOReturn rc=buf?self->handleReport(buf,kIOHIDReportTypeInput,0):kIOReturnNoMemory;
            OSSafeReleaseNULL(buf);
            native_hid_input_observed(6,rc);
            if(rc!=kIOReturnSuccess)dbyPointerStats[4]++;
            else {dbyPointerStats[button?2:3]++; if(button)dby24_input();}
            return rc==kIOReturnSuccess;
        };
        unsigned mode=__atomic_load_n(&keys.mode,__ATOMIC_ACQUIRE);
        bool armed=mode==DbyKeys::Armed && __atomic_load_n(&keys.painted,__ATOMIC_ACQUIRE)==mode;
        int id=n?native_touch_ids[0]:0;
        if(self->pointer.pairTap(armed,n,id,lx,ly,pointerReport)){
            if(!n)keys.set(DbyKeys::Closed);
            return;
        }
        self->pointer.update(n,id,lx,ly,pointerReport);
    }
public:
    IOWorkLoop *getWorkLoop() const override {return loop;}
    OSString *newTransportString() const override {return OSString::withCString("SPI");}
    OSString *newProductString() const override {return OSString::withCString(keyboardOnly?"DBY-W09 Screen Keyboard":"DBY-W09 Touch Pointer");}
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if(!out)return kIOReturnBadArgument;
        *out=IOBufferMemoryDescriptor::withBytes(keyboardOnly?keyDescriptor:pointerDescriptor,keyboardOnly?sizeof keyDescriptor:sizeof pointerDescriptor,kIODirectionNone);
        return *out?kIOReturnSuccess:kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        loop=IOWorkLoop::workLoop();
        if(!loop || !setProperty("HIDDefaultBehavior",kOSBooleanTrue))return false;
        setProperty("Built-In",kOSBooleanTrue);
        if(!keyboardOnly)setProperty("DisplayIntegrated",kOSBooleanTrue);
        if(!IOHIDDevice::start(provider))return false;
        registerService();
        if(keyboardOnly)return true;
        auto *kb=new PipaMacHidInput;
        if(kb){
            kb->keyboardOnly=true;
            bool attached=kb->init() && kb->attach(provider);
            if(attached && kb->start(provider)){
                keyboard=kb;
                keys.set(DbyKeys::Closed);
            }else{
                if(attached)kb->detach(provider);
                kb->release();
            }
        }
        native_touch_set_sink(&PipaMacHidInput::touch,this);
        native_hid_input_observed(2,0);
        return true;
    }
    void stop(IOService *provider) override {
        if(!keyboardOnly){
            native_touch_set_sink(nullptr,nullptr);
            keys.set(DbyKeys::Off);
            if(keyboard)keyboard->terminate();
        }
        IOHIDDevice::stop(provider);
    }
    void free() override {OSSafeReleaseNULL(keyboard);OSSafeReleaseNULL(loop);IOHIDDevice::free();}
};
OSDefineMetaClassAndStructors(PipaMacHidInput, IOHIDDevice)
extern "C" IOService *native_hid_input_allocate(void){return new PipaMacHidInput;}
