"""Profile selection, native startup and rollback diagnostics. No GUI dependencies."""
# SPDX-License-Identifier: GPL-3.0-or-later
from dataclasses import dataclass
from ipaddress import IPv4Address
from pathlib import Path
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PROFILES = ("legacy", "vanilla")
EXT = ".exe" if os.name == "nt" else ""
FLAGS = (subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS) if os.name == "nt" else 0
SESSION = ROOT / "build/session"
FIXTURE_IMAGE = ROOT / "build/driver-fixture/gen/image.bin"
SIM_FRAMES, SIM_GAMES = 60, 2
PRIVATE = ROOT / "private/launcher"
NATIVE = ROOT / "private/full"


def valid_jump_windows(value):
    return isinstance(value, str) and re.fullmatch(r"(?:[0-9]|10),(?:[0-9]|10)", value) is not None


class Unavailable(Exception):
    """Describe what the player needs to finish setting up."""


def child(parent, name):
    entry = parent / name
    if entry.is_symlink() or getattr(entry, "is_junction", lambda: False)():
        raise Unavailable("Profiles must use distinct local folders without redirection.")
    if entry.resolve().parent != parent.resolve():
        raise Unavailable("Profile path leaves the selected folder.")
    return entry


def trial_marker(build):
    marker = child(build, ".s4-player-trial-v1")
    if not marker.exists():
        return False
    if not marker.is_file() or marker.stat().st_nlink != 1:
        raise Unavailable("Invalid simulation trial marker.")
    return True


def managed_player(build, image, *, allow_trial=False, allow_landing=False, require_landing=False):
    """Keep the last explicit player choice across unrelated reports. Never run a receipt path."""
    trial = trial_marker(build)
    if trial and not allow_trial:
        raise Unavailable("Choose a separate simulation trial explicitly with --player-build.")
    stamp = child(build, ".s4-player-v1")
    if not stamp.exists():
        return None
    try:
        if not stamp.is_file() or stamp.stat().st_nlink != 1:
            raise ValueError
        with stamp.open("rb") as stream:
            data = stream.read(513)
        if len(data) > 512:
            raise ValueError
        record = json.loads(data)
        if not isinstance(record, dict) or record.get("layout") not in ("game", "peer"):
            raise ValueError
        folder = child(build, "game") if record["layout"] == "game" else child(child(build, "peers"), "driver")
        target = child(folder, "play" + EXT)
        expected = {"layout": record["layout"]}
        if require_landing and record.get("landing_player") is not True:
            raise Unavailable("Saved landing modes need a player built with --landing-player.")
        if "landing_player" in record:
            if not allow_landing or trial or record["layout"] != "game":
                raise Unavailable("Choose an explicit offline Legacy landing player.")
            expected["landing_player"] = True
        if trial:
            if record["layout"] != "game":
                raise ValueError
            # Recognize older marked standalone trials. New receipts also
            # carry the trial bit, so a lost marker cannot promote them.
            if "simulation_trial" in record:
                expected["simulation_trial"] = True
        for name, path in (("player", target), ("image", image)):
            if not path.is_file() or path.stat().st_nlink != 1 or not path.stat().st_size:
                raise ValueError
            with path.open("rb") as stream:
                expected[name] = hashlib.file_digest(stream, "sha256").hexdigest()
        if data != json.dumps(expected, sort_keys=True).encode("ascii"):
            raise ValueError
        return target
    except (OSError, ValueError, RecursionError) as error:
        raise Unavailable("Incomplete or changed local player. Rebuild with --player and its matching image.") from error


def prefer_peer_player(native, image, standalone, peer):
    """Break a tie only for a current successful peer build. Never run a report path."""
    try:
        report = child(child(native, "evidence"), "report.txt")
        if not report.is_file():
            return False
        info = report.stat()
        if info.st_nlink != 1 or info.st_mtime_ns < max(
                p.stat().st_mtime_ns for p in (image, standalone, peer)):
            return False
        with report.open("rb") as stream:
            data = stream.read(65537)
        if len(data) > 65536:
            return False
        lines = data.decode("utf-8").splitlines()
    except (OSError, UnicodeError, Unavailable):
        return False

    def values(key):
        return [line[len(key):] for line in lines if line.startswith(key)]

    targets = values("Requested targets: ")
    return (values("Result: ") == ["DONE"] and len(targets) == 1
            and "play" in targets[0].split(", ")
            and values("Player executable: ") == ["build/peers/driver/play" + EXT])


def valid_jump_tags(tags):
    """Match the Options menu's two seats, guest names and reserved rules file."""
    if not isinstance(tags, (tuple, list)) or len(tags) != 2:
        return False
    try:
        return all(isinstance(tag, str) and tag != "rules" and "\0" not in tag
                   and len(tag.encode("utf-8")) <= 125 for tag in tags) and (not tags[0] or tags[0] != tags[1])
    except UnicodeEncodeError:
        return False


NEUTRAL_LANDING = ("auto,auto", "manual,auto", "auto,manual", "manual,manual")
JUMP_BUTTONS = ("x,x", "x,y", "y,x", "y,y")


def offline_defaults(mode):
    """Apply player-facing defaults only at the offline launcher boundary."""
    return {"auto_landing": True, "jump_windows": "0,0"} if mode == "legacy" else {}


def buffer_preference(mode, stock):
    if type(stock) is not bool or (stock and mode != "legacy"):
        raise Unavailable("Only Legacy can save a jump filter preference.")
    return {"stock_buffer": True} if stock else {}


