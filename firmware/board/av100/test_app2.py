#!/usr/bin/env python3
"""Tests for app2.py, compose.py, rescue_binding.py and own_risk_card.py. Run: python3 -m unittest -v test_app2

All tests but one are synthetic (no stock content). ComposeStockTests runs compose.py end to end and needs the owner's
own stock backup: set OPENLSC_AV100_PARTITIONS to the directory with SPL.bin ... AK_CONFIG.bin (as for compose.py
--partitions); without it the test is skipped. It uses stand-in ARM ELF files for the programs, so no build is needed."""
import contextlib
import hashlib
import importlib.util
import io
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

import app2
import compose
import own_risk_card
import rescue_binding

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
            self.assertNotIn("etc/openlsc/release.pub", ents)  # no --ota-pub: no network update key in the image
            self.assertEqual(len(ents["etc/openlsc/rescue.md5"]["data"].splitlines()), len(list((here / "rescue").glob("*.sh"))))
            self.assertEqual(len((out / "CONFIG.bin").read_bytes()), 0x20000)
            self.assertEqual(len((out / "flash-full.bin").read_bytes()), 8 << 20)
            go = (out / "card-flash/test_shell/go").read_text()
            self.assertNotIn("@", go.replace("$@", ""))


def synthetic_stock(d, version, tuning=("216-15fps-mo.conf",)):
    """A made-up stock backup compose.py accepts once compose.STOCK names it. Returns that STOCK."""
    rnd = random.Random(version)
    dirs = ["bin", "sbin", "usr", "usr/bin", "etc"] + sorted({os.path.dirname(str(p.relative_to(compose.HERE / "overlay")))
            for p in (compose.HERE / "overlay").rglob("*") if p.is_file()})
    ents = [compose.entry(n, b"", 0o40755, i + 1) for i, n in enumerate(dict.fromkeys(dirs))]
    files = dict.fromkeys(sorted(compose.REMOVE), b"#!stock\n")
    files.update({"bin/main.sh": b"stock main", "sbin/reboot": b"stock reboot", "etc/app_hwver": b"0x070000\n",
                  "bin/app_media": rnd.randbytes(600_000)})       # room for what compose.py adds
    ents += [compose.entry(n, b, 0o100755, 100 + i) for i, (n, b) in enumerate(files.items())]
    ramfs = compose.lz4(["-l", "-c"], compose.newc_write(ents))
    img = make_image([(n, "", b"T" * 1000) for n in tuning] + FILES[1:3] + [("ramfs4.cpio.lz4", "#", ramfs)])
    d.mkdir()
    for n, _, size in compose.PARTS:
        start = {"SPL": b"AK3918AV100N_V1 ", "KERNEL": b"\x27\x05\x19\x56", "DTB": b"\xd0\x0d\xfe\xed"}.get(n, b"")
        blob = img if n == "APP2" else (start + n.encode() + version.encode()).ljust(size, b"\xff")
        (d / f"{n}.bin").write_bytes(blob)
    return {n: compose.sha((d / f"{n}.bin").read_bytes()) for n in ("APP2", "KERNEL", "SPL", "DTB")}


def run_compose(t, parts, stock, out):
    """compose.main() with stand-in programs, accepting the synthetic stock."""
    argv = ["compose.py", "--partitions", str(parts), "--fsck", "", "--out", str(out)]
    for opt, n in (("--ak-rtsp", "ak_rtsp"), ("--hbfeed", "hbfeed"), ("--osl", "osl"), ("--relay", "relay"), ("--verify", "verify")):
        argv += [opt, str(fake_arm_elf(t / n))]
    with mock.patch.object(compose, "STOCK", stock), mock.patch.object(sys, "argv", argv), \
            contextlib.redirect_stdout(io.StringIO()):
        compose.main()


def md5(b):
    return hashlib.md5(b).hexdigest()


