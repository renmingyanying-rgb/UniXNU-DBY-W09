# UniXNU on Huawei MatePad 11 · DBY-W09

[简体中文](README_CN.md) · [Host checks](BUILDING.md) · [Device matrix](HARDWARE.md) · [Help wanted](ROADMAP.md)

An experimental macOS 27.3 port reached a visible desktop and touch login on **one 8 GiB MatePad 11 (2021)**. The original device has returned to HarmonyOS. This community repository preserves the U39 display, input and GPU work so contributors can study it and rebuild missing pieces.

**Source snapshot only.** There is no bootable release or complete system build here. A second device has yet to reproduce the desktop. Installation can erase the original OS data. Do not flash these files.

## Start without a tablet

Run from the repository root with Python 3.10+ and a C++17 compiler.

```sh
python3 tests/run.py --python-only
python3 tests/run.py
```

Try [the rotation test](tests/rotation.cpp) first. It checks both orientations, odd-sized tiles and padding without accessing hardware. [The log tools](tools/) include synthetic examples, so no personal captures are needed.

| Area | What was observed | Open question |
| --- | --- | --- |
| Boot and login | U18 showed desktop components and a login screen. U21 accepted touch keyboard login. | Which exact inputs reproduce this on another unit? |
| Display and GPU | U39 recorded 1,918 submissions, latches and retirements each in its final sample. | Panel FPS, full Metal acceleration and recovery under a real GPU stall remain unverified. |
| Interaction | Touch, landscape rotation and keyboard worked in earlier trials. | Stalls, stale frames and USB disconnects remain open. |
| Connectivity | No working Wi-Fi, Bluetooth or audio claim. | Contributors with reproducible observations are welcome. |

## Find the code

- [Display](dby-gop/) · [Adreno 650](drivers/Adreno650/) · [Metal handoff](metal/) · [Touch and board helpers](package/)
- [Architecture](ARCHITECTURE.md) · [Porting notes and missing inputs](PORTING.md) · [Historical deltas](patches/) · [Milestones](CHANGELOG.md)
- [Troubleshooting](TROUBLESHOOTING.md) · [Contributing](CONTRIBUTING.md) · [Licenses and credits](CREDITS.md)

Original development has stopped. Forks, small reviewed changes and new maintainers are welcome. Use [Issues](https://github.com/renmingyanying-rgb/UniXNU-DBY-W09/issues) for reproducible work and [Discussions](https://github.com/renmingyanying-rgb/UniXNU-DBY-W09/discussions) for questions. Independent research project, unaffiliated with Apple, Huawei or Qualcomm.
