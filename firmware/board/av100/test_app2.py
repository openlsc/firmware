#!/usr/bin/env python3
"""Tests for app2.py and compose.py. Run: python3 -m unittest -v test_app2

All tests but one are synthetic (no stock content). ComposeStockTests runs compose.py end to end and needs the owner's
own stock backup: set OPENLSC_AV100_PARTITIONS to the directory with SPL.bin ... AK_CONFIG.bin (as for compose.py
--partitions); without it the test is skipped. It uses stand-in ARM ELF files for the programs, so no build is needed."""
import contextlib
import io
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import app2
import compose

LZ4_MAGIC = bytes.fromhex("02214c18")


def make_image(files, params="05020204001e0004", rootfs=2048, check=True, align=True):
    """files: [(name, type, payload)]; the '#' entry gets a check line, as stock does."""
    hdr = b"S\n%d\n" % rootfs
    body = b""
    for name, t, blob in files:
        hdr += b"[" + name.encode() + b"]" + t.encode() + b"\n"
        if t == "#" and check:
            hdr += b"?\n" + blob[:4]
        hdr += b"%d\n" % len(blob)
        body += blob
    hdr += b"E\nv\n" + bytes.fromhex(params) + b"e\n"
    fill = -len(hdr) % 4 if align else 0     # newline filler after the S line, as app2.pack does
    hdr = hdr.replace(b"S\n%d\n" % rootfs, b"S\n%d\n" % rootfs + b"\n" * fill, 1)
    out = hdr + body
    out += bytes(-len(out) % app2.SECTOR)
    return out + b"\xff" * (app2.PART_SIZE - len(out))


FILES = [("tune.conf", "", b"T" * 1000), ("a.ko", "&", b"\x7fELF" + b"k" * 300),       # sizes 4-aligned, as stock
         ("app_fast", "*", b"\x7fELF" + b"x" * 5000), ("ramfs4.cpio.lz4", "#", LZ4_MAGIC + b"z" * 7777)]


class ParseTests(unittest.TestCase):
    def test_layout_and_types(self):
        img = make_image(FILES)
        man, data = app2.parse(img)
        self.assertEqual([(e["name"], e["type"]) for e in man["files"]], [(n, t) for n, t, _ in FILES])
        self.assertEqual(man["files"][3]["check"], LZ4_MAGIC.hex())
        offs, end = app2.layout(man, data)
        for (n, t, blob), off in zip(FILES, offs):
            self.assertEqual(img[off:off + len(blob)], blob)
        self.assertEqual(app2.check(img, man, data), [])

    def test_header_round_trip(self):
        img = make_image(FILES)
        man, data = app2.parse(img)
        self.assertEqual(app2.header(man), img[:data])

    def test_rejects_bad_check_bytes(self):
        img = bytearray(make_image(FILES))
        man, data = app2.parse(bytes(img))
        off = app2.layout(man, data)[0][3]
        img[off] ^= 0xff
        self.assertTrue(any("check bytes" in p for p in app2.check(bytes(img), man, data)))

    def test_rejects_dirty_tail(self):
        img = bytearray(make_image(FILES))
        img[-1] = 0
        man, data = app2.parse(bytes(img))
        self.assertTrue(any("tail" in p for p in app2.check(bytes(img), man, data)))

    def test_rejects_params_out_of_range(self):
        img = make_image(FILES, params="0b020204")
        man, data = app2.parse(img)
        self.assertTrue(any("params" in p for p in app2.check(img, man, data)))

    def test_rejects_missing_start_and_too_many_files(self):
        with self.assertRaises(app2.FormatError):
            app2.parse(b"X\n" + make_image(FILES)[2:])
        many = [("f%d.ko" % i, "&", b"k") for i in range(31)] + [FILES[3]]
        with self.assertRaises(app2.FormatError):
            app2.parse(make_image(many))

    def test_config_entries_take_no_space(self):
        img = make_image(FILES[:1] + [("cfg.conf", "@", b"")] + FILES[1:])
        man, data = app2.parse(img)
        offs, _ = app2.layout(man, data)
        self.assertIsNone(offs[1])
        self.assertEqual(offs[2], data + 1000)


