# From boot to the panel · 启动到显示

Historical layout on the reference unit. Partition labels describe roles only. Physical indexes differ between devices.

```text
platform firmware + device tree
  -> F boot / UEFI menu
  -> preload payload (XNU, board support, startup metadata)
  -> system volume + persistent Data on userdata
  -> launchd -> WindowServer -> display request
  -> surface handoff -> rotation / scanout -> DPU latch -> panel
```

- [Touch controller](package/DbyTouch/) supplies panel coordinates. [Rotation](package/DbyRotation.h) maps them into logical space. [Keyboard](package/DbyKeys.h) and [pointer](package/DbyPointer.h) handle local input.
- [Legacy display](dby-gop/NativeLegacyDisplay.cpp) manages requests and page ownership. [Scan return](dby-gop/NativeScanReturn.h) and [snapshot pinning](dby-gop/NativeSnapshotPin.h) model when a buffer may be reused.
- [GPU submission](drivers/Adreno650/NativeAdrenoSubmit.cpp) tracks fences. [Publication](drivers/Adreno650/NativeAdrenoPublish.cpp) includes the watchdog. [Scanout client](metal/GpuScanoutClient.h) handles part of the user-space exchange.

用户空间启动、WindowServer 存活、GPU 完成、显示控制器锁存和面板实际亮屏是五个独立的验证点。请分别记录。交换计数无法直接换算为面板帧率。
