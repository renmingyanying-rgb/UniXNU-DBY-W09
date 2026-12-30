# Attribution and licensing · 上游与许可

This independent DBY-W09 research snapshot builds on the work of the [UniXNU project](https://github.com/UniXNU/UniXNU), [WQSQW's DBY-W09 board support](https://github.com/WQSQW/UniXNU-dby_w09), [UEFI work](https://github.com/WQSQW/uefi-dby_w09), ArmVirtPlatform, NativeAdreno and NativeMetal contributors. Links identify related work. They do not pin the original build revisions or imply endorsement.

| Files | Applicable notices |
| --- | --- |
| Board helpers, original project documentation, tooling and new tests unless otherwise marked | [BSD-2-Clause-Patent](LICENSE) |
| dby-gop and tests/blank.inc | [ArmVirtPlatform BSD-2-Clause-Patent](dby-gop/LICENSE) |
| drivers/Adreno650, patches/gpu.patch, tests/watch.inc, tests/extracted-stall.inc and the associated GPU model code in tests/test-watch.cpp and tests/region.cpp | [NativeAdreno MIT](drivers/Adreno650/LICENSE) |
| metal | [NativeMetal MIT](metal/LICENSE) |
| package/DbyGlyphs.h, DejaVu Sans Mono Bold bitmap subset | [Font notices](package/U21-font-license.txt) · [DejaVu 2.37](https://github.com/dejavu-fonts/dejavu-fonts/blob/version_2_37/LICENSE) |

Keep file-specific notices and those for the original code when using excerpts or patches. No rights to Apple system software, third-party firmware or trademarks are granted here. If attribution is incomplete, please identify the file and original source in an issue.

请保留各组件原有许可、署名与字体声明。补丁及测试中引用原代码的部分沿用对应上游条款。
