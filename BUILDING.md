# Host tests · 本地测试

From the checkout root, use Python 3.10+ with assertions enabled. No pip dependencies, network, firmware or tablet are required. On Windows use `python` in place of `python3`.

```sh
python3 tests/run.py --python-only
CXX=g++ python3 tests/run.py
```

With Clang use `CXX=clang++`. On Windows PowerShell with Zig 0.14.1 on PATH:

```powershell
$env:CXX = "zig"
python tests/run.py
```

A full run should end with **3 Python suites and 12 C++ tests**. The runner builds into a temporary directory. Keep assertions enabled. The Python suites exercise rotation counters, stage durations and event pairing. The C++ cases cover six board/GPU models and six display tests. Additional driver tests in the tree are outside this runner and may need kernel fixtures.

Offline tests use synthetic inputs and copied source fragments. They cannot validate panel timing, MMIO access, thermal behavior or device boot. See [missing build inputs](PORTING.md).

中文说明：先用 Python 单独验证日志解析，再运行全部测试。编译器名称或路径通过 CXX 设置。断言不得关闭。测试不会连接平板。通过仅证明这些主机用例成立，整机编译和实测仍待完成。
