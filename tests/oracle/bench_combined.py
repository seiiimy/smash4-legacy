"""Synthetic guest throughput check for the combined paired transfer and arithmetic paths."""
# SPDX-License-Identifier: GPL-3.0-or-later
from pathlib import Path
from unittest.mock import patch
import os
import platform
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from test_adjacent_psq import ROOT, load, program, recomp, store
from test_paired_arithmetic import op


def guest(kind):
    # Two new pairs per iteration and two coefficients. The second and
    # third kernels also feed a result back through guest RAM every trip.
    words = [load(0,1), load(8,2), load(0,3,10), load(8,4,10)]
    if kind:
        words += [load(0,5,11), load(8,6,11)]
    chain = [
        [op(25,7,1,factor=3), op(25,8,2,factor=4),
         op(21,9,7,8), op(20,8,7,8)],
        [op(25,7,5,factor=4), op(25,8,6,factor=3),
         op(29,9,1,7,3), op(28,8,2,8,4)],
        [op(12,7,5,factor=3), op(13,8,6,factor=4),
         op(14,9,1,7,4), op(15,8,2,8,3), op(20,9,9,8)],
    ][kind]
    words += chain + [store(0,9,11), store(8,8,11)]
    # A separate page-straddling scalar descriptor. Both arms write in guest order.
    fields = [(52,9,0), (36,9,4), (44,11,8), (38,31,10), (54,8,12)]
    n = (0,2,5)[kind]
    words += [(opcode<<26)|(r<<21)|(12<<16)|offset for opcode,r,offset in fields[:n]]
    words += [0x39290010, 0x396b0010 if not kind else 0x60000000]  # advance input and optionally output
    words.append(0x42000000 | ((-4*len(words)) & 0xffff))  # bdnz to the first load
    return words, len(chain), n


def generate(kind, candidate):
    words, count, stores = guest(kind)
    # Match --widened-single --batch-reverse --inline-leaves --fold-countdowns.
    job = (0,0,1,True,False,True,False,False,False,True,True,candidate)
    with patch.object(recomp, "program", program(words)), patch.object(recomp, "out_dir", ROOT), \
            patch.object(recomp, "write_if_changed", return_value=True) as save:
        report = recomp._write_file(job,store_groups=candidate,inline_transfers=candidate)
        assert not report[2], report[2]
        text = save.call_args.args[1]
    loads = 6 if kind else 4
    prefix = "ppc::local_pair_" if candidate else "ppc::psq_"
    assert text.count(prefix+"load(") == loads
    assert text.count(prefix+"store(") == 2
    assert text.count("ppc::store_group(") == int(candidate and stores>0)
    if candidate:
        assert report[5]["store_runs"] == int(stores>0)
        assert report[5]["grouped_stores"] == stores
        assert report[5]["inline_transfers"] == loads+2
    assert text.count("ppc::backedge(c)") == text.count("--c.ctr") == 1
    assert "goto L_00000000" in text and "L_00000000:;" in text
    assert text.count("ppc::paired_math<") == (count if candidate else 0)
    assert report[5].get("paired_math",0) == (count if candidate else 0)
    if kind and not candidate:
        assert "wide_mac<" in text
    name = ("candidate" if candidate else "control") + str(kind)
    assert "f_00000000(" in text
    return name, text.replace("f_00000000",name)


def run(args):
    subprocess.run(args, check=True, stdin=subprocess.DEVNULL)


def main():
    if not __debug__ or sys.argv[1:] not in (["--check"], ["--run"]):
        raise SystemExit("use --check or --run with assertions enabled")
    units = [(arm,*generate(kind,arm)) for kind in range(3) for arm in (False,True)]
    print("PASS six synthetic translation units and three counted guest loops",flush=True)
    if sys.argv[1]=="--check":
        return
    if platform.system() not in ("Linux", "Windows") or platform.machine().lower() not in ("amd64", "x86_64"):
        raise SystemExit("timing requires Windows or Linux x86-64-v3")
    ppc = ROOT/"runtime/ppc"
    compiler = os.environ.get("CXX","clang++")
    flags = [compiler,"-std=c++20","-O3","-fno-lto","-ffp-contract=off","-fno-strict-aliasing",
             "-DS4_CHECK_RETURNS","-DS4_LOCAL_PACKED_TRANSFER=1","-march=x86-64-v3","-I",ppc]
    with tempfile.TemporaryDirectory() as temp:
        out = Path(temp)
        sources = [ppc/"ppc_runtime.cpp", HERE/"bench_combined.cpp"]
        for arm,name,text in units:
            path = out/(name+".cpp")
            path.write_text(text,encoding="ascii")
            sources.append(path)
        for strict in (False,True):
            objects=[]
            for path in sources:
                obj=out/(path.stem+".o")
                extra=[]
                if strict:
                    extra.append("-frounding-math")
                run([*flags,*extra,"-c",path,"-o",obj])
                objects.append(obj)
            exe=out/("combined.exe" if os.name=="nt" else "combined")
            run([compiler,"-fno-lto",*objects,"-o",exe])
            run([exe, *(["--strict"] if strict else ["--bench"])])


if __name__ == "__main__":
    main()