class RestoreScriptTests(unittest.TestCase):
    def test_6_10_33_script_is_the_one_already_on_cameras(self):
        # Images built before issue #24 allow exactly these bytes; a card made today must still work with them.
        blob = rescue_binding.render("restore-stock.sh", (compose.HERE / "rescue/restore-stock.sh").read_bytes(),
                                     "9be8aea4b368995c78a1b31ebd196dec")
        self.assertEqual(md5(blob), "7131fded2a822ba4ca34beaccf46faa1")

    def test_own_risk_script_is_unchanged(self):
        # Every image allows these bytes. After a change, cameras in use refuse a card made from this checkout, and
        # own_risk_card.py needs --build to make one: change this MD5 only when the script had to change.
        self.assertEqual(md5((compose.HERE / "rescue/flash-own-risk.sh").read_bytes()), "817aed7438728696be70d945fd91f7d1")

    def test_unknown_placeholder_refused(self):
        with self.assertRaises(SystemExit):
            rescue_binding.render("x.sh", b"A=@STOCK_MD5@ B=@OTHER@\n", "0" * 32)


class TuningTests(unittest.TestCase):
    MAIN = (compose.HERE / "overlay/bin/main.sh").read_bytes()

    def refused(self, names, why, main=MAIN):
        with self.assertRaises(SystemExit) as e:
            compose.check_tuning(names, main)
        self.assertIn(why, str(e.exception))

    def test_the_one_main_sh_uses(self):
        compose.check_tuning(["a.ko", "216-15fps-mo.conf", "app_fast"], self.MAIN)

    def test_missing_several_or_renamed(self):
        self.refused(["a.ko"], "0 ISP tuning files")
        self.refused(["216-15fps-mo.conf", "216-15fps-mo_0702.conf"], "2 ISP tuning files")
        self.refused(["216-15fps-mo.conf", "216-15fps-mo.conf"], "2 ISP tuning files")
        self.refused(["216-15fps-mo_0702.conf"], "main.sh uses 216-15fps-mo.conf")
        self.refused(["216-15fps-mo.conf"], "main.sh uses none", b"#!/bin/sh\n")


