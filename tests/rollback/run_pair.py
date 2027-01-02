# SPDX-License-Identifier: GPL-3.0-or-later
"""Plan one private full_route comparison in control, trial, trial, control order.

Use separate clean build_game.py --player --full-route-build and
--simulation-trial folders below private/. Supply the same reviewed image,
script and full game as for full_route.py. Review the plan before --run.
All game processes are headless and run one at a time. Run only on an idle
machine. Detailed results stay local. Neither mode awards timing credit.
"""
import argparse
import json
from pathlib import Path
import subprocess
import sys

import compare_routes as analysis
import full_route as route
from tools import build_game


def local(path):
    p = Path(path)
    if p.anchor or ".." in p.parts or p.parts[:1] != ("private",):
        raise analysis.Invalid("expected a relative private folder")
    root = route.ROOT / "private"
    target = route.ROOT / p
    if target.resolve() != target or root not in target.parents:
        raise analysis.Invalid("use separate local folders without links")
    return target


def generation(folder, trial):
    report = folder / "generated/report.json"
    if report.is_symlink() or not report.is_file():
        raise analysis.Invalid("missing generation report")
    facts = analysis.read(report)
    if not isinstance(facts, dict) or not build_game.generation_matches(facts, trial):
        raise analysis.Invalid("regenerate the stock and trial programs with the same source")


def fingerprints(pair, review):
    paths = [route.ROOT / review]
    for root in pair:
        paths.append(root / "generated/report.json")
        for name in ("headless", "rollback_trial", "correction_cost"):
            paths.append(root / "build/game" / (name + build_game.EXE))
    if any(p.resolve() != p or not p.is_file() for p in paths):
        raise analysis.Invalid("missing or redirected runner or input")
    return tuple(route.digest(p) for p in paths)


def execute(args):
    pair = local(args.control), local(args.trial)
    parent = local(args.out)
    if pair[0].samefile(pair[1]) or parent.exists() or parent.is_symlink():
        raise analysis.Invalid("need separate builds and a fresh output directory")
    jobs, plans = {}, []
    for name in analysis.ARMS:
        b = name.startswith("B")
        source = Path(args.trial if b else args.control)
        job = argparse.Namespace(game=args.game, script=args.script, review=args.review,
                                 image=source/"generated/image.bin", bin_dir=source/"build/game",
                                 diagnostic=args.diagnostic, out=Path(args.out)/name)
        # Both plans must pass the unmodified private title and input review
        # before the first launch, including the image digest for each build.
        plan = route.plan(job)
        generation(pair[int(b)], b)
        plans.append((plan["first_confirmed"], plan["frames"], plan["short_diagnostic"]))
        jobs[name] = job
    if len(set(plans)) != 1:
        raise analysis.Invalid("review changed between plans")
    first, frames, short = plans[0]
    expected = fingerprints(pair, args.review)
    if not args.run:
        return dict(order=list(analysis.ARMS), first=first, confirmed_each=frames,
                    short_diagnostic=short, commands_per_run=["verify", "match-sweep", "straight-reference"],
                    launched=False, task7_accepted=False)

    def launch(arm):
        # Never execute saved commands. full_route rechecks the reviewed inputs,
        # reconstructs the arguments and requires fresh evidence on each invocation.
        if fingerprints(pair, args.review) != expected:
            raise analysis.Invalid("runner, review or generation changed")
        try:
            route.execute(jobs[arm])
        except subprocess.SubprocessError:
            raise analysis.Invalid("runner failed, inspect private evidence") from None
        if fingerprints(pair, args.review) != expected:
            raise analysis.Invalid("runner, review or generation changed")

    parent.mkdir(parents=True, exist_ok=False)
    result = analysis.compare([parent / a for a in analysis.ARMS], before_read=launch)
    if result["confirmed_each"] != frames:
        raise analysis.Invalid("run differs from reviewed frame count")
    result.update(launched=True, generation_profiles_checked=True, stable_runner_files=True)
    return result


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise analysis.Invalid("invalid comparison arguments, see --help")


def main(argv=None):
    parser = Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                    allow_abbrev=False, prog="run_pair.py")
    for key in ("game", "script", "review", "control", "trial", "out"):
        parser.add_argument("--" + key, required=True)
    parser.add_argument("--diagnostic", action="store_true", help="permit a shorter reviewed route")
    parser.add_argument("--run", action="store_true", help="run both trusted builds serially")
    try:
        result = execute(parser.parse_args(argv))
    except analysis.Invalid as exc:
        print(str(exc), file=sys.stderr)
        return 2
    except (OSError, ValueError, RuntimeError, KeyError, TypeError, IndexError,
            OverflowError, AttributeError, route.verify.Failed):
        print("Check the private builds, review, inputs and output directory.", file=sys.stderr)
        return 2
    print(json.dumps(result, indent=2, allow_nan=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
