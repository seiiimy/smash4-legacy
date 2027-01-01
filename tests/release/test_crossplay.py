"""Entirely synthetic parser tests. Never use these values as release evidence."""
# SPDX-License-Identifier: GPL-3.0-or-later
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import itertools
import json
import unittest
from unittest.mock import patch

import crossplay as cp
import check_partner

REV = "a" * 40
EXE = "1" * 64
SYSTEMS = ("windows-x64", "linux-x64")
RELEASE = dict(product="4Glory", latestVersion="0.3.18", minOnlineVersion="0.3.18", installerRequiresAlpha=True)


def interop(revision=REV, platforms=SYSTEMS):
    counter = itertools.count(100)

    def digest():
        return f"{next(counter):064x}"

    v = RELEASE["latestVersion"]
    profiles = {p: digest() for p in cp.PROFILES}
    builds = {p: digest() for p in sorted((*platforms, *cp.BACKENDS))}
    builds[cp.WINDOWS] = EXE
    builds["cemu-poyo"] = "4"*64
    builds["native"] = "5"*64
    sessions, refusals = [], []
    for a, b, role, queue, profile, size in cp.cases(platforms):
        players = []
        for i in range(size):
            endpoint = a if i == int(role == "join") else b
            players.append(dict(machine=digest(), exe=builds[endpoint], authorized=True,
                                version=v if endpoint in cp.BACKENDS else revision, profileHash=profiles[profile]))
        games, session = [], digest()
        for index in range(2):
            result = dict(inputs=digest(), states=digest(), result=digest(), confirmed=3600,
                          startFrame=20, resultFrame=3555)
            games.append([dict(slot=i, machine=p["machine"], trace=digest(), replayTrace=digest(),
                               played=result.copy(), replay=result.copy(), frames=3600, corrections=7,
                               desyncs=0, finished=True) for i, p in enumerate(players)])
            local = int(role == "join")
            row = games[-1][local]
            row["witness"] = dict(target=200, predicted=digest(), actual=digest(), events=[40, 410, 419, 421, 7701])
            row["witnessHash"] = cp.witness_digest(session, index, players[local], row)
        sessions.append(dict(candidate=a, peer=b, role=role, queue=queue, profile=profile, size=size,
                             session=session, players=players, games=games))
    for peer, role, reason in itertools.product(cp.BACKENDS, ("host", "join"), ("profile", "version")):
        profile = reason == "profile"
        refusals.append(dict(peer=peer, role=role, reason=reason, trace=digest(), version=v if profile else "0.3.17",
                             profileHash=profiles["legacy" if profile else "vanilla"], candidateMachine=digest(),
                             candidateProfileHash=profiles["vanilla"], peerMachine=digest(), candidateExe=EXE,
                             peerExe=builds[peer] if profile else digest(), refused=True, frames=0))
    return dict(schema="s4-interop-2", revision=revision, scope="real-4glory", authorized=True,
                version=v, title="0005000010144F00", update=304, profiles=profiles,
                builds=builds, sessions=sessions, refusals=refusals)


