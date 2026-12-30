# 华为 MatePad 11 · DBY-W09 上的 UniXNU

[English](README.md) · [运行测试](BUILDING.md) · [设备兼容性](HARDWARE.md) · [参与开发](CONTRIBUTING.md)

项目曾在一台 **8 GiB 的 MatePad 11（2021）** 上进入 macOS 27.3 桌面，并通过触控键盘登录。原测试机已恢复鸿蒙，原作者停止主动开发，欢迎社区接手。

**这是 U39 研究源码选集。** 仓库没有可刷镜像，尚不能独立构建完整系统。第二台设备仍未复现桌面。移植可能覆盖原系统数据，请勿将仓库内文件直接刷入设备。

## 不用平板也能参与

在仓库根目录运行。第一条只需要 Python 3.10 以上版本，第二条还需要 C++17 编译器。

```sh
python3 tests/run.py --python-only
python3 tests/run.py
```

推荐从[旋转测试](tests/rotation.cpp)开始，看看横屏时如何转换触控坐标、处理图像边缘和行末填充。[日志分析工具](tools/)带有模拟样例，无需提交私人日志。

| 模块 | 已有证据 | 仍待验证 |
| --- | --- | --- |
| 启动和登录 | U18 出现桌面组件及登录框，U21 可用触控键盘登录 | 不同设备能否复现 |
| 显示和 GPU | U39 最后一组提交、锁存、回收计数各 1918 | 面板帧率、完整 Metal 加速、真实卡死后的恢复 |
| 交互 | 早期版本实测触控、横屏、键盘可用 | 卡顿、残影和 USB 断连 |
| 外设 | Wi-Fi、蓝牙、音频均未确认可用 | 需要独立测试证据 |

## 项目导航

- [显示](dby-gop/) · [Adreno 650](drivers/Adreno650/) · [Metal 交接](metal/) · [触控与板级代码](package/)
- [系统架构](ARCHITECTURE.md) · [移植与缺失依赖](PORTING.md) · [历史补丁](patches/) · [迭代记录](CHANGELOG.md)
- [故障定位](TROUBLESHOOTING.md) · [开发路线](ROADMAP.md) · [上游与许可](CREDITS.md)

遇到可复现的问题请提交 [Issue](https://github.com/renmingyanying-rgb/UniXNU-DBY-W09/issues)，技术讨论请到 [Discussions](https://github.com/renmingyanying-rgb/UniXNU-DBY-W09/discussions)。本项目由社区独立研究，与苹果、华为、高通没有隶属或官方合作关系。
