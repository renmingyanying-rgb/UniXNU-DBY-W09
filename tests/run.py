"""Host-only checks. No USB, network or tablet required."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
def run(*args):
    subprocess.run(args, cwd=root, check=True)

if __name__ == '__main__':
    if not __debug__ or os.environ.get('PYTHONOPTIMIZE'):
        sys.exit('Assertions must be enabled')
    for snippet, original in (
        ('tests/watch.inc', 'drivers/Adreno650/NativeAdrenoPublish.cpp'),
        ('tests/blank.inc', 'dby-gop/NativeLegacyDisplay.cpp'),
    ):
        part = (root / snippet).read_text(encoding='utf-8').strip()
        body = (root / original).read_text(encoding='utf-8')
        if not part or body.count(part) != 1:
            sys.exit(f'{snippet} differs from {original}')
    for name in ('rotgpu', 'stages', 'timeline'):
        run(sys.executable, '-B', f'tools/test_{name}.py')
    if '--python-only' in sys.argv:
        sys.exit(0)
    compiler = [os.environ.get('CXX', 'c++')]
    if Path(compiler[0]).stem == 'zig':
        compiler.append('c++')
    models = ['rotation', 'test-blank', 'test-watch', 'region', 'test-boost', 'lifecycle']
    cases = [root / 'tests' / (name + '.cpp') for name in models]
    cases += sorted((root / 'dby-gop/Test').glob('test_*.cpp'))
    with tempfile.TemporaryDirectory() as tmp:
        for case in cases:
            print('Checking', case.name, flush=True)
            exe = Path(tmp) / (case.stem + ('.exe' if os.name == 'nt' else ''))
            run(*compiler, '-std=c++17', '-O1', '-Ipackage', '-Idrivers/Adreno650', case, '-o', exe)
            run(exe)
    print(f'Passed 3 Python suites and {len(cases)} C++ tests')