class PartnerVersions(unittest.TestCase):
    @patch.object(cp, "release_bytes")
    def test_independent_versions_and_no_release_credit(self, fetch):
        fetch.return_value = json.dumps(dict(RELEASE, latestVersion="0.3.37", minOnlineVersion="0.3.34")).encode()
        for native, poyo in (("0.3.37", "0.3.37"), ("0.3.34", "0.3.37"),
                             ("0.3.37", "0.3.31"), ("0.3.38", "0.3.31")):
            with self.subTest(native=native, poyo=poyo), redirect_stdout(StringIO()) as output:
                code = check_partner.main(["--native", native, "--cemu-poyo", poyo])
                result = json.loads(output.getvalue())
                self.assertEqual(code, int(not (native == poyo == "0.3.37")))
                self.assertIs(result["native_current"], native == "0.3.37")
                self.assertIs(result["poyo_current"], poyo == "0.3.37")
                self.assertIs(result["installer_requires_alpha"], True)
                self.assertIs(result["gameplay_verified"], False)
                self.assertIs(result["release_authorized"], False)
        self.assertEqual(fetch.call_count, 4)

    @patch.object(cp, "release_bytes")
    def test_invalid_local_or_public_input(self, fetch):
        with self.assertRaises(ValueError):
            check_partner.preflight("0.3.37", "unknown")
        fetch.assert_not_called()
        duplicate = b'{"product":"other",' + json.dumps(RELEASE).encode()[1:]
        for raw in (duplicate, b"[]", b"bad",
                    json.dumps(dict(RELEASE, installerRequiresAlpha=1)).encode(),
                    json.dumps(dict(RELEASE, minOnlineVersion="0.3.40")).encode()):
            fetch.return_value = raw
            with self.assertRaises((ValueError, check_partner.audit.Invalid)):
                check_partner.preflight("0.3.37", "0.3.37")
        fetch.side_effect = ValueError("unavailable")
        with self.assertRaisesRegex(ValueError, "unavailable"):
            check_partner.preflight("0.3.37", "0.3.37")

    @patch.object(cp, "release_bytes")
    def test_cli_does_not_echo_failure_details(self, fetch):
        for failure in (OSError, TimeoutError, ValueError):
            fetch.side_effect = failure("private/sentinel")
            with redirect_stderr(StringIO()) as errors, redirect_stdout(StringIO()) as output:
                with self.assertRaises(SystemExit) as stop:
                    check_partner.main(["--native", "0.3.37", "--cemu-poyo", "0.3.37"])
                self.assertEqual(stop.exception.code, 2)
                self.assertEqual(output.getvalue(), "")
                self.assertNotIn("sentinel", errors.getvalue())


