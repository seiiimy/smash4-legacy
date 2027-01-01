"""Run from the public repository root. --check never invokes a compiler.
Use --run only on an isolated Linux x86-64 host. No title inputs or timing.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
from dataclasses import dataclass
import os
from pathlib import Path
import platform
import re
import shutil
from statistics import median
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path.cwd()
HERE = Path(__file__).resolve().parent
sys.path.insert(0,str(ROOT / "tests/oracle"))
from test_paired_products import enabled, group, program, unit

PROFILES = ("grid", "grid-NI", "one-of-six-off-grid", "all-off-grid")
STEPS, CHANNELS, ROUNDS = 131072, 6, 9
GROUPS = STEPS * CHANNELS
FLAGS = ["-std=c++20", "-O3", "-march=x86-64", "-ffp-contract=off",
         "-fno-fast-math", "-fno-strict-aliasing", "-fno-lto"]


def require(ok, why):
    if not ok:
        raise ValueError(why)


def sources():
    # Six independent recurrences. Both products stay visible, and each
    # sum feeds its own next step. The last two weights are shared.
    words = []
    for i in range(CHANNELS):
        words.extend(group(d=6+i, a=i, k=24+i, e=12+i, b=18+i, j=30+i%2,
                           total=i, reverse=bool(i%2)))
    guest = program(words)
    stock, a = unit(guest,False)
    packed, b = enabled(guest)
    require(len(a)==5 and b[5]["paired_products"]==CHANNELS, "wrong emitter choice")
    require("paired_products" not in stock and packed.count("try_paired_products<")==CHANNELS,
            "missing specialization")
    require(packed.count("try_paired_products<true>")==CHANNELS//2, "operand order")
    for i in range(CHANNELS):
        require(f"(c, {6+i}, {12+i}, {i}, {i}, {24+i}, {18+i}, {30+i%2})" in packed, "operand")
    def operations(text):
        return [line.strip() for line in text.splitlines() if "ppc::fs(" in line]
    require(operations(stock)==operations(packed) and len(operations(stock))==3*CHANNELS,
            "stock and fallback differ")
    require(stock.count("f_00000000(")==packed.count("f_00000000(")==2, "unit shape")
    return stock.replace("f_00000000(","stock("), packed.replace("f_00000000(","packed(")


@dataclass
class Report:
    avx: bool
    states: list
    rows: list


def expected_hits(p, vector):
    return ([GROUPS,GROUPS,GROUPS-STEPS,0][p] if vector else 0)


def parse(text, vector, counted):
    lines = iter(text.splitlines())
    def take(pattern):
        match = re.fullmatch(pattern,next(lines,""))
        require(match is not None,"missing or malformed measurement")
        return match.groups()
    avx = bool(int(take(r"avx ([01])")[0]))
    require(avx or not vector, "unsupported vector executable")
    states, rows = [], []
    for p in range(len(PROFILES)):
        states.append(take(fr"state {p} ([0-9a-f]{{16}})")[0])
        if counted:
            counts = tuple(map(int,take(fr"counts {p} (\d+) (\d+)")))
            hits = expected_hits(p,vector)
            require(counts==(hits,GROUPS-hits),"dispatch coverage")
        else:
            row = []
            for i in range(1,ROUNDS+1):
                ns = tuple(map(int,take(fr"abba {p} {i} (\d+) (\d+) (\d+) (\d+)")))
                require(min(ns)>0,"nonpositive observation")
                row.append(ns)
            rows.append(row)
    require(next(lines,None) is None,"extra measurements")
    return Report(avx,states,rows)


def stats(row):
    a = [v/GROUPS for t in row for v in (t[0],t[3])]
    b = [v/GROUPS for t in row for v in (t[1],t[2])]
    ratios = [(y+z)/(x+w) for x,y,z,w in row]
    return (median(a),median(b),median(ratios),min(ratios),max(ratios),
            median(y/x for x,y,z,w in row),median(z/w for x,y,z,w in row),
            sum(r<1 for r in ratios))


def check():
    sources()
    require((HERE/"bench_paired_products.cpp").is_file(),"missing harness")
    # Deliberately different order effects and a slow block. Exercise the
    # ratio of sums and both chronological directions independently.
    require(stats([(100,50,30,100),(100,50,30,100),(100,200,40,100)])[2:] ==
            (.4,.4,1.2,.5,.3,2),"paired summary")
    for vector in (False,True):
        for counted in (False,True):
            lines = [f"avx {int(vector)}"]
            for p in range(4):
                lines.append(f"state {p} {p:016x}")
                if counted:
                    hits = expected_hits(p,vector)
                    lines.append(f"counts {p} {hits} {GROUPS-hits}")
                else:
                    lines.extend(f"abba {p} {i} 200 100 120 240" for i in range(1,ROUNDS+1))
            text = "\n".join(lines)
            data = parse(text,vector,counted)
            if not counted:
                require(stats(data.rows[0])[2:]==(.5,.5,.5,.5,.5,ROUNDS),"ratio ordering")
            damaged = lines.copy()
            damaged[2] = "counts 0 0 0" if counted else "abba 0 1 0 1 1 1"
            for bad in (text+"\nextra", "\n".join(lines[:-1]), "\n".join(damaged),
                        text.replace("state 2","state 3")):
                try:
                    parse(bad,vector,counted)
                except ValueError:
                    continue
                raise ValueError("accepted damaged measurement")
    print("PASS synthetic emitter shape, dispatch parser and ABBA arithmetic",flush=True)


def run():
    require(sys.platform.startswith("linux") and platform.machine()=="x86_64","Linux x86-64 required")
    cc = shutil.which(os.environ.get("CXX","clang++"))
    require(cc,"Clang C++20 required")
    with TemporaryDirectory(prefix="paired-bench-") as td:
        work = Path(td)
        options = dict(cwd=work,env=dict(PATH=os.environ["PATH"],TMPDIR=td,HOME=td,LC_ALL="C"),
                       check=True,timeout=180,stdin=subprocess.DEVNULL)
        version = subprocess.run([cc,"--version"],capture_output=True,text=True,**options).stdout
        require("clang" in version.lower(),"Clang required")
        print(version.splitlines()[0],*FLAGS,flush=True)
        paths = [work/"stock.cpp",work/"packed.cpp"]
        for path, text in zip(paths,sources()):
            path.write_text(text)
        def build(vector, counted):
            architecture = "-mavx" if vector else "-mno-avx"
            exe = work / ("vec" if vector else "base")
            if counted:
                exe = exe.with_suffix(".count")
            extra = ["-DS4_COUNT_PAIRED_PRODUCTS"] if counted else []
            print("Building",architecture,"counted" if counted else "timed",flush=True)
            subprocess.run([cc,*FLAGS,architecture,*extra,"-I",ROOT/"runtime/ppc",*paths,
                            HERE/"bench_paired_products.cpp","-o",exe],**options)
            result = subprocess.run([exe],stdout=subprocess.PIPE,text=True,**options)
            print(result.stdout,end="",flush=True)
            return parse(result.stdout,vector,counted)
        reference = None
        for vector in (False,True):
            if vector and not reference.avx:
                print("AVX unavailable. Only the non-vector fallback was measured.")
                return
            counts = build(vector,True)
            timed = build(vector,False)
            if reference is None:
                reference = counts
            require(counts.states==timed.states==reference.states and
                    counts.avx==timed.avx==reference.avx,"build mismatch")
            print("Synthetic only. A stock, B opt-in. ns/group includes input staging and call cost.")
            print("target profile fast/step A B median-B/A min max AB BA faster-blocks")
            for p,row in enumerate(timed.rows):
                values = stats(row)
                print("AVX" if vector else "baseline", PROFILES[p],expected_hits(p,vector)//STEPS,
                      *(f"{x:.4f}" for x in values[:-1]), f"{values[-1]}/{ROUNDS}",flush=True)


if __name__ == "__main__":
    if sys.argv[1:] not in (["--check"],["--run"]):
        raise SystemExit("choose --check (Python only) or --run (hosted Linux native)")
    check()
    if sys.argv[1] == "--run":
        run()
