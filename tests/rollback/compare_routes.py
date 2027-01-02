# SPDX-License-Identifier: GPL-3.0-or-later
"""Read four completed full_route.py directories in stock, trial, trial, stock order.

Example: python -B tests/rollback/compare_routes.py private/a1 private/b1 private/b2 private/a2

For the native x64 build_game.py profiles with return checks. Supply the
observed order. These records do not attest chronology, executable or image
digests, generation flags, the installation, or the independent route review.
Manual CMake settings can give the same build labels. Check provenance privately.
Only the straight rows and sweep reference points persist as hashes. Native
correction checks and continuous-trial timing are represented by receipts.
No title launch, files written, hardware claim, timing approval or score.
"""
import argparse
import json
from pathlib import Path
import re
import sys

import correction_cost as cost
import verify

ARMS = ("A1", "B1", "B2", "A2")
SUFFIX = "-mutex-pair-packed-transfer"
TRIAL = " local-mutex-pair local-packed-transfer"
FLAGS = " -O3 -ffp-contract=off -fno-strict-aliasing -march=x86-64-v3"
MODES = {"FULL": "", "VERIFY": " page-digests-verify", "CACHED": " page-digests-cached",
         "WATCH": " page-digests-watch", "WATCH_VERIFY": " page-digests-watch-verify"}
TIMES = ("samples", "p50", "p95", "p99", "max", "at_or_over_12")
FILES = ("result.json", "straight-0.txt", "straight-1.txt", "sweep.txt", "sweep.json")


class Invalid(Exception):
    """Only constant labels, bounded indices and validated frame numbers."""


def need(ok, why):
    if not ok:
        raise Invalid(why)


def strict(pairs):
    obj = dict(pairs)
    need(len(obj) == len(pairs), "duplicate JSON key")
    return obj


def read(path):
    return json.loads(path.read_text(encoding="utf8"), object_pairs_hook=strict)


def canonical(value):
    return json.dumps(value, sort_keys=True, allow_nan=False)


def check_trial(r):
    n, lo = r["confirmed"], r["first_confirmed"]
    need(type(n) is int and 0 < n <= 100000 and type(lo) is int and
         0 <= lo <= 100000000 - n - 6, "invalid frame range")
    expected = dict(scope="external-unverified", heap_index=False, archive_supplied=True,
                    task7_accepted=False, straight_processes=2, straight_rows_each=n+6,
                    last_confirmed=lo+n-1, depth=7, replayed_endpoints=n,
                    predicted_steps=n*7, differences=0)
    for key, value in expected.items():
        need(type(r[key]) is type(value) and r[key] == value, "invalid " + key)
    need(r.keys() == expected.keys() | {"confirmed", "first_confirmed", "changed_draws",
         "platform", "headless", "load_plus_seven_ms", "all_windows_under_12_ms"}, "invalid trial schema")
    need(type(r["changed_draws"]) is int and 0 < r["changed_draws"] <= n, "inert trial")
    need(type(r["platform"]) is str and r["platform"].strip(), "missing host")
    times = r["load_plus_seven_ms"]
    need(times.keys() == set(TIMES), "invalid timing fields")
    verify.validate_timings(times, n)
    need(r["all_windows_under_12_ms"] is (times["at_or_over_12"] == 0), "invalid timing status")
    return lo, lo+n+6


def check_rows(first, other, origin):
    need(len(first) == len(other), "different trace lengths")
    for a, b in zip(first, other):
        if a != b:
            field = next(k for k, x, y in zip(verify.FIELDS, a, b) if x != y)
            raise Invalid(f"{origin} mismatch at frame {int(a[0])} in {field}")


def route(folder, trial, base):
    r = read(folder / "result.json")
    lo, end = check_trial(r)
    if base:
        ref, inputs, keys = base
        need((lo, end) == (ref[0], ref[1]), "different frame range")
    meta, rows = verify.read_trace(folder / "straight-0.txt", lo, end, 0)
    need(meta == r["headless"] and meta["system_functions_missing"] == "0", "headless metadata mismatch")
    repeated, second = verify.read_trace(folder / "straight-1.txt", lo, end, 0)
    need(meta == repeated, "repeat metadata mismatch")
    check_rows(rows, second, "repeat")
    del second
    if base:
        check_rows(ref[2], rows, "cross-run")
    version = meta["revision"]
    revision = version.removesuffix(SUFFIX) if trial else version
    need(re.fullmatch("[0-9a-f]{40}", revision) and revision != "0"*40 and
         version == revision + (SUFFIX if trial else ""), "unexpected revision or arm")
    lines = (folder / "sweep.txt").read_text(encoding="ascii").splitlines()
    saved = read(folder / "sweep.json")
    windows = saved["by_start"]
    need(len(windows) == 6, "missing sweep windows")
    first = windows[0]["start"]
    stride = windows[4]["start"] - first
    need(type(first) is int and type(stride) is int and lo <= first and
         stride >= 23 and first+2*stride+8 <= end, "invalid sweep range")
    reference = ["s4 frame log 1", *(key+" "+meta[key] for key in verify.HEADERS),
                 " ".join(verify.FIELDS), *(" ".join(row) for row in rows), "complete"]
    try:
        summary = cost.analyze_sweep(lines, reference, first, 3, stride, 5, straight_reference=True)
    except ValueError as exc:
        m = re.fullmatch(r"different straight frame ([0-9]{1,8})", str(exc))
        if m:
            raise Invalid("sweep reference mismatch at frame " + m[1]) from None
        raise Invalid("invalid sweep") from None
    need(not summary["instrumented"] and not summary["partial"] and
         summary["samples"] == 60 and summary["compared_points"] == 480, "incomplete or profiled sweep")
    need(canonical(saved) == canonical(summary), "sweep summary mismatch")
    need(summary["revision_identified"] and not summary["cross_revision"] and
         summary["reference_kind"] == "straight-no-restores" and summary["revision"] == version and
         summary["build"] == meta["build"], "mixed sweep identity")
    mode = summary["mode"]
    tail = FLAGS + (TRIAL if trial else "") + MODES[mode] + " -DS4_CHECK_RETURNS"
    build = meta["build"]
    compiler = build.removesuffix(tail)
    need(build == compiler + tail and re.fullmatch(r"clang [0-9]+(?:\.[0-9]+)* config=Release", compiler),
         "unexpected build flags")
    identity = dict(revision=revision, compiler=compiler, host=r["platform"], mode=mode,
                    first=first, stride=stride, changed_draws=r["changed_draws"],
                    **{key: v for key, v in meta.items() if key not in ("revision", "build")})
    costs = [tuple(map(int, line.split()[1:])) for line in lines if line.startswith("cost ")]
    # The first four values bind start, port, trial and responsiveness.
    # Loaded/saved page and switch counts are work, never timing samples.
    work = [row[:4] + row[10:] for row in costs]
    if base:
        for key in identity:
            need(identity[key] == inputs[key], "different " + key)
        for a, b in zip(keys, work):
            if a != b:
                label = next(k for k, x, y in zip(("start", "port", "trial", "changed",
                             "loaded", "saved", "switches"), a, b) if x != y)
                raise Invalid(f"sweep mismatch at frame {a[0]} port {a[1]} trial {a[2]} in {label}")
    else:
        base = ((lo, end, rows), identity, work)
    return base, costs, {k: r["load_plus_seven_ms"][k] for k in TIMES}


