# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the scheduler fixture or check a synthetic headless --script run."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

def rows(data):
    assert b'WAIT unmatched' not in data
    for line in data.decode(errors='replace').splitlines():
        if not line.startswith('WAIT '):
            continue
        _, what, *words = line.split()
        r = dict(w.split('=', 1) for w in words)
        if 'ticks' in r:
            assert int(r['ticks']) == int(r['now']) - int(r['start']) >= 0
            name, line_no = r['site'].split(':')
            assert name.endswith('.cpp') and '/' not in name and '\\\\' not in name and int(line_no) > 0
        yield what, r

def scheduler(folder):
    from check_mutex_pair import common, flags, repo
    exe = folder / 'wait-test'
    subprocess.run([*flags, '-DS4_TRACE_WAITS', *common, 'tests/sched/wait_trace.cpp',
                    '-o', str(exe)], cwd=repo, check=True)
    data = subprocess.check_output([str(exe)])
    events = [(w, r) for w, r in rows(data) if r.get('thread') == '10010000']
    assert [(w, int(r['frame']), int(r['ticks'])) for w, r in events] == [
        ('pending', 1, 20), ('wake', 2, 30), ('start', 2, 0), ('timeout', 2, 7),
        ('start', 2, 0), ('pending', 2, 5), ('cancel', 3, 13)], events
    pending, wake, _, timeout, _, _, cancel = (r for _, r in events)
    assert pending['id'] == wake['id'] and pending['first'] == '0'
    assert wake['owner'] == wake['actor'] == cancel['actor'] == '10010800'
    assert timeout['actor'] == timeout['owner'] == cancel['owner'] == '00000000'
    assert len({r['site'] for _, r in events}) == 3
    print('PASS scheduler hash, three sites on one key, ownership, wake, timeout, cancellation and window edges')

def fixture(folder, root, stock):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'rollback'))
    import verify
    script = folder / 'fixture.txt'
    script.write_text(verify.fixture_script(80), encoding='ascii')
    def run(name, windows, *args, code=0):
        log = folder / (name + '.log')
        env = dict(os.environ)
        env.pop('S4_WAIT_WINDOWS', None)
        if windows is not None:
            env['S4_WAIT_WINDOWS'] = windows
        exe = root / 'build/game' / ('headless.exe' if os.name == 'nt' else 'headless')
        result = subprocess.run([exe, '--image', root/'generated/image.bin', '--script', script,
                                 '--log', log, '--frames', '80', '--from', '32', '--time', '0', *args],
                                env=env, capture_output=True)
        assert result.returncode == code, (result.returncode, result.stderr[-500:])
        return log.read_bytes() if not code else b'', result.stderr
    ranges = '1-2,43-45'
    if stock:
        assert b'S4_TRACE_WAITS' in run('unsupported', ranges, code=2)[1]
        print('PASS stock rejects unsupported tracing')
        return
    for bad in ('4-3', '80-80', '4-7,7-8', '1-2,', '10'):
        assert b'S4_WAIT_WINDOWS' in run('invalid', bad, code=2)[1]
    assert b'S4_WAIT_WINDOWS' in run('restore', ranges, '--check-restore', '8', code=2)[1]
    control, quiet = run('control', None)
    trial, data = run('trial', ranges)
    assert control == trial and b'WAIT ' not in quiet
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
    from wait_summary import summarize
    summary = summarize(data.decode('ascii', 'replace').splitlines(keepends=True), ranges)
    assert '5 selected frames' in summary
    events = list(rows(data))
    assert events[-1] == ('complete', {'frames': '80', 'rows': str(len(events)-1)})
    for tag, boundary in events:
        if tag == 'boundary':
            assert int(boundary['waiting']) == sum(
                w == 'pending' and r['frame'] == boundary['frame'] for w, r in events)
    for tag in ('display', 'boundary'):
        assert [int(r['frame']) for w, r in events if w == tag] == [1, 2, 43, 44, 45]
    assert any(w == 'display' and int(r['asked']) for w, r in events)
    assert any(w == 'wake' and r['actor'] not in ('00000000', r['thread']) for w, r in events)
    assert any(w == 'timeout' for w, r in events)
    assert any(w == 'pending' and int(r['first']) < int(r['frame']) for w, r in events) or any(
        w == 'wake' and int(r['first']) < int(r['frame']) for w, r in events)
    print('PASS identical two-player logs, distinct wake actors, timeout, display counters, invalid ranges and restore rejection')

if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as temp:
        if len(sys.argv) == 1:
            scheduler(Path(temp))
        else:
            fixture(Path(temp), Path(sys.argv[1]), '--stock' in sys.argv[2:])