class PackTests(unittest.TestCase):
    def test_unpack_pack_is_byte_identical_and_resizes(self):
        img = make_image(FILES)
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "in.bin").write_bytes(img)
            app2.unpack(t / "in.bin", t / "u")
            app2.pack(t / "u", t / "out.bin")
            self.assertEqual((t / "out.bin").read_bytes(), img)
            (t / "u/files/ramfs4.cpio.lz4").write_bytes(LZ4_MAGIC + b"n" * 12)
            app2.pack(t / "u", t / "small.bin")
            self.assertEqual((t / "small.bin").read_bytes(), make_image(FILES[:3] + [("ramfs4.cpio.lz4", "#", LZ4_MAGIC + b"n" * 12)]))

    def test_pack_refuses_oversize(self):
        img = make_image(FILES)
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "in.bin").write_bytes(img)
            app2.unpack(t / "in.bin", t / "u")
            (t / "u/files/app_fast").write_bytes(b"x" * app2.PART_SIZE)
            with self.assertRaises(app2.FormatError):
                app2.pack(t / "u", t / "out.bin")
            self.assertFalse((t / "out.bin").exists())


class TrailerTests(unittest.TestCase):
    def test_pack_keeps_the_signature_trailer_erased(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "in.bin").write_bytes(make_image(FILES))
            app2.unpack(t / "in.bin", t / "u")
            used = app2.pack(t / "u", t / "a.bin")
            grow = app2.PART_SIZE - app2.SIGN_TRAILER - used   # fills the room exactly
            blob = (t / "u/files/app_fast").read_bytes()
            (t / "u/files/app_fast").write_bytes(blob + b"x" * (grow - grow % 4))
            app2.pack(t / "u", t / "b.bin")
            self.assertEqual((t / "b.bin").read_bytes()[-app2.SIGN_TRAILER:], b"\xff" * app2.SIGN_TRAILER)
            (t / "u/files/app_fast").write_bytes(blob + b"x" * (grow + 4))
            with self.assertRaises(app2.FormatError):
                app2.pack(t / "u", t / "c.bin")

    def test_signed_tail_accepted_dirty_tail_before_it_not(self):
        img = bytearray(make_image(FILES))
        img[-app2.SIGN_TRAILER:] = b"AKSG\x01" + bytes(app2.SIGN_TRAILER - 5)
        man, data = app2.parse(bytes(img))
        self.assertEqual(app2.check(bytes(img), man, data), [])
        img[-app2.SIGN_TRAILER - 1] = 0
        self.assertTrue(any("tail" in p for p in app2.check(bytes(img), man, data)))


class AlignTests(unittest.TestCase):
    def test_pack_pads_header_to_keep_payloads_aligned(self):
        img = make_image(FILES)
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "in.bin").write_bytes(img)
            app2.unpack(t / "in.bin", t / "u")
            fills = set()
            for extra in range(1, 5):   # header lengths in every residue mod 4
                (t / "u/files/ramfs4.cpio.lz4").write_bytes(LZ4_MAGIC + b"n" * (10 ** extra))
                app2.pack(t / "u", t / "out.bin")
                out = (t / "out.bin").read_bytes()
                man, data = app2.parse(out)
                self.assertEqual(data % 4, 0)
                fills.add(man.get("fill", 0))
            self.assertGreater(len(fills), 1)
            self.assertEqual(app2.check(out, man, data), [])
            self.assertTrue(all(o % 4 == 0 for o in app2.layout(man, data)[0]))

    def test_unaligned_payload_is_flagged(self):
        files = [("odd.conf", "", b"T" * 1001)] + FILES[1:]
        img = make_image(files)
        man, data = app2.parse(img)
        self.assertTrue(any("unaligned" in p for p in app2.check(img, man, data)))


def fake_arm_elf(path, size=4096):
    """A minimal static 32-bit little-endian ARM executable header (one PT_LOAD, no PT_INTERP): what compose.py's
    check_binary accepts. Not runnable; a stand-in for the image's programs."""
    eh = struct.pack("<4sBBBB8xHHIIIIIHHHHHH", b"\x7fELF", 1, 1, 1, 0, 2, 40, 1, 0x8000, 52, 0, 0x5000000, 52, 32, 1,
                     0, 0, 0)
    ph = struct.pack("<IIIIIIII", 1, 0, 0x8000, 0x8000, size, size, 5, 0x1000)
    Path(path).write_bytes((eh + ph).ljust(size, b"\0"))
    return path


