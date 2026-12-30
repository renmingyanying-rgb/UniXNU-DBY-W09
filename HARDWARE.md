# Device matrix · 设备兼容性

| Device | Memory | Prior system | Evidence |
| --- | --- | --- | --- |
| DBY-W09 / SM8250 / Adreno 650 | 8 GiB / 128 GB nominal | HarmonyOS 4.3.0.196 (C00E100), modified boot | Touch login and desktop observed across U18–U23. U39 telemetry recorded. |
| DBY-W09, second report | 6 GiB reported | Unknown | Userspace reported. No confirmed visible desktop. Exact image pairing unknown. |

Reference panel: `lcd_kit_debussy_190_20d_10p9_qcom`. Device tree overlay index: 8. These are observations on one unit. No evidence establishes HarmonyOS 4.3 as a requirement.

**Compatibility reports** should include model, RAM, storage class, previous firmware build, panel model if known, overlay index, partition labels and sizes, build IDs and the last visible stage. Omit device serials, panel serials, unique IDs and account details.

中文版：同型号也可能有不同内存、面板及分区布局。对照时一次只改变一个条件。请勿照搬别人的物理分区号、内存范围或镜像。没有证据证明必须先安装鸿蒙 4.3。
