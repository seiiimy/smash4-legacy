# SPDX-License-Identifier: GPL-3.0-or-later
"""Hosted synthetic regression and timing comparison, no game content."""
from pathlib import Path
from statistics import median
import subprocess
import tempfile

repo = Path(__file__).resolve().parents[2]
flags = ['clang++', '-std=c++20', '-O3', '-ffp-contract=off', '-fno-strict-aliasing',
         '-Iruntime/ppc']
common = ['runtime/ppc/ppc_runtime.cpp', 'runtime/ppc/dispatch.cpp',
          'runtime/sched/scheduler.cpp', 'runtime/sched/sync.cpp',
          'runtime/state/save.cpp', 'runtime/platform/pages.cpp',
          'runtime/sched/fiber_switch.S']

def build(target, mode, *, rules=False, observe=False):
    extra = ['-DS4_TEST_MUTEX_PAIR'] if observe else []
    program = (['tests/sched/rules_test.cpp'] if rules else
               ['runtime/os/threads.cpp', 'tests/sched/mutex_pair.cpp'])
    subprocess.run([*flags, '-DS4_LOCAL_MUTEX_PAIR='+str(mode), *extra, *common,
                    *program, '-o', str(target)], check=True, cwd=repo)

def sample(binary):
    lines = subprocess.check_output([str(binary)], text=True, cwd=repo).splitlines()
    trace, measured = [], {}
    for row in lines:
        if not row.startswith('synthetic '):
            trace.append(row)
            continue
        parked, pairs, ns = map(int,row.split()[1:])
        if pairs != 131072 or ns <= 0 or parked in measured:
            raise ValueError('invalid timing row')
        measured[parked] = ns / pairs
    if sorted(measured) != [0,31] or len(trace) != 7 or not trace[-1].startswith('PASS '):
        raise ValueError('incomplete regression')
    return trace, measured

def main(folder):
    binaries = [folder/'base', folder/'pair']
    for mode, binary in enumerate(binaries):
        rules = folder/('rules'+str(mode))
        build(rules, mode, rules=True)
        subprocess.run([str(rules)],check=True,cwd=repo)
        build(binary,mode)
    check = folder/'instrumented'
    build(check,1,observe=True)
    expected,_ = sample(check)
    print('\n'.join(expected),flush=True)
    times = [{0:[],31:[]} for _ in binaries]
    for mode in [0,1,1,0]*3:
        trace, data = sample(binaries[mode])
        if trace != expected:
            raise ValueError(f'guest or scheduler state differs for arm {mode}')
        for parked, value in data.items():
            times[mode][parked].append(value)
    for parked in (0,31):
        old, new = [d[parked] for d in times]
        print(f'{parked} parked, ns per synthetic import pair')
        print('scalar',old,'paired',new)
        print('median ns',median(old),median(new),'ratio',median(new)/median(old))
    print('PASS synthetic comparison only. No title or release measurement.')

if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        main(Path(tmp))