@unittest.skipUnless(os.environ.get("OPENLSC_AV100_PARTITIONS"), "set OPENLSC_AV100_PARTITIONS to the stock partitions")
@unittest.skipUnless(shutil.which("lz4"), "needs the lz4 command")
class ComposeStockTests(unittest.TestCase):
    def test_compose_end_to_end(self):
        here = Path(__file__).resolve().parent
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            bins = {n: fake_arm_elf(t / n) for n in ("ak_rtsp", "hbfeed", "osl", "camera-relay", "openlsc-verify")}
            (t / "fsck").mkdir()
            for n in ("fsck.fat", "fsck.exfat"):
                fake_arm_elf(t / "fsck" / n)
            out = t / "out"
            subprocess.run([sys.executable, "-I", str(here / "compose.py"), "--partitions", os.environ["OPENLSC_AV100_PARTITIONS"],
                            "--ak-rtsp", str(bins["ak_rtsp"]), "--hbfeed", str(bins["hbfeed"]), "--osl", str(bins["osl"]),
                            "--relay", str(bins["camera-relay"]), "--verify", str(bins["openlsc-verify"]),
                            "--fsck", str(t / "fsck"), "--out", str(out)], check=True, stdout=subprocess.DEVNULL)
            parts = {n: (Path(os.environ["OPENLSC_AV100_PARTITIONS"]) / f"{n}.bin").read_bytes() for n in compose.HASHED_PARTS}
            version = compose.stock_version(parts)
            self.assertTrue((out / "card-rehearsal/test_shell/go").is_file())
            if not compose.STOCK_VERSIONS[version]["flash"]:
                self.assertEqual(sorted(p.name for p in out.iterdir()), ["MANIFEST.txt", "card-rehearsal"])
                return
            img = (out / "APP2.bin").read_bytes()
            self.assertEqual(len(img), app2.PART_SIZE)
            man, data = app2.parse(img)
            self.assertEqual(app2.check(img, man, data), [])
            offs, _ = app2.layout(man, data)
            ramfs = next(img[o:o + e["size"]] for e, o in zip(man["files"], offs) if e["name"] == compose.RAMFS)
            ents = {e["name"]: e for e in compose.newc_read(compose.lz4(["-d", "-c"], ramfs))}
            for name in ("usr/bin/ak_rtsp", "usr/bin/hbfeed", "usr/bin/osl", "usr/bin/camera-relay", "usr/bin/openlsc-verify",
                         "usr/bin/openlsc-ota", "sbin/fsck.fat", "sbin/fsck.exfat", "etc/openlsc/image", "etc/openlsc/rescue.md5"):
                self.assertIn(name, ents)
            for name in compose.REMOVE:
                self.assertNotIn(name, ents)
            self.assertEqual(ents["bin/main.sh"]["data"], (here / "overlay/bin/main.sh").read_bytes())
            self.assertNotIn("etc/openlsc/release.pub", ents)  # no --ota-pub: no network update key in the image
            self.assertEqual(len(ents["etc/openlsc/rescue.md5"]["data"].splitlines()), len(list((here / "rescue").glob("*.sh"))))
            self.assertEqual(len((out / "CONFIG.bin").read_bytes()), 0x20000)
            self.assertEqual(len((out / "flash-full.bin").read_bytes()), 8 << 20)
            go = (out / "card-flash/test_shell/go").read_text()
            self.assertNotIn("@", go.replace("$@", ""))


