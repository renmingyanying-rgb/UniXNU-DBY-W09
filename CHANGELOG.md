# Milestones · 关键迭代

Historical observations from a single development unit unless noted. Names below identify experiments, not downloadable releases.

| Stage | Evidence and limitation |
| --- | --- |
| C–F | A stock-derived device tree enabled the UEFI menu. F became the later boot baseline. |
| K–N | Root-volume checks, persistent Data and early userspace startup were brought up in stages. |
| U17 | Pointer on a black screen. WindowServer reported SIGILL. |
| U18 | Desktop components and login appeared after a change to the graphics path. Touch still missing. |
| U19–U23 | Inverted touch Y corrected, keyboard login and landscape desktop observed. Sluggish interaction and USB failures persisted. |
| U29 | About 11.68 accepted swaps per second in one sample. This measures software events only. |
| U35–U37 | Page latching, address allocation and drag artifacts investigated. |
| U38 | One event pair was separated by about 22 seconds. Missing pairs invalidate aggregate timing in that interval. |
| U39 | Watchdog, queue waits, recovery handling, allocation and frequency changes. Final counters agreed at 1,918. No restart or redraw offer in that sample. CB4 still reported 0x400 and the strict check remained unresolved. Two USB drops were recorded. |

最后一次测试使用 F 引导和 U39 载荷。原机随后恢复鸿蒙。U39 没有证明卡顿已消失，也没有证明跨机型复现。