@unittest.skipUnless(shutil.which("lz4"), "needs the lz4 command")
class RescueBindingTests(unittest.TestCase):
    """compose.py end to end on two made-up stock versions: the image, its restore script and the backup agree."""
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.t = Path(cls.tmp.name)
        cls.stock, cls.md5 = {}, {}
        for v in ("v1", "v2"):
            cls.stock[v] = synthetic_stock(cls.t / v, v)
            cls.md5[v] = md5((cls.t / v / "APP2.bin").read_bytes())
            run_compose(cls.t, cls.t / v, cls.stock[v], cls.t / f"out-{v}")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_each_version_gets_its_own_restore_script(self):
        self.assertNotEqual(self.md5["v1"], self.md5["v2"])
        for v in ("v1", "v2"):
            out = self.t / f"out-{v}"
            allow = rescue_binding.image_file((out / "APP2.bin").read_bytes(), "etc/openlsc/rescue.md5").decode()
            for card in ("card-flash", "card-rehearsal"):
                script = (out / card / "openlsc/rescue-restore-stock.sh").read_bytes()
                self.assertIn(b"\nSTOCK_MD5=" + self.md5[v].encode() + b"\n", script)
                self.assertIn(f"{md5(script)}  restore-stock.sh\n", allow)
                self.assertEqual(md5((out / card / "openlsc/app2-stock.bin").read_bytes()), self.md5[v])

    def card(self, name="card-flash"):
        d = Path(tempfile.mkdtemp(dir=self.t)) / name
        shutil.copytree(self.t / "out-v1" / name, d)
        return d

    def test_every_mismatch_is_refused(self):
        img = (self.t / "out-v1/APP2.bin").read_bytes()
        other = self.t / "out-v2"
        rescue_binding.check_card(img, self.card(), self.md5["v1"])
        for card, name, blob, why in (
                ("card-flash", "openlsc/rescue-restore-stock.sh", None, "rescue scripts are not the ones"),
                ("card-flash", "openlsc/rescue-restore-stock.sh", (other / "card-flash/openlsc/rescue-restore-stock.sh").read_bytes(), "rescue scripts are not the ones"),
                ("card-flash", "openlsc/rescue-extra.sh", b"#!/bin/sh\n", "rescue scripts are not the ones"),
                ("card-flash", "openlsc/app2-stock.bin", (other / "card-flash/openlsc/app2-stock.bin").read_bytes(), "openlsc/app2-stock.bin is another file"),
                ("card-flash", "openlsc/app2-stock.bin", None, "is missing"),
                ("card-flash", "flash/app2-stock.bin", b"x", "flash/app2-stock.bin is another file"),
                ("card-flash", "flash/app2-candidate.bin", (other / "APP2.bin").read_bytes(), "is another image"),
                ("card-flash", "test_shell/go", (other / "card-flash/test_shell/go").read_bytes(), "made for another stock APP2"),
                ("card-rehearsal", "rehearsal/rescue.md5", b"", "allowlist is not the image's")):
            with self.subTest(name=name, why=why):
                d = self.card(card)
                (d / name).unlink(missing_ok=True) if blob is None else (d / name).write_bytes(blob)
                with self.assertRaises(SystemExit) as e:
                    rescue_binding.check_card(img, d, self.md5["v1"])
                self.assertIn(why, str(e.exception))
        with self.assertRaises(SystemExit) as e:      # a consistent card, but for another camera's backup
            rescue_binding.check_card((other / "APP2.bin").read_bytes(), other / "card-flash", self.md5["v1"])
        self.assertIn("made for another stock APP2", str(e.exception))
        with self.assertRaises(SystemExit) as e:      # no allowlist: the stock image itself
            rescue_binding.check_card((self.t / "v1/APP2.bin").read_bytes(), self.card(), self.md5["v1"])
        self.assertIn("no etc/openlsc/rescue.md5", str(e.exception))

    def test_compose_writes_nothing_when_the_chain_does_not_hold(self):
        # what issue #24 was: a restore script that only knows another stock APP2
        out = self.t / "out-bad"
        with mock.patch.object(compose, "render", lambda n, b, m: rescue_binding.render(n, b, "9be8aea4b368995c78a1b31ebd196dec")):
            with self.assertRaises(SystemExit) as e:
                run_compose(self.t, self.t / "v1", self.stock["v1"], out)
        self.assertIn("restore-stock.sh is made for another stock APP2", str(e.exception))
        self.assertFalse(out.exists())

    def test_compose_refuses_a_renamed_tuning_file_and_unknown_stock(self):
        stock = synthetic_stock(self.t / "v3", "v3", tuning=("216-15fps-mo_0702.conf",))
        for accept, why in ((stock, "main.sh uses 216-15fps-mo.conf"), (self.stock["v1"], "does not match the verified stock dump")):
            with self.assertRaises(SystemExit) as e:
                run_compose(self.t, self.t / "v3", accept, self.t / "out-v3")
            self.assertIn(why, str(e.exception))
            self.assertFalse((self.t / "out-v3").exists())

    def installer_card(self, build):
        spec = importlib.util.spec_from_file_location("build_card", compose.REPO / "installer/build-card.py")
        bc = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(bc)
        st = Path(tempfile.mkdtemp(dir=self.t))
        for d in ("test_shell", "installer/bin", "installer/payload/solar"):
            (st / d).mkdir(parents=True)
        args = types.SimpleNamespace(solar_build=build, hbfeed=self.t / "hbfeed", osl=self.t / "osl")
        with mock.patch.object(bc, "SOLAR_STOCK_APP2_MD5", self.md5["v1"]):
            bc.stage_solar(args, st, st / "installer")
        return st

    def test_installer_card_carries_the_way_back(self):
        st = self.installer_card(self.t / "out-v1")
        rescue_binding.check_card((self.t / "out-v1/APP2.bin").read_bytes(), st, self.md5["v1"])
        self.assertFalse((st / "openlsc/rescue.sh").exists())       # inert until the owner copies it
        with self.assertRaises(SystemExit):
            self.installer_card(self.t / "out-v2")                  # not the known stock
        bad = self.card()
        (bad / "openlsc/rescue-restore-stock.sh").write_bytes(b"STOCK_MD5=" + self.md5["v1"].encode() + b"\n")
        with self.assertRaises(SystemExit) as e:
            self.installer_card(self.solar_build(bad))
        self.assertIn("rescue scripts are not the ones", str(e.exception))

    @staticmethod
    def solar_build(card):
        return card.parent                                          # card() keeps the name card-flash

    # --- own_risk_card.py
    def own_risk(self, app2_bin, *extra, parts=None):
        out = Path(tempfile.mkdtemp(dir=self.t)) / "card"
        argv = ["own_risk_card.py", "--partitions", str(parts or self.t / "v1"), "--app2", str(app2_bin), "--out", str(out), *map(str, extra)]
        text = io.StringIO()
        with mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(text):
            own_risk_card.main()
        return out, text.getvalue()

    def own_risk_refused(self, why, *args, **kw):
        with self.assertRaises(SystemExit) as e:
            self.own_risk(*args, **kw)
        self.assertIn(why, str(e.exception))

    def test_own_risk_card(self):
        build = self.t / "out-v1"
        for img, what in ((build / "APP2.bin", "an OpenLSC image built from this backup"), (self.t / "v1/APP2.bin", "the stock APP2 of this backup")):
            out, text = self.own_risk(img, "--build", build)
            self.assertIn(what, text)
            self.assertEqual(sorted(str(p.relative_to(out)) for p in out.rglob("*") if p.is_file()),
                             ["openlsc/app2-own-risk.bin", "openlsc/own-risk.txt", "openlsc/rescue.sh"])
            self.assertEqual((out / "openlsc/app2-own-risk.bin").read_bytes(), img.read_bytes())
            conf = (out / "openlsc/own-risk.txt").read_text().splitlines()
            self.assertEqual(conf[1:], [f"{k}_MD5={md5(p.read_bytes())}" for k, p in
                                        (("APP2", img), ("KERNEL", self.t / "v1/KERNEL.bin"), ("DTB", self.t / "v1/DTB.bin"))])
            allow = rescue_binding.image_file((build / "APP2.bin").read_bytes(), "etc/openlsc/rescue.md5").decode()
            self.assertIn(md5((out / "openlsc/rescue.sh").read_bytes()) + "  flash-own-risk.sh\n", allow)
        self.assertIn("own-risk card no longer works", text)        # stock allows nothing
        self.assertIn("not checked", self.own_risk(build / "APP2.bin")[1])

    def test_own_risk_card_refusals(self):
        img = self.t / "out-v1/APP2.bin"
        d = Path(tempfile.mkdtemp(dir=self.t))
        for other in (self.t / "v2/APP2.bin", self.t / "out-v2/APP2.bin"):
            self.own_risk_refused("neither this backup's stock APP2 nor", other)
            self.assertIn("NOT built from this backup", self.own_risk(other, "--i-understand-other-base")[1])
        blob = bytearray(img.read_bytes())
        (d / "short.bin").write_bytes(blob[:-1])
        self.own_risk_refused("expected 4374528", d / "short.bin")
        (d / "blank.bin").write_bytes(b"\xff" * len(blob))
        self.own_risk_refused("not a valid APP2", d / "blank.bin", "--i-understand-other-base")
        man, data = app2.parse(bytes(blob))
        off = app2.layout(man, data)[0][-1]
        blob[off + 8:off + 400] = b"\xff" * 392
        (d / "damaged.bin").write_bytes(blob)
        self.own_risk_refused("not a valid APP2", d / "damaged.bin", "--i-understand-other-base")
        shutil.copytree(self.t / "v1", d / "swapped")
        (d / "swapped/KERNEL.bin").write_bytes(b"\xff" * 0x35A000)
        self.own_risk_refused("does not look like a KERNEL", img, parts=d / "swapped")
        shutil.copytree(self.t / "out-v1", d / "old", symlinks=True)
        (d / "old/card-flash/openlsc/rescue-flash-own-risk.sh").write_bytes(b"#!/bin/sh\n")
        self.own_risk_refused("does not allow its flash-own-risk.sh", img, "--build", d / "old")
        (d / "old/card-flash/openlsc/rescue-flash-own-risk.sh").unlink()
        self.own_risk_refused("was built without flash-own-risk.sh", img, "--build", d / "old")
        with self.assertRaises(SystemExit) as e:
            self.own_risk(img, "--out", d)                          # the last --out counts: it exists
        self.assertIn("already exists", str(e.exception))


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
