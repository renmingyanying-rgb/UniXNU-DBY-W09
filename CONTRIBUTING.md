# Contributing · 参与协作

1. Pick a [roadmap task](ROADMAP.md) and describe the smallest result you can verify in an issue.
2. Fork the repository, create a short-lived branch and keep each change focused. Preserve original copyright and license notices.
3. Run `python3 tests/run.py`. State exactly which checks passed, failed or were skipped. For a parser fix include a minimal synthetic regression fixture.
4. Submit a pull request linking the issue. Include host details, test commands and the remaining uncertainty. Keep source review, host simulation, compilation and hardware results separate.
5. Share only code and assets you have permission to contribute under the applicable directory license. Never upload system images, firmware dumps, keys, serial numbers, complete device logs or personal screenshots.

For device observations use the [matrix](HARDWARE.md). A second-device result is useful even if it only identifies the last successful stage. No one needs to flash a device to contribute. Use [Discussions](https://github.com/renmingyanying-rgb/UniXNU-DBY-W09/discussions) for design questions.

中文：先在 Issue 说明目标，再从 Fork 提交小范围修改。列明测试命令与未验证项。请保留原作者和许可，使用模拟数据编写回归测试。不要公开个人数据、未获授权的代码、固件或系统镜像。
