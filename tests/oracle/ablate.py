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


def generate(kind, mask):
    candidate = bool(mask & 1)
    words, count, stores = guest(kind)
    # Match --widened-single --batch-reverse --inline-leaves --fold-countdowns.
    job = (0,0,1,True,False,True,False,False,False,True,True,candidate)
    with patch.object(recomp, "program", program(words)), patch.object(recomp, "out_dir", ROOT), \
            patch.object(recomp, "write_if_changed", return_value=True) as save:
        report = recomp._write_file(job,store_groups=bool(mask&4),inline_transfers=bool(mask&2))
        assert not report[2], report[2]
        text = save.call_args.args[1]
    name = "test%d_%d"%(mask,kind)
    return name, text.replace("f_00000000",name)


def run(args):
    subprocess.run(args, check=True, stdin=subprocess.DEVNULL)



def main():
    compiler=os.getenv("CXX","clang++")
    ppc = ROOT/"runtime/ppc"
    flags = [compiler,"-std=c++20","-O3","-fno-lto","-ffp-contract=off","-fno-strict-aliasing",
             "-DS4_CHECK_RETURNS","-DS4_LOCAL_PACKED_TRANSFER=1","-march=x86-64-v3","-I",ppc]
    with tempfile.TemporaryDirectory() as temp:
        out=Path(temp)
        def build(p):
            obj=out/(p.stem+".o")
            run([*flags,"-c",p,"-o",obj])
            return obj
        rt=build(ppc/"ppc_runtime.cpp")
        for mask in range(8):
            source=""
            for k in range(3):
                _,unit=generate(k,mask)
                source+=unit.replace("wide_mac","wide_mac"+str(k)).replace("exceptional_mac","exceptional_mac"+str(k))
            p=out/("unit%d.cpp"%mask)
            p.write_text(source,encoding="ascii")
            obj=build(p)
            if not mask:
                control=obj
                continue
            main=(HERE/"bench_combined.cpp").read_text()
            for k in range(3):
                main=main.replace("candidate"+str(k),"test%d_%d"%(mask,k)).replace("control"+str(k),"test0_%d"%k)
            q=out/"main.cpp"
            q.write_text(main,encoding="ascii")
            exe=out/("ab.exe" if os.name=="nt" else "ab")
            run([compiler,"-fno-lto",rt,control,obj,build(q),"-o",exe])
            print("Mask",mask,flush=True)
            run([exe,"--bench"])

main()
