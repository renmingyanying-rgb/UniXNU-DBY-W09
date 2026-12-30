// SPDX-License-Identifier: BSD-2-Clause-Patent
// Actual firmware scanout transfer, not a compositor or hardware vblank ABI.
#pragma once
#include <stdint.h>
// Scanout format (NGPMode) and frame formats (NGPSwap.format). A half-float frame is RGBA 16F rows, converted to the scanout's BGRX by the
// client on the GPU: LINEAR holds linear light (encoded to sRGB on the way), ENCODED holds values already sRGB-encoded.
enum { NGP_BGRX8888=1,NGP_RGBA16F_LINEAR=2,NGP_RGBA16F_ENCODED=3,NGP_VERSION=1 };
struct NGPMode {uint32_t version,format;uint64_t width,height,stride,bytes;};
struct NGPPresent {uint64_t address,bytes;uint32_t width,height,stride,format;};
struct NGPTransfer {uint64_t sequence,bytes;};
// GPU hand-off (boot-arg fb-gpu=1): the display driver offers a finished frame instead of copying it. A privileged client waits for it
// (selector 2: the frame's pages are mapped read/write into the caller, at address), lets the GPU copy it into the scanout mapping (client
// memory type 1, writable) and then completes it (selector 3), which retires the swap. Nothing here copies pixels.
enum { NGP_METHOD_MODE=0,NGP_METHOD_PRESENT=1,NGP_METHOD_WAIT_SWAP=2,NGP_METHOD_COMPLETE_SWAP=3,NGP_MEMORY_SCANOUT_RW=1 };
struct NGPWait {uint64_t timeout_ms;};
struct NGPSwap {uint64_t sequence,address,bytes,stride;uint32_t width,height,format,reserved;};
struct NGPComplete {uint64_t sequence;uint32_t status,reserved;};
// V2 is negotiated by the exact WAIT_SWAP output length on the accelerated connection.
// Keep the V1 mapping identifier in swap.reserved. Never reinterpret it as rotation.
// V3 successful landscape completion only. Durations are observations in us, never scheduling inputs.
struct NGPStage33 { NGPComplete done; uint64_t prior,encode,commit,wait; };
static_assert(sizeof(NGPStage33)==48,"timed completion ABI");
struct NGPCheck37 { uint32_t same,bad,unstable,error; };
struct NGPStage37 { NGPStage33 timing; NGPCheck37 check; };
static_assert(sizeof(NGPStage37)==64,"sample completion ABI");
static inline bool ngpCheck37Valid(const NGPStage37 &s){
    const auto &v=s.check;
    const unsigned target=s.timing.done.reserved>>8;
    if((target!=34 && target!=35) || !s.timing.done.sequence || s.timing.done.sequence%31 || s.timing.done.status)return false;
    if(v.error)return v.error<=3 && !(v.same|v.bad|v.unstable);
    return uint64_t(v.same)+v.bad+v.unstable==96;
}
struct NGPKeys { uint32_t mode,usb; char panel[3][16]; };
struct NGPRotate { NGPSwap swap; uint32_t version,rot; NGPKeys keys; };
static_assert(sizeof(NGPRotate)==112,"V2 rotated wait");
static inline bool ngpValidRotate(const NGPRotate &j,uint64_t pw,uint64_t ph,uint64_t pitch){
    const NGPSwap &s=j.swap;
    return j.version==2 && (j.rot==1 || j.rot==2) && j.keys.mode<=5 && j.keys.usb<=3 &&
        s.sequence && s.format==NGP_BGRX8888 && s.address && !(s.address&3) &&
        s.width==ph && s.height==pw && pw>=960 && pw<=4096 && ph>=720 && ph<=4096 &&
        s.stride>=ph*4 && s.stride<=32768 && pitch>=pw*4 && pitch<=32768 &&
        !((pitch|s.stride)&3) && s.bytes>=s.stride*pw && s.bytes<=UINT64_MAX-s.address &&
        s.bytes<=UINT64_MAX-65535;
}

static_assert(sizeof(NGPWait)==8 && sizeof(NGPSwap)==48 && sizeof(NGPComplete)==16,"GOP hand-off ABI");
static_assert(sizeof(NGPMode)==40 && sizeof(NGPPresent)==32 && sizeof(NGPTransfer)==16,"GOP transfer ABI");
