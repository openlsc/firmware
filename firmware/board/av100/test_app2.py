#!/usr/bin/env python3
"""Tests for app2.py and compose.py. Run: python3 -m unittest -v test_app2

All tests but one are synthetic (no stock content). ComposeStockTests runs compose.py end to end and needs the owner's
own stock backup: set OPENLSC_AV100_PARTITIONS to the directory with SPL.bin ... AK_CONFIG.bin (as for compose.py
--partitions); without it the test is skipped. It uses stand-in ARM ELF files for the programs, so no build is needed."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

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
            self.assertEqual(ents["etc/openlsc/release.pub"]["data"], (compose.REPO / "keys/release-ed25519.pub").read_bytes())
            self.assertEqual(len(ents["etc/openlsc/rescue.md5"]["data"].splitlines()), len(list((here / "rescue").glob("*.sh"))))
            self.assertEqual(len((out / "CONFIG.bin").read_bytes()), 0x20000)
            self.assertEqual(len((out / "flash-full.bin").read_bytes()), 8 << 20)
            go = (out / "card-flash/test_shell/go").read_text()
            self.assertNotIn("@", go.replace("$@", ""))


class NewcTests(unittest.TestCase):
    def test_round_trip(self):
        ents = [compose.entry("bin", b"", 0o40755, 1), compose.entry("bin/x", b"abc", 0o100755, 2),
                compose.entry("bin/l", b"x", 0o120777, 3)]
        back = compose.newc_read(compose.newc_write(ents))
        self.assertEqual([(e["name"], e["data"], e["mode"]) for e in back], [(e["name"], e["data"], e["mode"]) for e in ents])


if __name__ == "__main__":
    unittest.main()
