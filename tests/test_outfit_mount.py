"""Compile the production content reader against synthetic title trees and outfit packs.

python -B tests/test_outfit_mount.py
Requires Clang with C++20. On Windows, use an x64 developer environment.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
from pathlib import Path
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
from test_outfit_pack import models, pack, resource, write


def run(*command, cwd):
    flags = (subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS) if os.name == "nt" else 0
    result = subprocess.run(command, cwd=cwd, capture_output=True, timeout=120, creationflags=flags,
                            env=dict(os.environ, TEMP=str(cwd), TMP=str(cwd), TMPDIR=str(cwd)))
    if result.returncode:
        raise AssertionError(result.stderr.decode("utf-8", "replace"))


def staging(root):
    files = models("fox")
    files["fighter/fox/model/body/c09/model.vbn"] = b"P" * 65535 + b"QR"
    files[pack.TABLE] = b"synthetic table"
    index = resource({key: (len(data), len(data)) for key, data in files.items()})
    for suffix in pack.LOCALES:
        write(root / "patch" / ("resource" + suffix), index)
        write(root / "patch" / ("data" + suffix) / pack.TABLE, files[pack.TABLE])
    for name, data in files.items():
        write(root / "patch/data" / name, data)


def title(folder, *, version=304, region="10144f00", update=True):
    for kind, ver in [("00050000", 0), ("0005000e", version)]:
        if ver and not update:
            return
        identity = kind + region
        root = folder / f"{identity}_v{ver}"
        xml = f"<app><title_id>{identity}</title_id><title_version>{ver:04x}</title_version></app>"
        write(root / "code/app.xml", xml.encode("ascii"))
        write(root / "code/cross_f.rpx", b"update program" if ver else b"base program")
        if ver:
            write(root / "content/patch/resource", b"stock index")
            write(root / "content/patch/update.bin", b"updated")
            write(root / "content/patch/data/fighter/fox/model/body/c08/model.nud", b"stock")
        else:
            write(root / "content/base-only.bin", b"A" * 65535 + b"BC")
            write(root / "content/patch/update.bin", b"superseded")


class Mount(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        root = Path(folder.name)
        cls.exe = root / ("mount.exe" if os.name == "nt" else "mount")
        obj = root / ("zstd.obj" if os.name == "nt" else "zstd.o")
        run("clang", "-c", ROOT / "third_party/zstd/zstddeclib.c", "-o", obj, cwd=root)
        run("clang++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I", ROOT / "runtime/ppc",
            HERE / "driver/outfit_mount.cpp", ROOT / "runtime/files/content.cpp", obj, "-o", cls.exe, cwd=root)
        staging(root / "staging")
        output = root / "valid.pack"
        result = pack.build(root / "staging", output)
        if result["fighters"] != 1 or result["tables"] != 4:
            raise AssertionError(result)
        cls.blob = output.read_bytes()

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.game = self.root / "title"
        self.pack = self.root / "overlay.pack"
        self.pack.write_bytes(self.blob)

    def check_both(self, expectation):
        archive = self.root / "test.wua"
        run(sys.executable, "-B", HERE / "os/make_wua.py", self.game, archive, cwd=self.root)
        for game in (self.game, archive):
            with self.subTest(game=game.name):
                run(self.exe, expectation, game, self.pack, cwd=self.root)

    def test_stock_title_routes(self):
        def check(root, expected, flat=False):
            archive = self.root / (root.name + ".wua")
            run(sys.executable, "-B", HERE / "os/make_wua.py", root, archive, cwd=self.root)
            for path in ([archive] if flat else [root, archive]):
                with self.subTest(route=path.name):
                    run(self.exe, "stock", path, expected, cwd=self.root)

        # A flat WUA without any title ID folders remains a supported format.
        flat = self.root / "flat"
        write(flat / "code/cross_f.rpx", b"flat")
        check(flat, "flat", flat=True)
        for mask in range(1, 8):
            root = self.root / f"layers-{mask}"
            for bit, kind, version in ((1, "00050000", 16), (2, "0005000E", 304), (4, "0005000C", 96)):
                if not mask & bit:
                    continue
                identity = kind + "10144F00"
                folder = root / f"{identity}_v{version}"
                write(folder / "code/app.xml", f"<app><title_id>{identity}</title_id></app>".encode())
                if bit == 4:
                    write(folder / "content/0010/dummy_content.txt", b"synthetic")
                else:
                    write(folder / "content/file", b"synthetic")
                    write(folder / "code/cross_f.rpx", b"update" if bit == 2 else b"base")
            check(root, "missing" if not mask & 1 else "update" if mask & 2 else "base")

    def test_separate_addon_index(self):
        def check(expected):
            archive = self.root / "game.wua"
            run(sys.executable, "-B", HERE / "os/make_wua.py", self.game, archive, cwd=self.root)
            for source in (archive, self.game):
                with self.subTest(source=source.name, expected=expected):
                    run(self.exe, "addons", source, expected, cwd=self.root)

        title(self.game)
        check("empty")
        folder = self.game / "0005000c10144f00_v96"
        write(folder / "code/app.xml",
              b"<app><title_id>0005000c10144f00</title_id><title_version>0060</title_version></app>")
        marker = folder / "content/001A/dummy_content.txt"
        write(folder / "content/0010/dummy_content.txt", b"x")
        write(marker, b"y" * 4096)
        check("both")
        for data in (b"", b"x" * 4097):
            marker.write_bytes(data)
            check("invalid")
        marker.write_bytes(b"x")
        write(marker.parent / "extra", b"x")
        check("invalid")

    def test_freeze_precedence_and_stock_reopen(self):
        title(self.game)
        self.check_both("accept")

    def test_manifest_packages(self):
        title(self.game)
        body = "data/fighter/fox/model/body/"
        files = {body+"c08/packed": b"body-eight", body+"c09/packed": b"P"*65535+b"QR",
                 "data/fighter/fox/model/gun/packed": b"shared",
                 "data/ui/replace/chr/chr_13/packed": b"pictures"}
        for locale in pack.LOCALES:
            files["data"+locale+"/param/packed"] = b"changed table"
            files["resource"+locale] = b"RF"+bytes(128)

        def compiled(entries, omit=None, magic=b"S4OUTF2\n"):
            names = [name for name in entries if name != omit]
            listing = bytearray(struct.pack("<4sI", b"\x01\x00PL", len(names)).ljust(128,b"\0"))
            for name in names:
                listing.extend(name.encode("ascii").ljust(128,b"\0"))
            blob = bytearray(magic+struct.pack(">I",len(entries)+1))
            for path, data in sorted({**entries,"patchlist": listing}.items()):
                name = ("patch/"+path).encode("ascii")
                blob.extend(struct.pack(">HI",len(name),len(data))+name+data)
            self.pack.write_bytes(blob)

        compiled(files)
        run(self.exe, "packed", self.game, self.pack, cwd=self.root)
        archive = self.root / "test.wua"
        run(sys.executable, "-B", HERE/"os/make_wua.py", self.game, archive, cwd=self.root)
        run(self.exe, "reject", archive, self.pack, cwd=self.root)
        for bad in (body+"c08/packed", "data(us_en)/param/packed", "resource(us_fr)",
                    "data/ui/replace/chr/chr_13/packed"):
            compiled({k:v for k,v in files.items() if k != bad})
            run(self.exe, "reject", self.game, self.pack, cwd=self.root)
        for bad in ("data/code/packed", body+"c07/packed",body+"c08/model.nud",
                    "data/fighter/other/model/gun/packed","data/fighter/fox/model/hat/c08/packed"):
            compiled({**files, bad:b"blocked"})
            run(self.exe, "reject", self.game, self.pack, cwd=self.root)
        compiled(files, omit=body+"c09/packed")
        run(self.exe, "reject", self.game, self.pack, cwd=self.root)
        compiled(files, magic=b"S4OUTF1\n")
        run(self.exe, "reject", self.game, self.pack, cwd=self.root)

        # Additional packages produced by the US outfit recipes.
        robot = "/fighter/robot/model/"
        cloud = "data/fighter/cloud/model/body/"
        portraits = "/ui/replace/append/chr/packed"
        regional = {**files, "data"+portraits: b"portraits"}
        for slot in ("c08", "c09"):
            regional["data"+robot+"body/"+slot+"/packed"] = b"robot"
            regional[cloud+slot+"/packed"] = b"cloud"
        regional[cloud+"l09/packed"] = b"odd low"
        for locale in pack.LOCALES:
            for part in ("gyro", "gyroholder"):
                regional["data"+locale+robot+part+"/packed"] = b"regional"
            if locale in ("(us_fr)", "(us_sp)"):
                regional["data"+locale+portraits] = b"local portraits"
        compiled(regional)
        run(self.exe, "packed", self.game, self.pack, cwd=self.root)
        for bad in ("data"+portraits, "data"+robot+"gyro/packed", "data"+robot+"gyroholder/packed",
                    "data"+robot+"body/c08/packed", cloud+"c08/packed", cloud+"c09/packed"):
            compiled({k:v for k,v in regional.items() if k != bad})
            run(self.exe, "reject", self.game, self.pack, cwd=self.root)
        for bad in ("data(us_en)"+portraits, "data(us_de)"+portraits,
                    "data(us_en)/fighter/fox/model/gyro/packed", "data(us_en)"+robot+"gun/packed",
                    "data(us_en)"+robot+"body/c08/packed", "data(us_fr)"+robot+"gyro/c08/packed",
                    "data(us_de)"+robot+"gyro/packed", body+"l09/packed"):
            compiled({**regional, bad:b"blocked"})
            run(self.exe, "reject", self.game, self.pack, cwd=self.root)
        compiled(regional, omit="data(us_fr)"+robot+"gyro/packed")
        run(self.exe, "reject", self.game, self.pack, cwd=self.root)
        regional[cloud+"l08/packed"] = regional.pop(cloud+"l09/packed")
        compiled(regional)
        run(self.exe, "reject", self.game, self.pack, cwd=self.root)

    def test_packer_to_native(self):
        from test_packed_outfits import packed_staging
        staging_dir = self.root / "layer"
        packed_staging(staging_dir, self.game)
        pack.build(staging_dir, self.pack, game=self.game)
        run(self.exe, "overlay", self.game, self.pack, staging_dir, cwd=self.root)

    def test_presentation_to_native(self):
        # Extend the presentation fixture to all US languages. Use its fake
        # fighter, recipes and table, but exercise the real writer and reader.
        with patch.object(sys, "path", [str(HERE / "presentation"), *sys.path]):
            import test_overlay as fx
        fake = fx.Game(self.root / "source")
        title(self.game)
        content = self.game / "0005000e10144f00_v304/content"
        region = f"({fx.REGION})"
        for lang in pack.LOCALES[1:]:
            for name in ("param/packed", "ui/replace/chr/chrn_11/packed"):
                key = f"data{region}/{name}"
                if (fake.patch / key).exists():
                    write(fake.patch / f"data{lang}" / name, (fake.patch / key).read_bytes())
            write(fake.patch / ("resource" + lang), (fake.patch / ("resource" + region)).read_bytes())
            write(fake.patch / f"data{lang}/ui/replace/chr/chrn_11/packed",
                  fx.package("ui/replace/chr/chrn_11/", {k:v for k,v in fake.foreign.items()
                             if k.startswith("ui/replace/chr/chrn_11/")})[0])
        names = [p.relative_to(fake.patch).as_posix() for p in fake.patch.rglob("*")
                 if p.is_file() and p.name != "patchlist" and region not in str(p)]
        from test_packed_outfits import listing
        write(fake.patch / "patchlist", listing(names))
        shutil.copytree(fake.patch, content / "patch", dirs_exist_ok=True)
        staging_dir = self.root / "layer"
        with patch.object(fx.overlay, "ProcessPoolExecutor", fx.Inline), \
                patch.object(fx.recolor, "recipes", lambda: fx.RECIPES), \
                patch.object(fx.tables, "with_new_slots", lambda data, recipes: fx.Overlay.table(data)):
            self.assertEqual(fx.overlay.main(["--game", str(fake.game), "--update", str(fake.update),
                                              "--out", str(staging_dir)]), 0)
        write(self.root / "fixture/tools/presentation/recolors.json", b'{"hero":[]}')
        with patch.object(pack, "ROOT", self.root / "fixture"):
            summary = pack.build(staging_dir, self.pack, game=self.game)
        self.assertEqual((summary["fighters"], summary["tables"]), (1, 4))
        run(self.exe, "overlay", self.game, self.pack, staging_dir, cwd=self.root)

    def test_no_update(self):
        title(self.game, update=False)
        self.check_both("reject")

    def test_other_region(self):
        title(self.game, region="10145000")
        self.check_both("reject")

    def test_other_update(self):
        title(self.game, version=303)
        self.check_both("reject")

    def test_file_directory_collision(self):
        title(self.game)
        write(self.game / "0005000e10144f00_v304/content/patch/data/param", b"collision")
        self.check_both("reject")

    def test_bad_packs(self):
        title(self.game)
        b = self.blob
        path = b"patch/data/fighter/fox/model/body/c09/model.nut"
        self.assertIn(path, b)
        for case, data in {
            "magic": b"!" + b[1:], "short": b[:-1], "extra": b + b"!", "count": b[:8] + bytes(4) + b[12:],
            "path": b[:12] + struct.pack(">H", 513) + b[14:],
            "size": b[:14] + struct.pack(">I", 0xffffffff) + b[18:],
            "traversal": b.replace(path, path.replace(b"fox", b"../")),
            "missing pair": b.replace(path, path.replace(b"c09", b"c10")),
            "duplicate": b.replace(path, path.replace(b"model.nut", b"model.nud")),
            "unsorted": b.replace(path, path.replace(b"model.nut", b"model.aaa")),
            "locale": b.replace(b"patch/resource(us_fr)", b"patch/resource(us_zz)"),
        }.items():
            with self.subTest(case=case):
                self.pack.write_bytes(data)
                run(self.exe, "reject", self.game, self.pack, cwd=self.root)


if __name__ == "__main__":
    unittest.main()
