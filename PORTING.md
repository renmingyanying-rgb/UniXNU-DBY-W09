# Porting notes · 移植与复现

## What can be reproduced today

The host runner is self-contained. The board files are selected sources from the U39 experiment. A full boot image cannot be produced from this tree. The original build host is gone. Neither a complete SDK nor a verified, pinned upstream dependency graph has been recovered.

| Area | Available | Missing or uncertain |
| --- | --- | --- |
| Platform | Board probes and touch code | UEFI build tree, exact DTB/DTBO pairing, board configuration and generated platform headers |
| Kernel | Display and Adreno sources | XNU tree and build flags, IOKit headers, integration scripts, GMU/SMMU and several client helpers |
| User space | Two scanout headers plus two helper headers | Metal build environment and runtime, system volumes, matching Data state |
| Testing | Host checks, parser fixtures | Full hardware trace, independently reproduced boot and second-device validation |

Examples of external includes are `AdrenoPM4.h`, `NativeAdrenoMailboxBackoff.h`, `OriginalHidDeviceMacABI.h` and `QcomXnuUsbDebug/include/QcomXnuUsbDebug.h`. Some references use the original build layout. Empty firmware symbols in `NativeAdrenoFirmwareDefaults.cpp` do not provide GPU firmware.

## Source selection and patch review

The final working copies of NativeAdrenoSubmit.cpp, NativeAdrenoPublish.cpp and NativeAdrenoClientAllocator.h are used in drivers/Adreno650. The first two supersede earlier board copies. The allocator came from the U39 build selection. DbyCheck37.h and DbyKeysBounds38.h came from U37 and U38. The original host fixtures are retained separately from the hardware implementation.

The two patches are historical context. **Do not apply them to this checkout.** The GPU changes are already present. The performance patch also references GpuProbe.cpp outside this selection. To check the GPU delta without modifying files:

```sh
git apply --reverse --check --directory=drivers/Adreno650 patches/gpu.patch
```

## Next milestone

Inventory missing includes, identify each upstream commit with evidence, then reproduce one compiler invocation from a clean checkout. Record host OS, compiler, flags and exact input versions. Keep proprietary dependencies outside Git. Do not substitute empty stubs to report a successful build.

中文说明：当前可复现的是主机测试。完整系统还缺引导、内核、用户态和构建链。建议先完成依赖清单，再逐个恢复编译单元。两份补丁仅供比对，不能直接叠加。