def local_rules(mode, *, dash=None, movement=None, neutral_landing=None, auto_landing=False, aerial_window=False,
                run_speed=False, walk_speed=False, traction=False, air_drift=False, fall_speed=False, gravity=False,
                jump_momentum=False):
    """Session-only offline choices. Call before creating a report or launching."""
    if type(auto_landing) is not bool or (auto_landing and mode != "legacy"):
        raise Unavailable("Experimental auto landing requires offline Legacy play.")
    if neutral_landing is not None and (
            mode != "legacy" or auto_landing or neutral_landing not in NEUTRAL_LANDING):
        raise Unavailable("Choose one Legacy landing mode. Neutral air needs a setting for each player.")
    if type(aerial_window) is not bool or (aerial_window and mode != "legacy"):
        raise Unavailable("All-aerial jump windows require offline Legacy play.")
    if aerial_window and neutral_landing is not None:
        raise Unavailable("For per-seat nair landing, choose After nair or Stock in the jump menu.")
    if movement is not None and (mode != "legacy" or dash is not None):
        raise Unavailable("Choose either dash alone or dash with jump timing for offline Legacy.")
    if dash is not None and mode != "legacy":
        raise Unavailable("Initial dash parameters require offline Legacy play.")
    extras = dict(run_speed=run_speed, walk_speed=walk_speed, traction=traction,
                  air_drift=air_drift, fall_speed=fall_speed, gravity=gravity, jump_momentum=jump_momentum)
    if any(type(v) is not bool for v in extras.values()) or (
            any(extras.values()) and dash is None and movement is None):
        raise Unavailable("Additional ground and air options require a Legacy movement file.")
    options = {k: v for k, v in (("dash", dash), ("movement", movement), ("neutral_landing", neutral_landing))
               if v is not None}
    if auto_landing:
        options["auto_landing"] = True
    if aerial_window:
        options["aerial_window"] = True
    options.update((k, True) for k, v in extras.items() if v)
    return options


def jump_settings(mode, windows=None, tags=None, buttons=None):
    if tags is not None and (mode != "legacy" or not valid_jump_tags(tags)):
        raise Unavailable("Choose two different Legacy tags or leave guest seats blank. The name rules is reserved.")
    if windows is not None:
        if mode != "legacy" or not valid_jump_windows(windows):
            raise Unavailable("Legacy landing jump windows need two values from 0 to 10, such as 0,10.")
        source = {"jump_windows": windows}
    else:
        source = {} if tags is None else {"jump_tags": list(tags)}
    if buttons is not None:
        if not source or not isinstance(buttons, str) or buttons not in JUMP_BUTTONS:
            raise Unavailable("Choose X or Y for each seat with a Legacy jump window or tags.")
        source["jump_buttons"] = buttons
    return source


def tag_record(profile, tag):
    """Read the exact player record written by OptionsMenu and FileOptions."""
    if not tag:
        return None
    file = child(child(profile, "options"), tag.encode("utf-8").hex() + ".txt")
    if not file.is_file():
        return None
    # Reject a partial record, unknown schema, extra bytes or out-of-range
    # fields as a whole, just as OptionsMenu does. Never change the file.
    with file.open("rb") as source:
        record = re.fullmatch(
            rb"s4-options-1\na ([0-7])\nb ([0-7])\nx ([0-7])\ny ([0-7])\nl ([0-7])\nr ([0-7])\n"
            rb"zl ([0-7])\nzr ([0-7])\nmanual_landing (?P<manual>[01])\nbuffer (?P<frames>[0-9]|10)\nrumble [01]\n",
            source.read(256))
    return record


def tag_buffer(profile, tag):
    record = tag_record(profile, tag)
    if record is None:
        return "0"
    if b"".join(record.groups()[:8]) != b"01234567":
        raise Unavailable("The landing jump pilot requires default controls. Choose another tag or reset its mapping.")
    return record["frames"].decode("ascii")


def control_snapshot(profile, tags):
    """Preview only. At launch read both fields from the same record."""
    return control_pair(profile, tags)[0]


def control_pair(profile, tags):
    return seat_options(profile, tags)[:2]


def seat_options(profile, tags):
    """One immutable read per seat. No names or paths in the player arguments."""
    maps, buffers, landing = [], [], []
    for seat, tag in enumerate(tags, 1):
        try:
            record = tag_record(profile, tag)
        except OSError as error:
            raise Unavailable(f"Cannot read the saved controls for P{seat}.") from error
        if record is None:
            raise Unavailable(f"Missing or invalid saved controls for P{seat}.")
        mapping = b"".join(record.groups()[:8]).decode("ascii")
        if "0" not in mapping[:4] or "1" not in mapping[:4]:
            raise Unavailable(f"Keep A and B on the four face buttons for P{seat}.")
        maps.append(mapping)
        buffers.append(record["frames"].decode("ascii"))
        landing.append("manual" if record["manual"] == b"1" else "auto")
    return ",".join(maps), ",".join(buffers), ",".join(landing)


def console_python():
    p = Path(sys.executable)
    return p.with_name("python.exe") if p.name.lower() == "pythonw.exe" else p


def port(text):
    if not re.fullmatch(r"[0-9]{1,5}", str(text)) or not 1 <= int(text) <= 65535:
        raise Unavailable("Choose a UDP port between 1 and 65535.")
    return int(text)


def address(text):
    try:
        host, remote = text.strip().rsplit(":", 1)
        ip = IPv4Address(host)
    except ValueError as e:
        raise Unavailable("Enter the other player’s IPv4 address and UDP port.") from e
    if ip.is_multicast or ip.is_unspecified or ip.is_reserved or str(ip).endswith(".255"):
        raise Unavailable("Use the address of one player.")
    return f"{ip}:{port(remote)}", ip.is_loopback


def run(argv, *, data=None, timeout=180, cwd=ROOT):
    try:
        proc = subprocess.run([str(a) for a in argv], cwd=cwd, input=data, capture_output=True,
                              timeout=timeout, creationflags=FLAGS, shell=False)
    except FileNotFoundError as e:
        raise Unavailable("Build the requested native component first. See launcher/README.md.") from e
    except subprocess.TimeoutExpired as e:
        raise Unavailable("The connection or test timed out.") from e
    if proc.returncode:
        text = (proc.stderr or proc.stdout).decode("utf-8", "replace").strip()
        raise Unavailable(text[-420:] if text else f"Process stopped with status {proc.returncode}.")
    return proc.stdout.decode("utf-8", "replace")


