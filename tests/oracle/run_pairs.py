"""Run from a clean Linux checkout with clang++ and Python 3.10+.
Use --check to validate the manifest without compiling or running native code.
"""
# SPDX-License-Identifier: GPL-2.0-or-later
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = Path.cwd()
PPC = ROOT / 'runtime' / 'ppc'
TEST = ROOT / 'tests' / 'oracle'
COMMON = ['-std=c++20','-O3','-ffp-contract=off','-fno-strict-aliasing','-I',str(PPC)]


def jobs():
    runtime = [PPC/'ppc_runtime.cpp']
    yield 'math', [TEST/'paired_math.cpp'], []
    yield 'loads', [TEST/'paired_loads.cpp',*runtime], []
    yield 'stores', [TEST/'paired_stores.cpp',*runtime], []
    yield 'memory', [TEST/'paired_memory.cpp',*runtime], []
    yield 'finite_loads', [TEST/'paired_loads.cpp',*runtime], ['-DS4_LOCAL_PAIRED_LOAD']
    yield 'wide_memory', [TEST/'paired_memory.cpp',*runtime], ['-DS4_LOCAL_STEP_MATH']
    pipeline = [HERE/'paired_pipeline.cpp',*runtime]
    yield 'pipeline', pipeline, ['-mavx2']
    yield 'dynamic', pipeline, ['-mavx2','-frounding-math']


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def validate():
    cases = list(jobs())
    require(len({name for name,_,_ in cases}) == len(cases) == 8, 'invalid matrix')
    for name, units, flags in cases:
        for path in units:
            require(path.is_file() and path.resolve() == path, f'bad source for {name}')
        require('-ffast-math' not in COMMON+flags, 'unsafe flags')
    for h in ('ppc.h','ppc_estimates.inc','paired_store.h','local_step_math.h'):
        require((PPC/h).is_file(), 'missing '+h)
    print('PASS source inventory for eight synthetic jobs (no execution)', flush=True)
    return cases


def main():
    require(sys.argv[1:] in ([],['--check']), 'expected --check or no options')
    cases = validate()
    if sys.argv[1:]:
        return
    require(platform.system()=='Linux' and platform.machine()=='x86_64','Linux x86-64 required')
    cc = shutil.which('clang++')
    require(cc, 'clang++ required')
    flags = [line.split(':',1)[1].split() for line in Path('/proc/cpuinfo').read_text().splitlines()
             if line.startswith('flags') and ':' in line]
    vector = bool(flags) and all('avx2' in group and 'avx' in group for group in flags)
    with tempfile.TemporaryDirectory(prefix='paired-') as tmp:
        env = dict(PATH=os.environ['PATH'],LC_ALL='C',HOME=tmp,TMPDIR=tmp)
        opts = dict(cwd=tmp,env=env,stdin=subprocess.DEVNULL,check=True,timeout=120)
        subprocess.run([cc,'--version'],**opts)
        for name, sources, extra in cases:
            if '-mavx2' in extra and not vector:
                raise SystemExit('AVX2 unavailable, vector tests incomplete')
            target = Path(tmp)/name
            print('Building',name,*COMMON,*extra,flush=True)
            subprocess.run([cc,*COMMON,*extra,*sources,'-o',target],**opts)
            subprocess.run([target],**opts)
    print('PASS eight synthetic jobs')


if __name__ == '__main__':
    main()