class StockVersionTests(unittest.TestCase):
    """compose.stock_version on synthetic partitions: every partition of one entry matches, or the run is refused."""
    NAMES = ("APP2", "KERNEL", "SPL", "DTB")

    def setUp(self):
        self.parts = {v: {n: f"{v}-{n}".encode() for n in self.NAMES} for v in ("0xA", "0xB")}
        table = {v: {"flash": v == "0xA", "sha": {n: compose.sha(b) for n, b in p.items()}} for v, p in self.parts.items()}
        self.saved = compose.STOCK_VERSIONS
        compose.STOCK_VERSIONS = {"0x061033": table["0xA"], "0x061042": table["0xB"]}
        self.addCleanup(setattr, compose, "STOCK_VERSIONS", self.saved)

    def test_each_version_is_recognised(self):
        self.assertEqual(compose.stock_version(self.parts["0xA"]), "0x061033")
        self.assertEqual(compose.stock_version(self.parts["0xB"]), "0x061042")

    def test_mixed_versions_refused(self):
        mixed = dict(self.parts["0xA"], KERNEL=self.parts["0xB"]["KERNEL"])
        with self.assertRaisesRegex(SystemExit, "different stock versions"):
            compose.stock_version(mixed)

    def test_unknown_partition_named(self):
        odd = dict(self.parts["0xB"], DTB=b"other")
        with self.assertRaisesRegex(SystemExit, r"DTB\.bin does not match any verified stock dump"):
            compose.stock_version(odd)


@unittest.skipUnless(shutil.which("lz4"), "needs the lz4 command")
class ComposeSyntheticStockTests(unittest.TestCase):
    """compose.py end to end on a synthetic stock (no vendor content): the outputs each stock version gets."""

    @classmethod
    def make_stock(cls, d, tag, app_swver):
        """A stock backup in d whose etc/app_swver is app_swver; returns the SHA-256s that identify it."""
        d.mkdir()
        overlay = compose.HERE / "overlay"
        dirs = {str(q) for p in overlay.rglob("*") if p.is_file() for q in p.relative_to(overlay).parents if str(q) != "."}
        files = {n: b"stock " + n.encode() for n in compose.REMOVE | {"bin/main.sh", "sbin/reboot"}}
        files["etc/app_hwver"] = b"0x070000\n"
        files["etc/app_swver"] = app_swver.encode() + b"\n"
        for n in ("bin/app_boot", "bin/app_media"):  # removed from the image: the rebuilt initrd must not outgrow the stock one
            files[n] = os.urandom(500_000)
        ents = [compose.entry(n, b"", 0o40755, i) for i, n in enumerate(sorted(dirs), 1)]
        ents += [compose.entry(n, b, 0o100755, len(ents) + i) for i, (n, b) in enumerate(sorted(files.items()), 1)]
        ramfs = compose.lz4(["-l", "-12", "-c"], compose.newc_write(ents))
        img = make_image(FILES[:3] + [(compose.RAMFS, "#", ramfs)])
        for n, _, size in compose.PARTS:
            blob = img if n == "APP2" else (b"AK3918AV100N_V1 " if n == "SPL" else b"") + f"{tag} {n}".encode()
            (d / f"{n}.bin").write_bytes(blob.ljust(size, b"\0"))
        return {n: compose.sha((d / f"{n}.bin").read_bytes()) for n in compose.HASHED_PARTS}

    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.t = Path(tmp.name)
        cls.flash_dir, cls.rehearsal_dir = cls.t / "flash", cls.t / "rehearsal"
        cls.table = {"0x061033": {"flash": True, "sha": cls.make_stock(cls.flash_dir, "A", "0x061033")},
                     "0x061042": {"flash": False, "sha": cls.make_stock(cls.rehearsal_dir, "B", "0x061042")}}
        for n in ("ak_rtsp", "hbfeed", "osl", "camera-relay", "openlsc-verify"):
            fake_arm_elf(cls.t / n)
        (cls.t / "fsck").mkdir()
        for n in ("fsck.fat", "fsck.exfat"):
            fake_arm_elf(cls.t / "fsck" / n)

    def compose(self, parts, table, name):
        out = self.t / name
        argv = ["compose.py", "--partitions", str(parts), "--ak-rtsp", str(self.t / "ak_rtsp"), "--hbfeed", str(self.t / "hbfeed"),
                "--osl", str(self.t / "osl"), "--relay", str(self.t / "camera-relay"), "--verify", str(self.t / "openlsc-verify"),
                "--fsck", str(self.t / "fsck"), "--out", str(out)]
        with mock.patch.object(sys, "argv", argv), mock.patch.object(compose, "STOCK_VERSIONS", table), \
                contextlib.redirect_stdout(io.StringIO()):
            compose.main()
        return out

    def test_flash_version_gets_the_flash_outputs_and_the_restore_files(self):
        out = self.compose(self.flash_dir, self.table, "out-flash")
        self.assertEqual(sorted(p.name for p in out.iterdir()),
                         ["APP2.bin", "CONFIG.bin", "MANIFEST.txt", "card-flash", "card-rehearsal", "flash-full.bin", "layout.txt", "ramfs"])
        self.assertEqual(len((out / "flash-full.bin").read_bytes()), 8 << 20)
        self.assertEqual(sorted(p.name for p in (out / "card-rehearsal/openlsc").iterdir()), ["app2-stock.bin", "rescue-restore-stock.sh"])
        self.assertRegex((out / "card-rehearsal/rehearsal/rescue.md5").read_text(), r"^[0-9a-f]{32}  restore-stock\.sh$")

    def test_rehearsal_only_version_gets_the_rehearsal_card_alone(self):
        out = self.compose(self.rehearsal_dir, self.table, "out-rehearsal")
        self.assertEqual(sorted(p.name for p in out.iterdir()), ["MANIFEST.txt", "card-rehearsal"])
        self.assertEqual(sorted(p.name for p in (out / "card-rehearsal").iterdir()), ["rehearsal", "test_shell"])  # no openlsc/
        allow = (out / "card-rehearsal/rehearsal/rescue.md5").read_text()
        self.assertTrue(allow.strip())  # the rehearsal's go refuses an empty payload
        self.assertIsNone(re.search(r"[0-9a-fA-F]{32}", allow))  # and no restore script is allowed to run
        self.assertIn(" rescue.md5\n", (out / "card-rehearsal/rehearsal/MD5SUMS").read_text())
        self.assertIn("rehearsal only", (out / "MANIFEST.txt").read_text())

    def test_app_swver_must_match_the_partitions(self):
        wrong = self.t / "wrong"  # partitions registered as 6.10.42 whose initrd says 6.10.33
        table = {"0x061042": {"flash": False, "sha": self.make_stock(wrong, "C", "0x061033")}}
        with self.assertRaisesRegex(SystemExit, "etc/app_swver is 0x061033"):
            self.compose(wrong, table, "out-wrong")
        self.assertFalse((self.t / "out-wrong").exists())