@dataclass(frozen=True)
class StartupBuild:
    """Explicit local diagnostic build. Never read from preferences or a remote invite."""
    folder: str
    revision: str
    runner_sha256: str
    image_sha512: str

    def resolve(self, native, image):
        # The caller supplies pins from a separately checked build. Never discover
        # or silently promote a diagnostic binary in place of the normal runner.
        if (not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,63}", self.folder)
                or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,159}", self.revision)):
            raise Unavailable("Invalid startup build identity.")
        root = native.resolve()
        target = root / self.folder / "build/driver" / ("headless" + EXT)
        for file, algorithm, digest in ((target, "sha256", self.runner_sha256),
                                        (image.absolute(), "sha512", self.image_sha512)):
            try:
                if file.resolve() != file or not file.is_relative_to(root) or not file.is_file():
                    raise Unavailable("Diagnostic startup files must be local and unredirected.")
                with file.open("rb") as stream:
                    actual = hashlib.file_digest(stream, algorithm).hexdigest()
            except (OSError, RuntimeError) as exc:
                raise Unavailable("Could not verify the diagnostic startup files.") from exc
            if actual != digest:
                raise Unavailable("Diagnostic startup files differ from the checked build.")
        return target


def check_boot_trace(path, *, outfits=False, revision=None):
    """Check all 60 boot frames. Startup may legitimately have zero display swaps."""
    scope = "Legacy outfit" if outfits else "common engine"
    failure = f"The native log did not confirm a complete {scope} startup diagnostic."
    if not path.is_file() or path.stat().st_size > 65536:
        raise Unavailable(failure)
    lines = path.read_bytes().splitlines()
    if outfits:
        if not lines or lines.pop(0) != b"diagnostic Legacy outfit overlay":
            raise Unavailable(failure)
    if (len(lines) != 11 + 60 + 1 or lines[0] != b"s4 frame log 1"
            or any(not line.startswith(key + b" ") or not line[len(key)+1:].strip()
                   for key, line in zip((b"revision", b"build", b"platform"), lines[1:4]))
            or not re.fullmatch(rb"start_memory [0-9A-F]{16}", lines[4])
            or (revision is not None and lines[1] != b"revision " + revision.encode("ascii"))
            # Script::read mixes the two neutral GameCube changes, not text bytes.
            or lines[5] != b"script 025373931E324CC6"
            or lines[6:10] != [b"start_time 0", b"from 0", b"frames 60", b"system_functions_missing 0"]
            or lines[10] != b"frame pictures memory threads drawn heard" or lines[-1] != b"complete"):
        raise Unavailable(failure)
    for frame, row in enumerate(lines[11:-1]):
        if not re.fullmatch(str(frame).encode() + rb" [0-9]+(?: [0-9A-F]{16}){4}", row):
            raise Unavailable(failure)


def simulated_script(slot):
    """One local controller. Only the peer supplies the other player's input."""
    kind = ("gamecube", "pro")[slot]
    rows = ["s4 input script 1"]
    for n, frame in enumerate(range(0, SIM_FRAMES, 3 + slot)):
        button = ("none", "a", "b", "x", "down")[n % 5]
        x = ((frame + slot) * 19) % 201 - 100
        rows.append(f"{frame} {slot + 1} {kind} {button} {x} 0 0 0 0 0")
    return "\n".join(rows) + "\n"


def simulation_summary(answer, profile, slot, *, synthetic_pads=False):
    error = "The peers did not confirm the complete simulation and rematch."
    if (not isinstance(answer, dict) or answer.get("profile") != profile
            or answer.get("slot") != slot or answer.get("playable") is not False
            or answer.get("input") != ("synthetic" if synthetic_pads else "script")
            or answer.get("status") != "simulated" or not isinstance(answer.get("games"), list)
            or len(answer["games"]) != SIM_GAMES):
        raise Unavailable(error)
    transcripts = set()
    rewinds = 0
    for number, game in enumerate(answer["games"], 1):
        if (not isinstance(game, dict) or game.get("number") != number
                or game.get("agreement") is not True
                or not all(game.get(k) == SIM_FRAMES
                           for k in ("frames", "confirmed", "acknowledged", "commits", "presented"))
                or game.get("early_polls") != SIM_FRAMES-1
                or game.get("revisions") != (SIM_FRAMES-1 if synthetic_pads else 0)
                or type(game.get("replayed")) is not int or game["replayed"] < 0
                or game.get("replaced") != game["replayed"]
                or type(game.get("tv_blocks")) is not int or game["tv_blocks"] < SIM_FRAMES * 5
                or game.get("pad_blocks") != game["tv_blocks"]
                or not all(isinstance(game.get(k), str) and re.fullmatch("[0-9a-f]{64}", game[k])
                           for k in ("transcript", "state_digest", "output_digest"))
                or game["transcript"] in transcripts
                or type(game.get("checksums")) is not int or game["checksums"] < 1
                or type(game.get("rewinds")) is not int or game["rewinds"] < 0):
            raise Unavailable(error)
        transcripts.add(game["transcript"])
        rewinds += game["rewinds"]
    return (f"{profile.title()} peer simulation passed. {SIM_FRAMES * SIM_GAMES} confirmed frames, "
            f"{rewinds} local rewinds and one rematch. Synthetic inputs only.")


