    // Called with a validated blank request on the display work loop.
    // Only the imported source is cleared. The mapped front page is untouched.
    __attribute__((noinline)) void dby39_blank(const OriginalLegacySwapRequest *request) {
        auto fail=[&](unsigned why,IOReturn rc) {
            unsigned zero=0;
            __atomic_fetch_add(dby39_blank_stats+3,1u,__ATOMIC_RELAXED);
            __atomic_compare_exchange_n(dby39_blank_stats+4,&zero,why,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
            __atomic_store_n(dby39_blank_stats+5,uint32_t(rc),__ATOMIC_RELEASE);
            native_legacy_transfer_observed(rc,request,0);
        };
        __atomic_fetch_add(dby39_blank_stats,1u,__ATOMIC_RELAXED);
        PE_Video v={};
        uint32_t w=0,h=0;getDisplayDimensions(&w,&h);
        constexpr uint64_t bytes=16384000;
        if((dby_orientation!=1 && dby_orientation!=2) || gpuBypass ||
           __atomic_load_n(dby35_guard+1,__ATOMIC_ACQUIRE)) {
            fail(1,kIOReturnNotPermitted);return;
        }
        if(w!=2560 || h!=1600 || dby_logical_video(&v) || v.v_width!=w || v.v_height!=h ||
           v.v_depth!=32 || v.v_rotate || v.v_rowBytes!=10240 || v.v_baseAddr!=bootMapping->getPhysicalAddress() ||
           !native_legacy_surface_bounds(w,h,v.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {
            fail(2,kIOReturnBadArgument);return;
        }
        if(snapshotPin.deferFallbackKickIfActive()) {
            __atomic_fetch_add(dby39_blank_stats+1,1u,__ATOMIC_RELAXED);return;
        }
        if(!native_legacy_prepare_scanout()){fail(3,kIOReturnNotReady);return;}
        if(!blank39) {
            blank39=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
                kIODirectionInOut|kIOMemoryKernelUserShared,bytes,4096);
            if(!blank39){fail(4,kIOReturnNoMemory);return;}
        }
        void *source=blank39->getBytesNoCopy();
        if(!source || blank39->getLength()!=bytes) {fail(5,kIOReturnIOError);return;}
        // The shared view is writable. Re-establish black before every offer.
        memset(source,0,bytes);
        flush_dcache64((addr64_t)source,(unsigned)bytes,false);
        directToBoot();
        noteScanTaken(request,&scanBlank);
        if(!native_legacy_gpu_offer(this,blank39,10240,w,h,NGP_BGRX8888)) {
            fail(6,kIOReturnNotReady);return;
        }
        shadowValid=false;gpuRequest=request;gpuTraceRequest=traceId(request);gpuLength=bytes;transferred=true;
        activeBlank39=true;
        native_legacy_swap_stage(1);
        __atomic_fetch_add(dby39_blank_stats+2,1u,__ATOMIC_RELAXED);
    }
