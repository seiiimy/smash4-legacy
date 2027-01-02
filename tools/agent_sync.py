"""One public progress snapshot for a Smash 4 Legacy contributor. Python 3.12.

python tools/agent_sync.py --role hero
python tools/agent_sync.py --role t26 --from-file snapshot.json --format json

Without --role, check S4_ROLE, git config smash.role, branch prefix and fork origin.
Use --off or --on for this clone. S4_SYNC=off blocks network regardless of local settings.
This helper never runs commands or prints arbitrary text from a snapshot.
Titles, labels and refs are hints for classification only. Open the public
links to review the actual diff before assuming ownership or integration.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
from datetime import datetime, timezone
from http.client import HTTPException
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import urllib.request

URL = "https://smash4-legacy.pages.dev/api/progress"
REPO = "https://github.com/seiiimy/smash4-legacy"
PULLS = "https://api.github.com/repos/seiiimy/smash4-legacy/pulls?state=all&sort=updated&per_page=50"
LIMIT = 4_000_000
ROLES = {
    "hero": ("Gameplay, rollback, networking, host devices and release",
             "Bind fighter actions, contacts and damage to each seat. Profile all seven correction steps separately, starting with slots 8, 25 and 18. Own seeded stage restore, replay and compatibility in modes.",
             "Integrate Seimy’s surfaces, presentation models and mode evidence. Cover remaining work outside her queue."),
    "seimy": ("Graphics, presentation outside the outfit binding, and T26 mode checks",
              "Verify the separate Vanilla player on #231. Trace the guest waits and baseline color variation around 9095 in #235. Check uninterrupted opening playback after #220 and both practice seats after #219. See docs/agents/SEIMY.md.",
              "Use Hero’s restore and replay interfaces. Link both branches and report the first differing frame. Hero owns rollback, launcher and host integration."),
    "peace": ("Installed outfit recovery and roster consistency",
              "For costume-selection and te-outfits, test same-slot swaps, team metadata, the per-seat settings snapshot and recovery after repair. Check outfit_binding.h and host_files.h against roster.py. After #238, disconnect and rejoin during replay retry. Count saves, results and rotations with results shown and skipped. Include all 16 stock slots in #233.",
              "Flag any overlapping branch or unpublished changes before edits."),
    "t26": ("Mode and validation handoff to Seimy",
            "Link existing work and any second platform results for Seimy. Hold new implementation until explicitly reassigned.",
            "Preserve original authorship. Flag any overlapping branch or unpublished changes."),
}
# Original score groups stay intact. These are work assignments, never
# evidence of completion, attendance, acceptance or PR authorship.
TRANSFERRED = {
    "peace": ("menu-style menu-navigation code-menu portrait-art costume-selection "
              "te-access te-outfits content-audit").split(),
    "t26": ("vanilla-direct legacy-direct legal-stages stage-collision stage-camera "
            "stage-blast-zones te-stages te-friendlies te-training te-replays platform-regression").split(),
}
AUTHORS = {"hero88go": "hero", "seiiimy": "seimy", "gurekamdhillon": "peace"}
# Only these fixed strings can appear as topic names in shared output.
TOPICS = {
    "host": ("hero", r"host|window|xinput|wasapi|devices?|controllers?|audio"),
    "rollback": ("hero", r"rollback|rewind|netcode|subframe|direct connect|online"),
    "gameplay": ("hero", r"gameplay|movement|combat|landing|physics"),
    "tracker": ("hero", r"tracker|relay"),
    "graphics": ("seimy", r"vulkan|renderer|shader|gpu|gx2|swapchain|true color|pacing"),
    "menus": ("seimy", r"menus?|outfits?|costumes?|portraits?|accessibility|remapping|settings|player options"),
    "modes": ("hero", r"modes?|replays?|stage restore|cross process|deterministic restore"),
    "mode controls": ("seimy", r"practice|training|friendlies|stage select(?:ion)?|stage controls"),
    "mode checks": ("seimy", r"legal stages?|stage collision|stage camera|blast zones?|platform regression|vanilla direct|legacy direct"),
}
TEMPLATE = ("[ROLE] Deliverable | PR and base/head SHA | owned paths | dependency or overlap | "
            "tests and counts | synthetic vs live | blockers | next action and owner")


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def git(*args):
    try:
        result = subprocess.run(["git", *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL, timeout=3, check=True)
        return result.stdout.decode("utf-8", "replace").strip().lower()
    except (OSError, subprocess.SubprocessError):
        return ""


def detect_role(explicit):
    selected = explicit or os.getenv("S4_ROLE") or git("config", "--get", "smash.role")
    if selected:
        return (selected.strip().lower(), "explicit") if selected.strip().lower() in ROLES else ("shared", "invalid role")
    branch = git("symbolic-ref", "--quiet", "--short", "HEAD")
    for role in ROLES:
        if branch.startswith((role + "/", "[" + role + "]")):
            return role, "tentative branch" if role == "t26" else "branch"
    origin = git("config", "--get", "remote.origin.url")
    match = re.fullmatch(r"(?:https://github\.com/|git@github\.com:|ssh://git@github\.com/)([\w-]+)/smash4-legacy(?:\.git)?/?", origin)
    if match and match[1] in AUTHORS and match[1] != "seiiimy":  # Anyone may clone the upstream repo.
        return AUTHORS[match[1]], "fork origin"
    return "shared", "unassigned"


def set_sync(setting):
    try:
        subprocess.run(["git", "config", "--local", "smash.sync", setting], check=True, timeout=3,
                       stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.SubprocessError):
        print("Cannot update local smash.sync. Run inside a writable repository.", file=sys.stderr)
        return 1
    print("Local smash.sync is " + setting + ".")
    if setting == "on" and os.getenv("S4_SYNC", "").strip().lower() == "off":
        print("S4_SYNC=off still disables network sync.")
    return 0


def read_json(source):
    with source:
        data = source.read(LIMIT + 1)
    if len(data) > LIMIT:
        raise ValueError()
    return json.loads(data)


def snapshot(doc):
    if not isinstance(doc, dict) or not all(isinstance(doc.get(k), list) for k in ("pulls", "commits")):
        raise ValueError()
    return doc


def github_pulls(items, cached):
    if not isinstance(items, list):
        raise ValueError()
    areas = {(p["id"], p["head"]): p.get("areas") for p in cached
             if isinstance(p, dict) and type(p.get("id")) is int and revision(p.get("head"))}
    pulls = []
    for p in items:
        if not isinstance(p, dict) or type(p.get("number")) is not int or not stamp(p.get("updated_at")):
            raise ValueError()
        head = p["head"] if isinstance(p.get("head"), dict) else {}
        user = p["user"] if isinstance(p.get("user"), dict) else {}
        sha = head.get("sha") if revision(head.get("sha")) else None
        pulls.append(dict(pr=True, id=p["number"], date=p["updated_at"], created=p.get("created_at"),
                          mergedAt=p.get("merged_at"), merged=bool(stamp(p.get("merged_at"))),
                          closed=p.get("state") == "closed", draft=p.get("draft"), user=user.get("login"),
                          title=p.get("title"), ref=head.get("ref"), head=sha, labels=p.get("labels"),
                          areas=areas.get((p["number"], sha))))
    return pulls


ERRORS = (ValueError, OSError, RecursionError, HTTPException)


def load(path):
    if path:
        return snapshot(read_json(path.open("rb")))
    client = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect())
    client.addheaders = [("User-Agent", "Smash4Legacy-TeamSync/1.0 (+https://github.com/seiiimy/smash4-legacy)"),
                         ("Accept", "application/json")]
    try:
        doc = snapshot(read_json(client.open(URL, timeout=15)))
    except ERRORS:
        doc = None
    if doc is not None and doc.get("prOnline") is not False:
        return doc
    try:
        cached = doc["pulls"] if doc else []
        fresh = github_pulls(read_json(client.open(PULLS, timeout=10)), cached)
    except ERRORS:
        if doc is None:
            raise
        return doc
    # summarize selects the most recent row per PR, including closed tombstones.
    return {**(doc or {"commits": []}), "pulls": fresh + cached, "githubFallback": True}


def stamp(value):
    try:
        if type(value) is int:
            dt = datetime.fromtimestamp(value / 1000, timezone.utc)
        elif isinstance(value, str):
            dt = datetime.fromisoformat(value)
        else:
            return None
        if dt.tzinfo:
            return dt.astimezone(timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z")
    except (OSError, ValueError, OverflowError):
        return None


def rows(data, key):
    values = data.get(key)
    return (x for x in values if isinstance(x, dict)) if isinstance(values, list) else ()


def topics(row):
    areas = row.get("areas")
    if isinstance(areas, list) and (matched := [name for name in TOPICS if name in areas]):
        return matched
    labels = row.get("labels")
    hints = [row.get("title"), row.get("ref")]
    if isinstance(labels, list):
        hints.extend(x.get("name") if isinstance(x, dict) else x for x in labels)
    words = re.sub("[^a-z0-9]+", " ", " ".join(x[:300].lower() for x in hints if isinstance(x, str)))
    return [name for name, (_, pattern) in TOPICS.items() if re.search(r"\b(?:" + pattern + r")\b", words)]


def owner(row):
    known = AUTHORS.get(str(row.get("user", "")).lower())
    if known:
        return known
    if str(row.get("title", "")).lower().startswith("[t26]") or str(row.get("ref", "")).lower().startswith("t26/"):
        return "t26 (tentative)"
    return "unconfirmed"


def revision(value):
    return value[:12] if isinstance(value, str) and re.fullmatch("[a-f0-9]{40}", value) else None


def review_notice(directory, number, sha):
    """A host-local hint is valid only while that exact public revision is active."""
    if directory is None or not revision(sha):
        return False
    try:
        with (directory / f"{number}-{sha}.json").open("rb") as f:
            receipt = json.loads(f.read(512))
        return (isinstance(receipt, dict) and type(receipt.get("number")) is int
                and receipt["number"] == number and receipt.get("head") == sha)
    except ERRORS:
        return False


BUILD = {"hero": ("fighters", "rollback", "ports"), "seimy": ("render", "menus", "modes")}
LATER = ("verify", "approval", "blocked")


# The live plan is authoritative for the phase and lead. Split only build work
# so a blocked match capture never queues unrelated host work behind it.
def dispatch(current, course):
    by_id = {c["id"]: (stage["id"], c["test"]) for stage in course["stages"]
             for c in stage["checks"]}

    def route(batch, key):
        stage, _ = by_id[key]
        if batch == "fighters":
            if key in ("legacy-match", "movement-traces", "fighter-fox"):
                return "seat-binding"
            if key.startswith("fighter-"):
                return "fighter-pairs"
            if key.startswith("landing-") or key in ("manual-l-cancel", "auto-l-cancel",
                                                     "l-cancel-feedback", "shffl"):
                return "landings"
            return {"motion": "movement", "combat": "combat", "roster": "roster-data"}.get(stage, batch)
        if batch == "rollback":
            return {"online": "peer-recovery", "match": "controllers"}.get(stage, "seven-steps")
        if batch == "ports":
            if key in ("credits", "clean-install"):
                return "packaging"
            return "arm-hosts" if key in ("arm64-parity", "macos", "ios") else "desktop-hosts"
        if batch == "render":
            return "frame-output" if key in ("vulkan-output", "sixty-fps", "high-refresh") else "save-media"
        if batch == "menus":
            return "outfits" if key in ("portrait-art", "costume-selection", "te-outfits", "content-audit") else "navigation"
        if batch == "modes":
            if key in ("legacy-direct", "vanilla-direct"):
                return "direct-play"
            return "stages" if "stage" in key else "practice-replays"
        return batch

    output = {}
    for lead, lane in current.items():
        groups = {}
        for batch, checks in lane["build"].items():
            for key in checks:
                groups.setdefault(route(batch, key), []).append(key)
        output[lead] = {}
        for label, checks in groups.items():
            first = checks[0]
            output[lead][label] = dict(checks=checks, first=first, acceptance=by_id[first][1])
    return output


def current_plan(data):
    """Accept a complete partition of the local course. Never render remote instructions."""
    plan, report = data.get("workPlan"), data.get("report")
    if (data.get("reportOnline") is not True or not isinstance(plan, dict)
            or not isinstance(report, dict) or not stamp(plan.get("updated"))
            or plan["updated"] != report.get("updated")):
        return None
    try:
        path = Path(__file__).resolve().parents[1] / "tracker/public/course.json"
        course = json.loads(path.read_text(encoding="utf8"))
        ids = {c["id"] for stage in course["stages"] for c in stage["checks"]}
        groups, later = plan["groups"], plan["later"]
        if (not isinstance(groups, dict) or groups.keys() != set(sum(BUILD.values(), ()))
                or not isinstance(later, dict) or later.keys() != {"Hero", "Seimy"}
                or not all(isinstance(d, dict) and d.keys() == set(LATER) for d in later.values())):
            return None
        parts = [plan["passed"], *groups.values(), *later["Hero"].values(), *later["Seimy"].values()]
        if any(not isinstance(part, list) for part in parts):
            return None
        rows = [key for part in parts for key in part]
        if len(rows) != len(ids) or set(rows) != ids:
            return None
        done = set(plan["passed"])
        results = report["results"]
        if not isinstance(results, dict) or any(not isinstance(r, dict) for r in results.values()):
            return None
        if done != {k for k, result in results.items() if result.get("state") == "pass"}:
            return None
        for owner, batch in (("peace", "menus"), ("t26", "modes")):
            if set(TRANSFERRED[owner]) - done - set(groups[batch]).union(*later["Seimy"].values()):
                return None
        return dict(groups=groups, later=later, passed=done, course=course)
    except (OSError, TypeError, KeyError, ValueError):
        return None


def sessions(plan):
    """Select open checks for shared runs. Validation and approvals stay independent."""
    if not plan:
        return []
    try:
        path = Path(__file__).resolve().parents[1] / "tracker/public/runs.json"
        runs = json.loads(path.read_text(encoding="utf8"))
        if not isinstance(runs, list):
            return []
        known = {c["id"] for s in plan["course"]["stages"] for c in s["checks"]
                 if c["kind"] != "approval" and c["id"] != "live-crossplay"}
        blocked = {k for lane in plan["later"].values() for k in lane["blocked"]}
        seen = set()
        result = []
        for run in runs:
            if (not isinstance(run, dict) or set(run) != {"name", "lead", "task", "needs", "checks"}
                    or run["lead"] not in ("Hero", "Seimy", "Peace")
                    or run["needs"] not in ("local", "hardware", "peers", "review")
                    or not all(isinstance(run[k], str) and run[k].strip()
                               and run[k].isprintable() for k in ("name", "task"))
                    or not isinstance(run["checks"], list) or not run["checks"]):
                return []
            remaining = []
            for key in run["checks"]:
                if key not in known or key in seen:
                    return []
                seen.add(key)
                if key not in plan["passed"] and key not in blocked:
                    remaining.append(key)
            if remaining:
                result.append(dict(run, checks=remaining))
        return result
    except (OSError, ValueError, TypeError, KeyError):
        return []


def summarize(data, role, review_dir=None):
    if role == "shared":
        assignment = "Shared overview. No individual role selected."
        action = "Confirm ownership before editing. Use --role hero, seimy, peace or t26."
        dependency = " | ".join(f"{key}: {value[0]}" for key, value in ROLES.items())
        path = "docs/agents/START.md"
    else:
        assignment, action, dependency = ROLES[role]
        path = "docs/agents/" + role.upper() + ".md"
    active, merged, overlaps = [], [], []
    seen = set()
    for p in sorted(rows(data, "pulls"), key=lambda x: stamp(x.get("date")) or "", reverse=True):
        number = p.get("id")
        if p.get("pr") is not True or type(number) is not int or not 0 < number < 2**53 or number in seen:
            continue
        seen.add(number)
        landed = p.get("merged") is True
        if p.get("closed") is True and not landed:
            continue
        name, areas = owner(p), topics(p)
        item = dict(id=number, owner=name, topics=areas, head=revision(p.get("head")),
                    received=stamp(p.get("created")), updated=stamp(p.get("date")),
                    merged=stamp(p.get("mergedAt")) if landed else None,
                    status="merged" if landed else "draft" if p.get("draft") is True else "open",
                    url=f"{REPO}/pull/{number}")
        if landed:
            merged.append(item)
            continue
        if role == "hero" and review_notice(review_dir, number, p.get("head")):
            item["reviewRequested"] = True
        active.append(item)
        for area in areas:
            target = TOPICS[area][0]
            if target != name.split()[0] and role in ("shared", "hero", target, name.split()[0]):
                overlaps.append(f"PR #{number} touches {area}. Coordinate with {target} and {name}.")
        # A returning contributor's branch might not have a recognized topic.
        # Show it to the receiving agent without changing the reported author.
        if (name.split()[0] in TRANSFERRED and role in ("shared", "hero", "seimy", name.split()[0])
                and not any(TOPICS[area][0] == "seimy" for area in areas)):
            overlaps.append(f"PR #{number} by {name} may overlap the transfer. Check with seimy before editing.")
    merged.sort(key=lambda x: x["merged"] or "", reverse=True)
    branches = {"main": [], "hero/full-build": []}
    seen.clear()
    for c in sorted(rows(data, "commits"), key=lambda x: stamp(x.get("at")) or "", reverse=True):
        branch, sha = c.get("branch"), c.get("sha")
        if not isinstance(branch, str) or branch not in branches or not revision(sha) or sha in seen:
            continue
        seen.add(sha)
        if len(branches[branch]) < 5:
            branches[branch].append(dict(sha=revision(sha), at=stamp(c.get("at")), topics=topics(c),
                                         author=AUTHORS.get(str(c.get("author")).lower(), "unconfirmed"),
                                         url=f"{REPO}/commit/{sha}"))
    buckets = [r for r in rows(data, "relayActivity") if type(r.get("at")) is int and stamp(r["at"])
               and all(type(r.get(k)) is int and 0 <= r[k] < 2**53 for k in ("commits", "updates"))]
    activity = dict(minutes=len(buckets), commits=sum(x["commits"] for x in buckets),
                    updates=sum(x["updates"] for x in buckets),
                    latest=stamp(max((x["at"] for x in buckets), default=None)))
    # PR links indicate shared work, never presence or ownership of unobserved work.
    lanes = {}
    for key, (scope, task, needs) in ROLES.items():
        def belongs(item):
            return item["owner"].split()[0] == key
        lanes[key] = dict(scope=scope, next_action=task, dependencies=needs,
                          active=[p["id"] for p in active if belongs(p)],
                          latest_merged=next((p["id"] for p in merged if belongs(p)), None),
                          tentative=key == "t26" and any(belongs(p) for p in active + merged))
    plan = current_plan(data)
    passed = plan["passed"] if plan else set()
    work = {batch: f"https://smash4-legacy.pages.dev/#tests?work=build&lead={actor.title()}&batch={batch}"
            for actor, batches in BUILD.items() if role in (actor, "shared") for batch in batches
            if not plan or plan["groups"][batch]}
    current = {}
    if plan:
        for actor, batches in BUILD.items():
            counts = {b: plan["groups"][b] for b in batches}
            pending = plan["later"][actor.title()]
            current[actor] = dict(build=counts, **pending)
            focus = [f"{k} ({len(ids)}) {ids[0]}" for k, ids in counts.items() if ids]
            next_step = " / ".join(focus) or "No build tasks left."
            for k, ids in pending.items():
                if ids:
                    next_step += f" | {k} ({len(ids)}) {ids[0]}"
            lanes[actor]["next_action"] = next_step
            if role == actor:
                action = next_step
    return dict(sessions=sessions(plan), role=role, assignment=assignment, guide=path, next_action=action, dependencies=dependency, lanes=lanes,
                build_queues=work, current=current, parallel=dispatch(current, plan["course"]) if plan else {},
                transfers={key: dict(to="seimy", checks=[k for k in ids if k not in passed])
                           for key, ids in TRANSFERRED.items()},
                sources={key: data.get(key) is True for key in ("prOnline", "branchOnline", "feedOnline", "relay")},
                active=active, merged=merged, overlaps=overlaps, commits=branches,
                relayActivity=activity, handoff=TEMPLATE if role == "shared" else TEMPLATE.replace("ROLE", role.upper()))


def markdown(result):
    r = result["relayActivity"]
    lines = [f"# Smash 4 Legacy | {result['role'].upper()} ({result.get('selection', 'explicit')})", result["assignment"], result["guide"],
             result["next_action"], result["dependencies"],
             *[f"Build now · {batch} · {url}" for batch, url in result["build_queues"].items()],
             "Public snapshot with optional host review markers. Check linked diffs before editing. Topic matches are provisional.",
             "Unavailable or unknown at snapshot time: " +
             (", ".join(k for k, v in result["sources"].items() if not v) or "none"),
             f"Relay | {r['commits']} local commits and {r['updates']} updates in {r['minutes']} reported minute buckets. "
             f"Latest {r['latest'] or 'unknown'}.", "## Team queue"]
    for key, lane in result["lanes"].items():
        links = ["open #" + str(n) for n in lane["active"]]
        if lane["latest_merged"]:
            links.append("merged #" + str(lane["latest_merged"]))
        status = ", ".join(links) or "no linked PR in snapshot"
        if lane["tentative"]:
            status += " (tag only, identity unconfirmed)"
        lines.append(f"- {key.upper()} · {status} · {lane['next_action']}")
    if not result["current"]:
        lines.append("Live assignments unavailable. Check the tracker before repeating handoff tasks.")
    if result.get("sessions"):
        lines.append("## Shared runs · one result per check")
        for run in result["sessions"]:
            if result["role"] in ("shared", run["lead"].lower()):
                lines.append(f"- {run['lead']} · {run['needs']} · {run['name']} · {run['task']} "
                             f"({', '.join(run['checks'])})")
    for actor, jobs in result.get("parallel", {}).items():
        if jobs and result["role"] in ("shared", actor):
            lines.append(f"## {actor.title()} parallel work · docs/agents/FINISH-ORDER.md")
            for name, job in jobs.items():
                lines.append(f"- {name} ({len(job['checks'])}) · {job['first']} · {job['acceptance']}")
    lines.append("## Assigned work by original score group")
    for group, transfer in result["transfers"].items():
        lines.append(f"- {group.upper()} to {transfer['to'].upper()} · remaining work only · "
                     + (", ".join(transfer["checks"]) or "none remaining"))
    lines.append("## Possible overlap")
    lines.extend(result["overlaps"] or ["No matches in this snapshot."])
    for key in ("active", "merged"):
        lines.append("## " + key.capitalize() + " PRs")
        for p in result[key]:
            when = ("merged " + (p["merged"] or "unknown")) if key == "merged" else "updated " + (p["updated"] or "unknown")
            notice = " · Walter queued review" if p.get("reviewRequested") else ""
            lines.append(f"- [#{p['id']}]({p['url']}) {p['owner']} · {p['status']}{notice} · "
                         f"{', '.join(p['topics']) or 'review diff'} · {p['head'] or 'unknown head'} · "
                         f"received {p['received'] or 'unknown'} · {when}")
        if not result[key]:
            lines.append("None reported.")
    for branch, commits in result["commits"].items():
        lines.append("## " + branch)
        for c in commits:
            lines.append(f"- [{c['sha']}]({c['url']}) {c['at'] or 'unknown'} · {c['author']} · "
                         f"{', '.join(c['topics']) or 'review diff'}")
        if not commits:
            lines.append("None reported.")
    return "\n".join([*lines, "## PR handoff", result["handoff"]])


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    settings = parser.add_mutually_exclusive_group()
    settings.add_argument("--off", action="store_const", dest="setting", const="off", help="Disable sync in this clone and exit")
    settings.add_argument("--on", action="store_const", dest="setting", const="on", help="Enable sync in this clone and exit")
    parser.add_argument("--role", choices=ROLES)
    parser.add_argument("--from-file", type=Path)
    parser.add_argument("--format", choices=("markdown", "json"), default="markdown")
    args = parser.parse_args(argv)
    if args.setting:
        return set_sync(args.setting)
    if not args.from_file and (os.getenv("S4_SYNC", "").strip().lower() == "off" or
                               git("config", "--local", "--get", "smash.sync") == "off"):
        message = "Network sync disabled. Check S4_SYNC and local smash.sync or use --from-file."
        print(json.dumps({"disabled": True, "message": message}) if args.format == "json" else message)
        return 0
    try:
        role, selection = detect_role(args.role)
        data = load(args.from_file)
        inbox = Path.home() / ".relay-duo" / "smash-review" if role == "hero" and not args.from_file else None
        result = summarize(data, role, inbox)
        result["selection"] = selection
        result["source"] = "offline" if args.from_file else URL
        if not args.from_file and data.get("githubFallback") is True:
            result["source"] += " (tracker PRs unavailable, latest 50 GitHub updates via " + PULLS + ")"
        print(json.dumps(result, indent=2) if args.format == "json" else
              markdown(result) + "\nSource: " + result["source"])
    except ERRORS:
        print("Tracker unavailable or invalid. Supply a public progress snapshot with --from-file.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