@dataclass(frozen=True)
class Profile:
    mode: str = "legacy"
    storage: Path = PRIVATE
    player_build: str | None = None  # One explicit private subfolder, never saved or read from a peer.

    def __post_init__(self):
        if self.mode not in PROFILES:
            raise ValueError("Unknown gameplay profile")
        name = self.player_build
        if name is not None and (not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9 _-]{0,63}", name)
                                 or name.endswith(" ") or name.lower() == "launcher"
                                 or re.fullmatch(r"(?i:CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])", name)):
            raise ValueError("Choose a single build folder name inside private, for example player229.")

    def player_files(self, *, require_landing=False):
        """Use only an explicit, successful build. Do not fall back to another installation."""
        native = child(child(ROOT, "private"), self.player_build or "full")
        image = child(child(native, "generated"), "image.bin")
        explicit = self.player_build is not None and self.player_build.lower() != "full"
        target = managed_player(child(native, "build"), image, allow_trial=explicit,
                                allow_landing=explicit and self.mode == "legacy", require_landing=require_landing)
        if target is None:
            raise Unavailable("No completed player receipt in this folder. Build it with --player first.")
        return target, image

    def check_player(self, game):
        """Check the actual player without presentation or any save destination."""
        self.check_title(game)
        target, image = self.player_files()
        with tempfile.TemporaryDirectory(prefix="s4-startup-") as folder:
            output = run([target, "--check-startup", image, "--game", Path(game).resolve()], cwd=Path(folder))
        marker = "PASS player startup, 60 ticks and seven restored ticks (no presentation)"
        if output.strip() != marker:
            raise Unavailable("The selected player did not confirm startup and seven restored ticks.")
        return marker

    @property
    def directory(self):
        return child(self.storage, self.mode)

    def prepare(self):
        self.directory.mkdir(parents=True, exist_ok=True)
        for name in ("saves", "reports"):
            child(self.directory, name).mkdir(exist_ok=True)

    def settings(self):
        p = child(self.directory, "settings.json")
        if not p.is_file():
            return {}
        try:
            val = json.loads(p.read_text("utf-8"))
            if (not isinstance(val, dict) or val.get("profile") != self.mode
                    or ("jump_buttons" in val and val["jump_buttons"] is None)):
                raise ValueError
            return {"game": str(val.get("game", "")), "port": port(val.get("port", 51420)),
                    **buffer_preference(self.mode, val.get("stock_buffer", False)),
                    **jump_settings(self.mode, val.get("jump_windows"), val.get("jump_tags"),
                                    val.get("jump_buttons"))}
        except (ValueError, TypeError) as e:
            raise Unavailable("Invalid or cross-profile settings. Check this profile’s settings file.") from e

    def configure(self, game, local_port, *, jump_windows=None, jump_tags=None, jump_buttons=None,
                  stock_buffer=False):
        # Keep the source even while disabled. Never persist a peer or invite.
        values = {"profile": self.mode, "game": str(game), "port": port(local_port),
                  **buffer_preference(self.mode, stock_buffer),
                  **jump_settings(self.mode, jump_windows, jump_tags, jump_buttons)}
        self.prepare()
        dest = child(self.directory, "settings.json")
        with tempfile.NamedTemporaryFile("w", encoding="utf-8", dir=self.directory,
                                         delete=False, suffix=".tmp") as out:
            json.dump(values, out, indent=2)
        os.replace(out.name, dest)

    def report(self, name):
        self.prepare()
        return Path(tempfile.mkdtemp(dir=child(self.directory, "reports"), prefix=name + "-"))

    def rollback(self, binaries=SESSION, full=False):
        report = self.report("rollback") / "result.json"
        cmd = [console_python(), ROOT / "tests/session/pair.py",
               "--profile", self.mode, "--frames", 300 if full else 60, "--report", report,
               "--bin-dir", binaries]
        if not full:
            cmd.append("--quick")
        run(cmd, timeout=600)
        record = json.loads(report.read_text("utf-8"))
        if (record.get("profile") != self.mode or record.get("protocol") != "0x5304"
                or record.get("descriptor_format") != 4 or record.get("quick") != (not full)
                or not any(x.get("test") == "profile_mismatch" and x.get("refused_by_both")
                           for x in record.get("runs", []))):
            raise Unavailable("The native report did not prove the selected profile.")
        return f"{self.mode.title()} passed local rollback and mixed-mode rejection. Synthetic game only."

    def _peer(self, local, peer, slot, invite, binaries, *, simulation=False):
        target, loopback = address(peer)
        if slot not in (0, 1):
            raise Unavailable("Choose player 1 or player 2.")
        if not re.fullmatch(r"[0-9a-f]{64}", invite.strip()) or invite.strip() == "0" * 64:
            raise Unavailable("Both players need the same 64-character invitation code.")
        target_name = "s4_direct_session" if simulation else "s4_direct"
        command = [binaries / (target_name + EXT), "--profile", self.mode, "--port", port(local),
                   "--peer", target, "--slot", slot]
        command.append("--loopback" if loopback else "--direct")
        return command, (invite.strip() + "\n").encode("ascii")

    def connect(self, local, peer, slot, invite, binaries=SESSION):
        command, data = self._peer(local, peer, slot, invite, binaries)
        answer = json.loads(run(command, data=data, timeout=20))
        if (answer.get("profile") != self.mode or answer.get("slot") != slot
                or answer.get("status") != "acknowledged" or answer.get("playable") is not False):
            raise Unavailable("The peer did not acknowledge the selected mode and slot.")
        return f"{self.mode.title()} peer check passed. Connection closed after setup. No match started."

    def session(self, local, peer, slot, invite, binaries=SESSION, *, synthetic_pads=False):
        command, data = self._peer(local, peer, slot, invite, binaries, simulation=True)
        if not FIXTURE_IMAGE.is_file():
            raise Unavailable("Build the synthetic driver fixture before running a peer simulation.")
        command.extend(["--session", "--image", FIXTURE_IMAGE, "--frames", SIM_FRAMES, "--games", SIM_GAMES])
        if synthetic_pads:
            command.append("--synthetic-pads")
            answer = json.loads(run(command, data=data, timeout=120))
        else:
            with tempfile.TemporaryDirectory(prefix="s4-peer-") as folder:
                script = Path(folder) / "local.txt"
                script.write_text(simulated_script(slot), encoding="ascii")
                command.extend(["--script", script])
                answer = json.loads(run(command, data=data, timeout=120))
        return simulation_summary(answer, self.mode, slot, synthetic_pads=synthetic_pads)

    @staticmethod
    def check_title(game):
        if not game or not Path(game).exists():
            raise Unavailable("Select an extracted US title folder or a complete WUA.")
        if Path(game).is_dir():
            sys.path.insert(0, str(ROOT / "tools"))
            try:
                from base_readiness import guidance, inspect
                report = inspect(game)
                if report.get("route") != "layout_candidate":
                    raise Unavailable(guidance(report))
            finally:
                sys.path.pop(0)
        elif Path(game).suffix.lower() != ".wua":
            raise Unavailable("Choose an extracted title folder or WUA.")

    def play_local(self, game, native=NATIVE, *, outfits=None, gc_pads=None, gc_check=False, jump_windows=None,
                   jump_tags=None, auto_landing=False, dash=None, movement=None, neutral_landing=None,
                   jump_buttons=None, aerial_window=False, run_speed=False, walk_speed=False, traction=False,
                   air_drift=False, fall_speed=False, gravity=False, jump_momentum=False, control_tags=None,
                   tag_landing=False):
        """Offline Vulkan preview. Use only the supplied settings, including for control runs."""
        if type(gc_check) is not bool or (gc_check and gc_pads is None):
            raise Unavailable("Choose two calibrated GameCube ports for the controller check.")
        local_rules(self.mode, dash=dash, movement=movement, neutral_landing=neutral_landing,
                    auto_landing=auto_landing, aerial_window=aerial_window, run_speed=run_speed, walk_speed=walk_speed,
                    traction=traction, air_drift=air_drift, fall_speed=fall_speed, gravity=gravity,
                    jump_momentum=jump_momentum)
        if movement is not None:
            dash = movement
        if dash is not None:
            dash = Path(dash)
            if dash.is_symlink() or not dash.is_file() or not 0 < dash.stat().st_size < 65536:
                raise Unavailable("Choose a local parameter file generated by game/prepare.py.")
            dash = dash.resolve()
        if type(tag_landing) is not bool:
            raise Unavailable("Invalid tag landing choice.")
        if tag_landing:
            if (self.mode != "legacy" or not self.player_build or control_tags is None
                    or jump_windows is not None or auto_landing or neutral_landing is not None or aerial_window):
                raise Unavailable("Use two Legacy control tags and a separate landing player without other landing overrides.")
            if jump_tags is None:
                jump_tags = control_tags
        pilot = jump_settings(self.mode, jump_windows, jump_tags, jump_buttons)
        if control_tags is not None and (
                self.mode != "legacy" or gc_check
                or not valid_jump_tags(control_tags) or not all(control_tags)
                or (jump_tags is not None and list(control_tags) != pilot["jump_tags"])):
            raise Unavailable("Choose two saved Legacy tags in the same seat order and turn off controller checks.")
        if aerial_window and not pilot:
            raise Unavailable("Choose a pair of windows or tags for all-aerial jumps.")
        if outfits is not None and self.mode != "legacy":
            raise Unavailable("Vanilla cannot load Legacy outfits.")
        self.check_title(game)
        if self.storage.is_symlink() or getattr(self.storage, "is_junction", lambda: False)():
            raise Unavailable("Choose profile storage without redirection.")
        for source in (game, outfits, dash):
            if source is None:
                continue
            root = Path(source).resolve()
            for mode in PROFILES:
                output = child(self.storage, mode).resolve()
                if output.is_relative_to(root) or root.is_relative_to(output):
                    raise Unavailable("Keep game, outfit and parameter sources separate from profile data.")
        # Resolve once per launch in seat order. An explicit pair wins
        # without touching either player's menu files.
        controls = None
        if control_tags is not None:
            controls, saved_windows, saved_landing = seat_options(self.directory, control_tags)
            if "jump_tags" in pilot:
                jump_windows = saved_windows
        elif "jump_tags" in pilot:
            jump_windows = ",".join(tag_buffer(self.directory, tag) for tag in pilot["jump_tags"])
        if self.player_build is not None:
            if native != NATIVE:
                raise Unavailable("Choose only one player build.")
            target, image = self.player_files(require_landing=tag_landing)
        else:
            build_dir = child(native, "build")
            image = child(child(native, "generated"), "image.bin")
            target = managed_player(build_dir, image)
        if target is None:
            folder = child(build_dir, "game")
            target = child(folder, "play" + EXT)
            try:
                peer = child(child(child(build_dir, "peers"), "driver"), "play" + EXT)
            except (Unavailable, OSError):
                # An unusable optional peer directory cannot invalidate a local player.
                if not target.is_file():
                    raise
            else:
                if not target.exists():
                    target = peer if peer.exists() else child(folder, "play-card" + EXT)
                elif target.is_file() and peer.is_file() and prefer_peer_player(native, image, target, peer):
                    target = peer
        if self.player_build is None and not target.exists() and image.is_file():
            optimized = child(native, "optimized")
            target = child(optimized, "play" + EXT)
            if target.is_file():
                # An independently staged build must match both artifacts, even
                # when the user regenerates only the image after an update.
                try:
                    pins = json.loads(child(optimized, "pair.json").read_text("utf-8"))
                    for name, path in (("player", target), ("image", image)):
                        with path.open("rb") as stream:
                            digest = hashlib.file_digest(stream, "sha256").hexdigest()
                        if not isinstance(pins, dict) or pins.get(name) != digest:
                            raise ValueError(name)
                except (OSError, ValueError) as error:
                    raise Unavailable("Rebuild the optimized player and its matching image.") from error
        if not target.is_file() or not image.is_file():
            raise Unavailable("Build the local play target first. See launcher/README.md.")
        if gc_pads is not None and not Path(gc_pads).is_file():
            raise Unavailable("Select a GameCube calibration file.")
        report = self.report("local")
        log = report / "play.txt"
        command = [target.resolve(), "--profile", self.mode, "--image", image.resolve(),
                   "--game", Path(game).resolve(), "--saves", child(self.directory, "saves").resolve()]
        if controls is not None:
            command.extend(["--legacy-control-maps", controls])
        if jump_windows is not None:
            command.extend(["--legacy-aerial-window" if aerial_window else "--legacy-jump-window", jump_windows])
            if jump_buttons is not None:
                command.extend(["--legacy-jump-buttons", jump_buttons])
        if auto_landing:
            command.extend(["--legacy-auto-landing", "yes"])
        if dash is not None:
            command.extend(["--legacy-movement" if movement is not None else "--legacy-dash", dash])
            for flag, enabled in (("run", run_speed), ("walk", walk_speed), ("traction", traction),
                                  ("air-drift", air_drift), ("fall-speed", fall_speed), ("gravity", gravity),
                                  ("jump-momentum", jump_momentum)):
                if enabled:
                    command.extend(["--legacy-" + flag, "yes"])
        if tag_landing:
            command.extend(["--legacy-aerial-landing", saved_landing])
        if neutral_landing is not None:
            command.extend(["--legacy-neutral-landing", neutral_landing])
        if gc_pads is not None:
            command.extend(["--gc-pads", Path(gc_pads).resolve()])
            if gc_check:
                command.extend(["--gc-check", "yes"])
        with tempfile.TemporaryDirectory(dir=report, prefix="session-") as tmp:
            if outfits is not None:
                from .outfit_pack import build
                pack = Path(tmp) / "outfits.bin"
                try:
                    build(Path(outfits), pack, game=Path(game))
                except ValueError as error:
                    raise Unavailable(f"Invalid Legacy outfit staging. {error}") from error
                command.extend(["--legacy-outfits", pack.resolve()])
            # Only this profile can reuse its cache. Ignore developer overrides
            # for draw scale, shaders and pacing in normal offline sessions.
            env = {k: v for k, v in os.environ.items() if not k.upper().startswith("S4_")}
            env["S4_PIPELINES"] = str(child(self.directory, "pipelines.bin").resolve())
            with log.open("xb") as out:
                try:
                    result = subprocess.run([str(a) for a in command], cwd=report,
                                            env=env, stdin=subprocess.DEVNULL, stdout=out,
                                            stderr=subprocess.STDOUT, creationflags=FLAGS, shell=False)
                except OSError as error:
                    raise Unavailable(f"Cannot start {target.name}. {error}") from error
        if result.returncode:
            with log.open("rb") as src:
                src.seek(max(0, log.stat().st_size - 16384))
                lines = src.read().decode("utf8", "replace").strip().splitlines()
            # The driver prints timing and audio statistics after most errors.
            summary = next((i for i, line in enumerate(lines) if "presents accepted" in line), len(lines))
            before = [line for line in lines[:summary] if line.strip()]
            fault = next((line for line in reversed(lines) if line.startswith(
                ("The save data was not written", "GameCube adapter unavailable", "stopped in frame"))),
                before[-1] if before else "")
            if not fault and os.name == "nt":
                fault = {
                    0xC0000135: "A required DLL was missing.",
                    0xC0000139: "A DLL did not provide a required entry point.",
                    0xC000007B: "Check that the player and its DLLs use the same architecture.",
                }.get(result.returncode & 0xFFFFFFFF, "")
            raise Unavailable(f"Local player stopped ({result.returncode}). {fault[:320]} See {log}")
        label = "All-aerial jump windows" if aerial_window else "Landing pilot"
        detail = f" {label} P1,P2 = {jump_windows}." if jump_windows is not None else ""
        if controls is not None:
            detail += " Saved controls requested for both seats."
        if tag_landing:
            detail += f" All-aerial timing P1,P2 = {saved_landing}."
        if auto_landing:
            detail += " Experimental auto landing requested."
        if dash is not None:
            detail += " Experimental initial dash requested."
        if gc_check:
            from .gc_summary import summary
            try:
                detail += " " + summary(log)
            except (OSError, ValueError) as error:
                raise Unavailable("GameCube observations unavailable. Check the local player report.") from error
        return f"Closed the {self.mode.title()} local preview.{detail} Report in {report.name}."

    def boot(self, game, native=NATIVE, *, outfits=None, diagnostic=None):
        if outfits is not None and self.mode != "legacy":
            raise Unavailable("Outfit staging is only available for an offline Legacy boot check.")
        self.check_title(game)
        image = native / "generated/image.bin"
        if diagnostic is None and trial_marker(child(native, "build")):
            raise Unavailable("Use --player-build and --check-player for a simulation trial.")
        target = native / "build/game" / ("headless" + EXT)
        # --full-route-build --peer-deps puts the same offline runner under
        # driver/. Keep the standalone target authoritative when present.
        if diagnostic is not None:
            target = diagnostic.resolve(native, image)
        elif not target.exists() and not target.is_symlink():
            target = native / "build/peers/driver" / target.name
        revision = diagnostic.revision if diagnostic is not None else None
        if not target.is_file() or not image.is_file():
            raise Unavailable("Build the native startup target with tools/build_game.py first.")
        folder = self.report("boot")
        (folder / "idle.txt").write_text("s4 input script 1\n0 1 gamecube none 0 0 0 0 0 0\n"
                                        "0 2 gamecube none 0 0 0 0 0 0\n", encoding="ascii")
        command = [target.resolve(), "--profile", self.mode, "--image", image.resolve(), "--game", Path(game).resolve(),
                   "--frames", 60, "--script", "idle.txt", "--log", "frames.txt"]
        if outfits is not None:
            from .outfit_pack import build
            # Temporary pack and saves stay private and cannot affect subsequent boots.
            with tempfile.TemporaryDirectory(dir=folder, prefix="outfits-") as tmp:
                pack = Path(tmp).resolve() / "outfits.bin"
                try:
                    summary = build(Path(outfits), pack, game=Path(game))
                except ValueError as error:
                    raise Unavailable(f"Invalid Legacy outfit staging. {error}") from error
                run([*command, "--legacy-outfits", pack,
                     "--saves", pack.parent / "saves"], cwd=folder, timeout=240)
                check_boot_trace(folder / "frames.txt", outfits=True, revision=revision)
            return (f"Legacy outfit diagnostic completed 60 frames. Validated {summary['fighters']} fighter(s) "
                    f"and {summary['tables']} tables. No costume selection, graphics or match verified.")
        run([*command, "--saves", child(self.directory, "saves").resolve()], cwd=folder, timeout=240)
        check_boot_trace(folder / "frames.txt", revision=revision)
        return f"Common engine startup passed using the {self.mode.title()} save folder. No graphics or match verified."


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", action="append", choices=PROFILES)
    parser.add_argument("--bin-dir", type=Path, default=SESSION)
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--rollback-check", action="store_true")
    actions.add_argument("--full-check", action="store_true")
    parser.add_argument("--player-build", action="append", metavar="NAME",
                        help="use a completed --player build in private/NAME for this launch")
    actions.add_argument("--check-player", type=Path, metavar="GAME",
                         help="verify the managed offline player without opening devices or writing saves")
    actions.add_argument("--boot-check", type=Path)
    actions.add_argument("--play-local", type=Path, metavar="GAME", help="offline window with separate profile saves")
    landing = parser.add_mutually_exclusive_group()
    landing.add_argument("--legacy-auto-landing", action="append", choices=("yes",),
                         help="shorter landing lag for all five aerials (offline Legacy default)")
    landing.add_argument("--legacy-stock-landing", action="count",
                         help="use original aerial landing lag in offline Legacy")
    landing.add_argument("--legacy-tag-landing", action="count", default=0,
                         help="use both saved control tags for all-aerial landing timing and jump buffers")
    landing.add_argument("--legacy-neutral-landing", action="append", choices=NEUTRAL_LANDING,
                         help="experimental offline neutral air timing per player, requires the pilot build")
    parser.add_argument("--legacy-stock-buffer", action="count",
                        help="disable the offline Legacy landing jump filter (default windows 0,0)")
    parser.add_argument("--legacy-movement", action="append", type=Path, metavar="FILE",
                        help="offline Legacy initial dash and jump timing from a private game/prepare.py file")
    parser.add_argument("--legacy-dash", action="append", type=Path, metavar="FILE",
                        help="offline Legacy initial dash speeds from a private game/prepare.py file")
    parser.add_argument("--legacy-run", action="append", choices=("yes",),
                        help="apply acceleration and run speed from --legacy-dash or --legacy-movement")
    parser.add_argument("--legacy-walk", action="append", choices=("yes",),
                        help="apply walking acceleration and speed from the same movement file")
    parser.add_argument("--legacy-traction", action="append", choices=("yes",),
                        help="apply shared ground friction from the same movement file")
    parser.add_argument("--legacy-air-drift", action="append", choices=("yes",),
                        help="apply horizontal air acceleration, speed cap and friction from the movement file")
    parser.add_argument("--legacy-fall-speed", action="append", choices=("yes",),
                        help="apply terminal and fast-fall speeds together without changing gravity")
    parser.add_argument("--legacy-jump-momentum", action="append", choices=("yes",),
                        help="apply horizontal jump impulse, carried ground speed and takeoff cap")
    parser.add_argument("--legacy-gravity", action="append", choices=("yes",),
                        help="apply gravity with matching full and short ground jump heights")
    window_options = parser.add_mutually_exclusive_group()
    window_options.add_argument("--legacy-jump-window", action="append", metavar="P1,P2",
                                help="offline Legacy nair filter, 0 to 10 ticks per player, overrides tag buffers")
    window_options.add_argument("--legacy-aerial-window", action="append", metavar="P1,P2",
                                help="offline Legacy filter for all five Luigi and Meta Knight aerials, 0 to 10 ticks")
    parser.add_argument("--legacy-jump-tags", action="append", nargs=2, metavar=("P1", "P2"),
                        help="offline Legacy pilot using each named player's saved buffer. Empty names are guests")
    parser.add_argument("--legacy-control-tags", action="append", nargs=2, metavar=("P1", "P2"),
                        help="offline Legacy only, map both seats from saved controls during fighter play")
    parser.add_argument("--legacy-jump-buttons", action="append", choices=JUMP_BUTTONS,
                        help="offline Legacy jump window button per seat, requires a window or tags")
    parser.add_argument("--gc-pads", type=Path, metavar="FILE", help="two calibrated ports for --play-local")
    parser.add_argument("--gc-check", action="count", default=0, help="show GameCube travel and reconnection totals")
    actions.add_argument("--4glory-check", dest="glory_check", type=Path, metavar="DIR",
                         help="check local extracted files against 4Glory setup for Vanilla only")
    parser.add_argument("--legacy-outfits", type=Path, metavar="DIR",
                        help="stage private outfits for one offline Legacy boot check or local preview")
    actions.add_argument("--connect", metavar="IP:PORT")
    actions.add_argument("--session", metavar="IP:PORT",
                         help="run a two-game peer simulation with synthetic controllers")
    parser.add_argument("--synthetic-pads", action="store_true",
                        help="poll changing synthetic controllers during --session")
    parser.add_argument("--port", type=port, default=51420)
    parser.add_argument("--slot", type=int, choices=[0, 1], default=0)
    args = parser.parse_args()
    if args.profile and len(args.profile) != 1:
        parser.error("Choose only one profile")
    args.profile = args.profile[0] if args.profile else "legacy"
    if args.legacy_stock_landing and (
            args.profile != "legacy" or args.play_local is None or args.legacy_stock_landing != 1):
        parser.error("Specify --legacy-stock-landing once with Legacy --play-local")
    windows = args.legacy_aerial_window or args.legacy_jump_window
    if args.legacy_tag_landing:
        if (args.legacy_tag_landing != 1 or not args.legacy_control_tags or not args.player_build
                or windows or args.legacy_stock_buffer):
            parser.error("--legacy-tag-landing requires --player-build and --legacy-control-tags without other buffers")
        if not args.legacy_jump_tags:
            args.legacy_jump_tags = args.legacy_control_tags
    if args.legacy_stock_buffer and (
            args.profile != "legacy" or args.play_local is None or args.legacy_stock_buffer != 1
            or windows or args.legacy_jump_tags or args.legacy_jump_buttons):
        parser.error("Specify --legacy-stock-buffer once with Legacy --play-local and no jump options")
    if args.legacy_auto_landing is not None and (
            args.profile != "legacy" or args.play_local is None or len(args.legacy_auto_landing) != 1):
        parser.error("--legacy-auto-landing yes requires Legacy --play-local and can only be specified once")
    if args.legacy_neutral_landing is not None and (
            args.profile != "legacy" or args.play_local is None or len(args.legacy_neutral_landing) != 1
            or args.legacy_auto_landing):
        parser.error("Choose one landing mode for Legacy --play-local")
    if args.legacy_movement is not None and (
            args.profile != "legacy" or args.play_local is None or len(args.legacy_movement) != 1 or args.legacy_dash):
        parser.error("Choose one movement file for Legacy --play-local")
    if args.legacy_dash is not None and (
            args.profile != "legacy" or args.play_local is None or len(args.legacy_dash) != 1):
        parser.error("--legacy-dash requires Legacy --play-local and one parameter file")
    for option in ("run", "walk", "traction", "air-drift", "fall-speed", "gravity", "jump-momentum"):
        selected = getattr(args, "legacy_" + option.replace("-", "_"))
        if selected and (len(selected) != 1 or not (args.legacy_dash or args.legacy_movement)):
            parser.error(f"--legacy-{option} yes requires a Legacy movement file and can only be specified once")
    if windows is not None and (
            args.profile != "legacy" or args.play_local is None or len(windows) != 1
            or not valid_jump_windows(windows[0])):
        parser.error("Specify one jump window with Legacy --play-local and a pair such as 0,10")
    if args.legacy_aerial_window and args.legacy_neutral_landing:
        parser.error("Use --legacy-jump-window with per-seat neutral landing")
    if args.legacy_jump_tags is not None and (
            args.profile != "legacy" or args.play_local is None or len(args.legacy_jump_tags) != 1
            or not valid_jump_tags(args.legacy_jump_tags[0])):
        parser.error("--legacy-jump-tags requires Legacy --play-local and two different tags or blank guests")
    if args.legacy_jump_buttons is not None and (
            len(args.legacy_jump_buttons) != 1 or not (windows or args.legacy_jump_tags)):
        parser.error("Specify --legacy-jump-buttons once with a jump window or --legacy-jump-tags")
    if args.legacy_control_tags is not None and (
            args.profile != "legacy" or args.play_local is None or len(args.legacy_control_tags) != 1
            or (args.legacy_jump_tags and args.legacy_jump_tags[0] != args.legacy_control_tags[0])
            or args.gc_check or not valid_jump_tags(args.legacy_control_tags[0])
            or not all(args.legacy_control_tags[0])):
        parser.error("--legacy-control-tags requires offline Legacy, matching seat order and no controller check")
    if args.gc_pads is not None and args.play_local is None:
        parser.error("--gc-pads requires --play-local")
    if args.gc_check > 1 or (args.gc_check and args.gc_pads is None):
        parser.error("use --gc-check once with --gc-pads and --play-local")
    if args.legacy_outfits is not None and (not (args.boot_check or args.play_local) or args.profile != "legacy"):
        parser.error("--legacy-outfits requires a Legacy --boot-check or --play-local")
    if args.synthetic_pads and args.session is None:
        parser.error("--synthetic-pads requires --session")
    if args.player_build and (len(args.player_build) != 1 or args.rollback_check or args.full_check
                              or any(x is not None for x in (args.connect, args.session, args.glory_check, args.boot_check))):
        parser.error("Specify one --player-build with the launcher, --play-local or --check-player.")
    if args.glory_check is not None:
        if args.profile != "vanilla":
            parser.error("--4glory-check requires --profile vanilla")
        from .glory import inspect
        report = inspect(args.glory_check)
        print(json.dumps(report, indent=2))
        if not report["file_check_passed"]:
            raise SystemExit(1)
        return
    client = Profile(args.profile, player_build=args.player_build[0]) if args.player_build else Profile(args.profile)
    if args.check_player is not None:
        print(client.check_player(args.check_player))
    elif args.rollback_check or args.full_check:
        print(client.rollback(args.bin_dir, args.full_check))
    elif args.play_local:
        pilot = jump_settings(args.profile, windows and windows[0],
                              args.legacy_jump_tags and args.legacy_jump_tags[0],
                              args.legacy_jump_buttons and args.legacy_jump_buttons[0])
        if args.legacy_aerial_window:
            pilot["aerial_window"] = True
        defaults = offline_defaults(args.profile)
        if not args.legacy_stock_buffer and not pilot and "jump_windows" in defaults:
            pilot["jump_windows"] = defaults["jump_windows"]
        if args.legacy_tag_landing:
            pilot["tag_landing"] = True
        elif not args.legacy_stock_landing and not args.legacy_neutral_landing and defaults.get("auto_landing"):
            pilot["auto_landing"] = True
        if args.legacy_movement:
            pilot["movement"] = args.legacy_movement[0]
        if args.legacy_neutral_landing:
            pilot["neutral_landing"] = args.legacy_neutral_landing[0]
        if args.legacy_dash:
            pilot["dash"] = args.legacy_dash[0]
        if args.legacy_run:
            pilot["run_speed"] = True
        if args.legacy_walk:
            pilot["walk_speed"] = True
        if args.legacy_traction:
            pilot["traction"] = True
        if args.legacy_air_drift:
            pilot["air_drift"] = True
        if args.legacy_fall_speed:
            pilot["fall_speed"] = True
        if args.legacy_jump_momentum:
            pilot["jump_momentum"] = True
        if args.legacy_gravity:
            pilot["gravity"] = True
        if args.gc_check:
            pilot["gc_check"] = True
        if args.legacy_control_tags:
            pilot["control_tags"] = args.legacy_control_tags[0]
        print(client.play_local(args.play_local, outfits=args.legacy_outfits, gc_pads=args.gc_pads, **pilot))
    elif args.boot_check:
        print(client.boot(args.boot_check, outfits=args.legacy_outfits))
    elif args.connect is not None or args.session is not None:
        import getpass
        invite = getpass.getpass("Private invite code: ")
        if args.session is not None:
            print(client.session(args.port, args.session, args.slot, invite, args.bin_dir,
                                 synthetic_pads=args.synthetic_pads))
        else:
            print(client.connect(args.port, args.connect, args.slot, invite, args.bin_dir))
    else:
        from .window import open_launcher
        open_launcher(client)


if __name__ == "__main__":
    try:
        main()
    except (Unavailable, OSError, ValueError) as exc:
        raise SystemExit(str(exc))
