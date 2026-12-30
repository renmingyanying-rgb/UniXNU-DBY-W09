# Diagnose the last good stage · 定位最后成功阶段

| Symptom | First comparison | Evidence to report |
| --- | --- | --- |
| No menu | Board revision, panel, prior firmware, device tree pairing | Last visible screen, build IDs and whether the panel lit |
| Menu but no userspace | Boot, payload and system-volume versions, Data state | Last successful mount stage and first error |
| Userspace but black screen | WindowServer launch and exit, display registration, surface requests | Crash type, first request, first completion and whether a pointer is visible |
| Desktop freezes | Submit ID, fence ID, retry epoch and latch sequence | One continuous interval with timestamps and any gaps |
| Wrong touch position | Orientation, edge coordinates and mapping | Expected and actual corner mapping |
| USB disconnect | Host reconnect time and last complete batch | Distinguish capture loss from a device reboot |

Test the parsers with synthetic input first. For a locally redacted UTF-8 capture use `python3 tools/rotgpu.py capture.txt` for U39 post-GPU counters, `python3 tools/stages.py capture.txt` for TILE completions, or `python3 tools/timeline.py capture.txt` for U31EV events. A reset, missing pair or incomplete window can invalidate averages. Never infer panel FPS from those counts.

中文说明：先说清是没菜单、只有鼠标、登录前黑屏还是进桌面后卡顿。分别记录进程、交换、硬件完成和实际屏幕。请勿上传设备完整转储、未脱敏日志或个人信息。