class OtaPubTests(unittest.TestCase):
    """compose.release_pub: the public key is taken, the secret key (same 64 hex digits) is told by name and mode."""
    def key(self, d, name, mode, text="ab" * 32 + "\n"):
        p = Path(d) / name
        p.write_text(text)
        p.chmod(mode)
        return p

    def test_public_key_accepted(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(compose.release_pub(self.key(d, "own.pub", 0o644)), b"ab" * 32 + b"\n")

    def test_secret_key_refused_by_name_and_by_mode(self):
        with tempfile.TemporaryDirectory() as d:
            for name, mode in (("own.key", 0o600), ("own.key", 0o644), ("own.pub", 0o600), ("own.pub", 0o400)):
                with self.assertRaises(SystemExit) as e:
                    compose.release_pub(self.key(d, name, mode))
                self.assertIn("SECRET key", str(e.exception))
                self.assertNotIn("abab", str(e.exception))

    def test_not_a_key_refused(self):
        with tempfile.TemporaryDirectory() as d:
            for text in ("not a key\n", "ab" * 32, "AB" * 32 + "\n", "ab" * 33 + "\n"):
                with self.assertRaises(SystemExit) as e:
                    compose.release_pub(self.key(d, "own.pub", 0o644, text))
                self.assertIn("not a public key", str(e.exception))


class NewcTests(unittest.TestCase):
    def test_round_trip(self):
        ents = [compose.entry("bin", b"", 0o40755, 1), compose.entry("bin/x", b"abc", 0o100755, 2),
                compose.entry("bin/l", b"x", 0o120777, 3)]
        back = compose.newc_read(compose.newc_write(ents))
        self.assertEqual([(e["name"], e["data"], e["mode"]) for e in back], [(e["name"], e["data"], e["mode"]) for e in ents])


if __name__ == "__main__":
    unittest.main()