def compare(folders, *, before_read=None):
    need(len(folders) == 4, "expected A1 B1 B2 A2")
    used, signatures = set(), set()
    base, sweeps, trials = None, [], []
    for arm, folder in zip(ARMS, folders):
        try:
            if before_read is not None:
                before_read(arm)
            for name in FILES:
                p = folder / name
                stat = p.stat()
                identity = (stat.st_dev, stat.st_ino)
                need(p.is_file() and not p.is_symlink() and identity not in used, "missing or reused evidence")
                limit = (16 if name.startswith("straight-") else 1) * 1024 * 1024
                need(0 < stat.st_size <= limit, "unexpected evidence size")
                used.add(identity)
            base, sweep, trial = route(folder, arm.startswith("B"), base)
            signature = tuple(r[4:10] for r in sweep)
            need(signature not in signatures, "repeated sweep timings")
            signatures.add(signature)
            sweeps.append(sweep)
            trials.append(trial)
        except Invalid as exc:
            raise Invalid(f"{arm} {exc}") from None
        except verify.Failed as exc:
            match = re.fullmatch(r"(?:bad or missing row at frame |frame sequence broke at |"
                                 r"expected one display swap at frame )([0-9]{1,8})", str(exc))
            detail = " at frame " + match[1] if match else ""
            raise Invalid(arm+" invalid straight trace or trial"+detail) from None
        except (OSError, ValueError, AttributeError, KeyError, TypeError, IndexError, OverflowError, RecursionError):
            raise Invalid(arm+" missing or malformed evidence") from None

    # Never pool percentiles of continuous trials. Only sweep samples are raw.
    _, inputs, work = base
    n = int(inputs["frames"]) - int(inputs["from"]) - 6
    result = dict(diagnostic_only=True, task7_accepted=False, supplied_order=list(ARMS),
                  confirmed_each=n, short_diagnostic=n < 10000, depth=7, straight_rows_each=n+6,
                  replayed_endpoints_each=n, changed_draws_each=inputs["changed_draws"],
                  sweep_compared_points_each=480,
                  responsive_by_port_each=[sum(row[3] for row in work if row[1] == s) for s in (1, 2)],
                  trial_endpoint_source="verifier counts only", provenance_verified=False,
                  trial_ms=dict(zip(ARMS, trials)))

    def paired(metric, port=None):
        def collect(rows):
            return [metric(r) for r in rows if port is None or (r[1] == port and r[3])]
        a = collect(sweeps[0] + sweeps[3])
        b = collect(sweeps[1] + sweeps[2])
        if not a:
            return None
        return dict(A=cost.ranked_ms(a), B=cost.ranked_ms(b),
                    A_faster=sum(x < y for x, y in zip(a, b)),
                    B_faster=sum(x > y for x, y in zip(a, b)),
                    ties=sum(x == y for x, y in zip(a, b)))

    def narrow(row):
        return row[4] + row[6]

    result["sweep_ms"] = dict(load_plus_seven=paired(narrow), restore=paired(lambda r: r[4]),
                              steps=paired(lambda r: r[6]), seven=paired(lambda r: r[8]),
                              full=paired(lambda r: r[9]),
                              responsive_load_plus_seven_by_port={str(p): paired(narrow, p) for p in (1, 2)})
    return result


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Invalid("expected four route directories in A1 B1 B2 A2 order")


def main(argv=None):
    parser = Parser(prog="compare_routes.py", description=__doc__, allow_abbrev=False)
    parser.add_argument("folders", type=Path, nargs=4, metavar="RUN")
    try:
        args = parser.parse_args(argv)
        result = compare(args.folders)
    except Invalid as exc:
        print(str(exc), file=sys.stderr)
        return 2
    print(json.dumps(result, indent=2, allow_nan=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