class Interop(unittest.TestCase):
    def setUp(self):
        self.doc = interop()
        self.s = next(s for s in self.doc["sessions"] if s["size"] == 8)

    def grade(self):
        return cp.grade(self.doc, REV, EXE, SYSTEMS)

    def reject(self, row, **fields):
        for k, v in fields.items():
            with self.subTest(k=k), patch.dict(row, {k: v}), self.assertRaises(ValueError):
                self.grade()

    def test_public_summary(self):
        self.assertEqual(self.grade(), dict(revision=REV, scope="real-4glory", independent=True, version="0.3.18",
            backends=["native", "cemu-poyo"], matchedProfiles=["vanilla", "legacy", "4xm-1.8.2"],
            runtimes=2, roles=2, roomSizes=7, games=96, rematches=48, correctedGames=96,
            matchedReplays=96, roomGames=56, directGames=24, rankedGames=8, unrankedGames=8,
            profileRefusals=4, versionRefusals=4, desyncs=0))
        self.assertEqual(len(self.doc["sessions"]), 50)

    def test_scope(self):
        self.reject(self.doc, authorized=1, profile="private", scope="synthetic", version="0.3.17",
                    title="0005000010144F01", update=True, revision="f"*40, sessions=[])
        self.reject(self.doc["builds"], native=EXE, **{"cemu-poyo": "0"*64})
        self.reject(self.doc["profiles"], legacy=self.doc["profiles"]["vanilla"])
        self.reject(self.s, games=self.s["games"][:1], size=True, role="join", queue="ranked",
                    peer=[], players=self.s["players"][:-1], profile="legacy")
        self.doc["sessions"][0] = self.doc["sessions"][-1]
        with self.assertRaises(ValueError):
            self.grade()

    def test_peers_and_controls(self):
        self.reject(self.s["players"][1], authorized=False, version="0.3.17", machine=self.s["players"][0]["machine"],
                    exe=EXE, profileHash=self.doc["profiles"]["legacy"])
        r = self.doc["refusals"][0]
        self.reject(r, frames=False, refused=False, peerMachine=r["candidateMachine"], framesPlayed=0,
                    profileHash=r["candidateProfileHash"], reason="version", version="0.3.17")
        self.reject(self.doc["refusals"][1], version="0.3.18", peerExe=self.doc["builds"]["native"])
        self.reject(self.doc, refusals=self.doc["refusals"][:-1])

    def test_ordinary_and_mod_pairs_are_independently_required(self):
        ordinary = [s for s in self.doc["sessions"] if s["peer"] in SYSTEMS]
        self.assertEqual({s["role"] for s in ordinary}, {"host", "join"})
        for s in ordinary:
            local = int(s["role"] == "join")
            self.reject(s["games"][1][local], corrections=0)
            self.reject(s["players"][local], version="0.3.18")
        mods = [s for s in self.doc["sessions"] if s["profile"] != "vanilla"]
        self.assertEqual(len(mods), 8)
        for s in mods:
            self.reject(s["players"][0], profileHash=self.doc["profiles"]["vanilla"])
        with self.assertRaisesRegex(ValueError, "ordinary cross-platform"):
            cp.grade(self.doc, REV, EXE, [cp.WINDOWS])

    def test_rematch_and_confirmed_parity(self):
        row = self.s["games"][1][0]
        self.reject(row, frames=3599, corrections=0, desyncs=False, finished=False, slot=False,
                    trace=self.s["games"][0][0]["trace"], replayTrace=row["trace"])
        self.reject(row["replay"], states="e"*64, inputs="f"*64, result="d"*64, confirmed=True)
        for field in ("states", "inputs", "result"):
            with patch.dict(row["replay"], {field: "f"*64}):
                self.reject(row["played"], **{field: "f"*64})
        self.s["games"][1].pop()
        with self.assertRaises(ValueError):
            self.grade()

    def test_correction_chronology_and_binding(self):
        row = self.s["games"][1][0]
        w = row["witness"]
        self.reject(row, witnessHash="1"*64, trace="2"*64)
        self.reject(row["replay"], startFrame=True, resultFrame=3601)
        for change in (dict(target=20), dict(target=3555), dict(actual=w["predicted"]),
                       dict(events=[40, 410, 421, 419, 7701]), dict(events=[40, 410, 419, 419, 7701]),
                       dict(events=[True, 2, 3, 4, 5]), dict(events=[])):
            with patch.dict(w, change):
                digest = cp.witness_digest(self.s["session"], 1, self.s["players"][0], row)
                with patch.dict(row, witnessHash=digest), self.assertRaises(ValueError):
                    self.grade()
        self.s["games"].reverse()
        with self.assertRaisesRegex(ValueError, "unbound"):
            self.grade()

    def test_single_frame_is_not_a_game(self):
        for row in self.s["games"][0]:
            row.update(frames=1, corrections=1)
            for name in ("played", "replay"):
                row[name].update(startFrame=1, resultFrame=1, confirmed=1)
        with self.assertRaisesRegex(ValueError, "gameplay interval"):
            self.grade()

    def test_version_gate(self):
        cp.require_current("0.3.18", RELEASE)
        for change in (dict(product="other"), dict(latestVersion="0.3.19"), dict(minOnlineVersion="0.4.0"),
                       dict(latestVersion="0.3.18-dev"), dict(minOnlineVersion=False)):
            with self.assertRaises(ValueError):
                cp.require_current("0.3.18", {**RELEASE, **change})

    @patch.object(cp.http.client, "HTTPSConnection")
    def test_public_get(self, https):
        client = https.return_value
        response = client.getresponse.return_value.__enter__.return_value
        response.status = 200
        response.read.return_value = b"{}"
        self.assertEqual(cp.release_bytes(), b"{}")
        https.assert_called_once_with("4glory.gg", timeout=8)
        client.request.assert_called_once_with("GET", "/v1/releases",
            headers={"Accept": "application/json", "Cache-Control": "no-cache"})
        for response.status, response.read.return_value in ((301, b"{}"), (200, b"x"*65537)):
            with self.assertRaises(ValueError):
                cp.release_bytes()
        client.request.side_effect = TimeoutError
        with self.assertRaises(ValueError):
            cp.release_bytes()


if __name__ == "__main__":
    unittest.main()
