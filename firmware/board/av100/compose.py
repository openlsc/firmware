#!/usr/bin/env python3
"""Compose an offline APP2 + CONFIG candidate for LSC 3225730 (AK3918AV100N). Never touches the camera.

Starts from the verified stock APP2 and swaps only the initrd (ramfs4.cpio.lz4). It edits the stock newc archive
entry by entry, so kept files keep their exact bytes and metadata:
  - removes the Tuya stack and everything that could write flash or run card files: app_boot and its multi-call
    links (iot, fota, ota, upmtd, param, factory, ao, app_watchdog), app_media and its data (svp_param.bin,
    ak_font_16.bin), minota, and the SD OTA, test_shell, sleep and factory scripts;
  - replaces bin/main.sh and sbin/reboot (stock ran "iot reset" through app_boot) from overlay/;
  - with --npu, keeps app_media and svp_param.bin as data in usr/lib/openlsc_npu/ and adds usr/bin/openlsc_npu (person detection);
  - adds usr/bin/ak_rtsp, usr/bin/hbfeed, usr/bin/osl (fallback deep sleep), usr/share/openlsc/erased-128k, etc/openlsc/rescue.md5 and etc/openlsc/image;
  - adds usr/bin/openlsc-verify (the OTA signature check, run by overlay/usr/bin/openlsc-ota) and, only with --ota-pub,
    etc/openlsc/release.pub: the owner's own public key. Without it the image takes no network update;
  - adds sbin/fsck.fat and sbin/fsck.exfat (--fsck) for the SD card repair.
The kernel modules, app_fast, the ISP tuning file and the fast-start parameters stay as stock.
Both cards carry the way back: rescue/restore-stock.sh filled in for this stock APP2, and that APP2. rescue_binding.py
reads them and the image back, and nothing is written unless they belong together.

Inputs: the stock partitions come ONLY from --partitions, a directory with the owner's own backup of this camera
(SPL.bin ... AK_CONFIG.bin, one file per partition, read from the camera's flash). Their SHA-256s are checked against
the verified stock firmware below; nothing proprietary ships with OpenLSC. The OpenLSC programs default to their
build outputs in this repository (each can be given explicitly instead):
  firmware/core/ak_rtsp-av100          make -C firmware/core av100
  firmware/verify/openlsc-verify          make -C firmware/verify
  dist/camera-relay/camera-relay       firmware/relay/build_camera_relay.sh
  dist/aux/hbfeed, dist/aux/osl        firmware/aux/build.sh
  dist/aux/fsck/fsck.{fat,exfat}       firmware/aux/fsck/build-fsck.sh (--fsck "" leaves them out)

Outputs (default: build/av100/app2-candidate/, git-ignored; it holds proprietary stock files, never publish it):
  APP2.bin        4,374,528-byte partition image for 0x3C4000
  CONFIG.bin      131,072 bytes of 0xFF for 0x3A4000 (mounts as an empty JFFS2; the stock Tuya data is in the backup)
  flash-full.bin  the stock 8 MiB dump with only APP2 and CONFIG replaced, plus layout.txt for flashrom
  ramfs/          the new initrd, unpacked as newc members (for review)
  card-flash/     card contents for the one-shot installer (test_shell/go, flash/, openlsc/)
  card-rehearsal/ card contents for the rehearsal on a stock boot (no flash writes)
  MANIFEST.txt    input and output hashes, the file changes and the size checks

Writing any of this to the camera needs the owner's separate, explicit permission.
"""
import argparse
import fnmatch
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent.parent  # firmware/board/av100 -> the repository root
sys.path.insert(0, str(HERE))
import app2  # noqa: E402
from rescue_binding import FIELDS, RAMFS, allowlist, check_card, lz4, newc_read, render  # noqa: E402

STOCK = {  # partition SHA-256s of the verified stock firmware (docs/av100/hardware.md)
    "APP2": "96b39688aae26ce9491e5c335c4feb7d9bac8fea37515c32ec1a0c9628a12a30",
    "KERNEL": "1cb20d54433a3981af6bc036594b1d9fb77443bdff5d181c7e450a0766c37fce",
    "SPL": "08d56d8a4e824881818a74f7304e7683d98a6c95ce84074624c328fa38deb9c4",
    "DTB": "25daa93b1a984d8f1ef969a3744c2cb529444d3e73cd8243dd89645c26ac3ac8",
}
PARTS = [("SPL", 0x0, 0x10000), ("ENV", 0x10000, 0x1000), ("ENVBK", 0x11000, 0x1000), ("DTB", 0x12000, 0x10000),
         ("KERNEL", 0x22000, 0x35A000), ("ROOTFS", 0x37C000, 0x4000), ("FACTORY", 0x380000, 0x4000),
         ("PARAM", 0x384000, 0x20000), ("CONFIG", 0x3A4000, 0x20000), ("APP2", 0x3C4000, 0x42C000),
         ("AK_CONFIG", 0x7F0000, 0x10000)]
REMOVE = {
    "bin/app_boot", "bin/app_watchdog", "bin/factory", "bin/fota", "bin/param", "bin/iot", "bin/ao",
    "bin/upmtd", "bin/ota", "bin/app_media", "bin/minota", "bin/check_sd_ota.sh", "bin/check_test_shell.sh",
    "bin/check_minota.sh", "bin/check_sleep.sh", "bin/factory_powor_off.sh", "sbin/svp_param.bin",
    "sbin/ak_font_16.bin",
}
# Kept for person detection (--npu) as data under usr/lib/openlsc_npu, not as programs: the AV100 helper maps app_media
# at its link addresses and calls its NPU code (docs/av100/npu.md).
NPU_KEEP = {"bin/app_media": "usr/lib/openlsc_npu/app_media", "sbin/svp_param.bin": "usr/lib/openlsc_npu/svp_param.bin"}
TUNING = "216-15fps-mo*.conf"    # the ISP tuning file in the stock APP2; the kernel puts it at /mnt
def _source_epoch():
    """Timestamp of every file this script writes: SOURCE_DATE_EPOCH, else the commit time of HEAD (the same rule as
    build_firmware.sh and make_kit.sh, docs/manual/reproducible-builds.md)."""
    env = os.environ.get("SOURCE_DATE_EPOCH")
    if env:
        return int(env)
    try:
        out = subprocess.run(["git", "-C", str(Path(__file__).resolve().parent), "log", "-1", "--format=%ct"],
                             stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True, text=True).stdout.strip()
        return int(out)
    except (OSError, subprocess.CalledProcessError, ValueError):
        raise SystemExit("compose.py: no git history to take the timestamp from: set SOURCE_DATE_EPOCH")


EPOCH = _source_epoch()


def sha(b):
    return hashlib.sha256(b).hexdigest()


# --- newc (the reader is in rescue_binding.py) ----------------------------------------------------------
def newc_write(entries):
    out = bytearray()
    for e in entries + [{"name": "TRAILER!!!", "data": b"", **{k: 0 for k in FIELDS}, "nlink": 1}]:
        name = e["name"].encode() + b"\0"
        e = dict(e, namesize=len(name), filesize=len(e["data"]), check=0)
        out += b"070701" + b"".join(b"%08X" % e[k] for k in FIELDS) + name
        out += bytes(-len(out) % 4) + e["data"]
        out += bytes(-len(out) % 4)
    return bytes(out)


def entry(name, data, mode, ino):
    return {"name": name, "data": data, "ino": ino, "mode": mode, "uid": 0, "gid": 0, "nlink": 1, "mtime": EPOCH,
            "devmajor": 0, "devminor": 0, "rdevmajor": 0, "rdevminor": 0}


# --- checks -------------------------------------------------------------------------------------------
def check_binary(path, what, limit):
    b = Path(path).read_bytes()
    # ELF32, little endian, ARM, executable, no PT_INTERP (static), no .symtab worth keeping (size limit)
    if b[:4] != b"\x7fELF" or b[4] != 1 or b[5] != 1 or struct.unpack_from("<H", b, 18)[0] != 40:
        raise SystemExit(f"{what}: not a 32-bit little-endian ARM ELF")
    phoff, = struct.unpack_from("<I", b, 28)
    phent, phnum = struct.unpack_from("<HH", b, 42)
    if any(struct.unpack_from("<I", b, phoff + i * phent)[0] == 3 for i in range(phnum)):
        raise SystemExit(f"{what}: dynamically linked; the image has no matching libc")
    if len(b) > limit:
        raise SystemExit(f"{what}: {len(b)} bytes; strip it first (limit {limit})")
    return b


def secret_values(paths):
    vals = []
    for p in paths:
        p = Path(p)
        if not p.is_file():
            continue
        for line in p.read_text(errors="replace").splitlines():
            if "=" in line and not line.lstrip().startswith("#"):
                v = line.split("=", 1)[1].strip().strip("'\"")
                if len(v) >= 6:
                    vals.append(v.encode())
    return vals


def release_pub(path):
    """A network update public key file: 64 lowercase hex digits and a newline (openlsc-sign keygen writes it so).
    The secret key has the same format: a file named .key, or readable by its owner only (as keygen makes the secret),
    is refused."""
    if path.suffix == ".key" or not path.stat().st_mode & 0o077:
        raise SystemExit(f"{path}: looks like the SECRET key (its name ends in .key, or only its owner can read it). "
                         "Give the .pub file that openlsc-sign keygen wrote; if this file is the public key, name it "
                         ".pub and chmod 644 it")
    b = path.read_bytes()
    if len(b) != 65 or b[64:] != b"\n" or any(c not in b"0123456789abcdef" for c in b[:64]):
        raise SystemExit(f"{path}: not a public key (64 hex digits, as openlsc-sign keygen writes it)")
    return b


def check_tuning(names, main_sh):
    """main.sh hands ak_rtsp one tuning file by name. Without it ak_rtsp exits at every boot, so the stock APP2 must
    hold exactly that one."""
    found = sorted(n for n in names if fnmatch.fnmatchcase(n, TUNING))
    if len(found) != 1:
        raise SystemExit(f"the stock APP2 has {len(found)} ISP tuning files ({TUNING}: {', '.join(found) or 'none'}), expected one")
    used = re.findall(rb"^cp /mnt/(\S+) /tmp/sensor_isp\.conf$", main_sh, re.M)
    if used != [found[0].encode()]:
        raise SystemExit(f"the stock APP2's ISP tuning file is {found[0]}, but main.sh uses "
                         f"{b' '.join(used).decode() or 'none'}: ak_rtsp would not start")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--partitions", type=Path, required=True,
                    help="directory with the owner's own stock backup, one file per partition (SPL.bin, ENV.bin, ..., "
                         "APP2.bin, AK_CONFIG.bin); checked against the verified stock SHA-256s")
    ap.add_argument("--ak-rtsp", type=Path, default=REPO / "firmware/core/ak_rtsp-av100",
                    help="ak_rtsp for the AV100 (make -C firmware/core av100): usr/bin/ak_rtsp")
    ap.add_argument("--hbfeed", type=Path, default=REPO / "dist/aux/hbfeed", help="firmware/aux/build.sh: usr/bin/hbfeed")
    ap.add_argument("--osl", type=Path, default=REPO / "dist/aux/osl", help="firmware/aux/build.sh: usr/bin/osl")
    ap.add_argument("--relay", type=Path, default=REPO / "dist/camera-relay/camera-relay",
                    help="camera relay client (firmware/relay/build_camera_relay.sh): usr/bin/camera-relay")
    ap.add_argument("--verify", type=Path, default=REPO / "firmware/verify/openlsc-verify",
                    help="openlsc-verify (static ARM, make -C firmware/verify): usr/bin/openlsc-verify, run by openlsc-ota "
                         "before an OTA write")
    ap.add_argument("--ota-pub", "--release-pub", dest="ota_pub", type=Path,
                    help="YOUR network update public key (64 hex digits, openlsc-sign keygen): etc/openlsc/release.pub. "
                         "Without it the image carries no key and refuses every network update. A file named .key, or readable by "
                         "its owner only, is refused as the secret key")
    ap.add_argument("--ota-next-pub", "--release-next-pub", dest="ota_next_pub", type=Path,
                    help="a second key during a key change: etc/openlsc/release.next.pub (needs --ota-pub)")
    ap.add_argument("--relay-certs", type=Path,
                    help="directory with renewed relay certificates for the camera's existing key: its ca.pem and "
                         "camera.pem (public certificates only, no key) go into the image as etc/openlsc/relay/{ca.pem,cert.pem} "
                         "and replace the camera's once (main.sh step 6c)")
    ap.add_argument("--npu", type=Path,
                    help="person detection: the openlsc_npu build of firmware/aux/npu-av100/build.sh. Keeps stock app_media and svp_param.bin as data "
                         "in usr/lib/openlsc_npu/ (the helper maps them; nothing runs app_media) and adds usr/bin/openlsc_npu")
    ap.add_argument("--fsck", type=lambda s: Path(s) if s else None, default=REPO / "dist/aux/fsck",
                    help="directory with static fsck.fat and fsck.exfat (dosfstools 4.2, exfatprogs 1.2.6, built with the "
                         "time32 shim by firmware/aux/fsck/build-fsck.sh): sbin/fsck.fat, sbin/fsck.exfat, for ak_rtsp's SD "
                         "card repair (rec.h). Empty: none")
    ap.add_argument("--out", type=Path, default=REPO / "build/av100/app2-candidate",
                    help="output directory (replaced; holds proprietary stock files: keep it private)")
    ap.add_argument("--secrets", type=Path, nargs="*", default=[],
                    help="env files whose values must not appear in the image (values are never printed)")
    a = ap.parse_args()

    parts = {n: (a.partitions / f"{n}.bin").read_bytes() for n, _, _ in PARTS}
    for n, (_, off, size) in zip(parts, PARTS):
        if len(parts[n]) != size:
            raise SystemExit(f"{n}.bin is {len(parts[n])} bytes, expected {size}")
    for n, want in STOCK.items():
        if sha(parts[n]) != want:
            raise SystemExit(f"{n}.bin does not match the verified stock dump ({sha(parts[n])[:12]}...)")
    if b"AK3918AV100N_V1" not in parts["SPL"]:
        raise SystemExit("SPL lacks AK3918AV100N_V1: not this board")
    ak = check_binary(a.ak_rtsp, "ak_rtsp", 700_000)
    hb = check_binary(a.hbfeed, "hbfeed", 200_000)
    osl = check_binary(a.osl, "osl", 200_000)
    relay = check_binary(a.relay, "camera-relay", 500_000)
    verify = check_binary(a.verify, "openlsc-verify", 100_000)
    if a.ota_next_pub and not a.ota_pub:
        raise SystemExit("--ota-next-pub needs --ota-pub (the key in use)")
    keys = [("etc/openlsc/release.pub", release_pub(a.ota_pub), 0o100644)] if a.ota_pub else []
    if a.ota_next_pub:
        keys.append(("etc/openlsc/release.next.pub", release_pub(a.ota_next_pub), 0o100644))
    npu = check_binary(a.npu, "openlsc_npu", 50_000) if a.npu else None
    fsck_files = [("sbin/" + n, check_binary(a.fsck / n, n, 400_000), 0o100755) for n in ("fsck.fat", "fsck.exfat")] \
        if a.fsck else []
    overlay = {str(p.relative_to(HERE / "overlay")): p.read_bytes()
               for p in sorted((HERE / "overlay").rglob("*")) if p.is_file()}
    main_sh = overlay["bin/main.sh"]
    stock_img = parts["APP2"]
    stock_md5 = hashlib.md5(stock_img).hexdigest()
    # The restore script knows this stock APP2 only; filled in before it is hashed, and the cards get these same bytes.
    rescue = {p.name: render(p.name, p.read_bytes(), stock_md5) for p in sorted((HERE / "rescue").glob("*.sh"))}
    allow = allowlist(rescue)

    man, data = app2.parse(stock_img)
    offs, _ = app2.layout(man, data)
    check_tuning([e["name"] for e, o in zip(man["files"], offs) if o is not None], main_sh)
    files = {e["name"]: stock_img[o:o + e["size"]] for e, o in zip(man["files"], offs) if o is not None}
    stock_lz4 = files[RAMFS]
    stock_cpio = lz4(["-d", "-c"], stock_lz4)
    ents = newc_read(stock_cpio)
    byname = {e["name"]: e for e in ents}
    hw = byname["etc/app_hwver"]["data"].strip()
    if hw != b"0x070000":
        raise SystemExit(f"etc/app_hwver is {hw!r}, expected 0x070000")
    missing = REMOVE - byname.keys()
    if missing:
        raise SystemExit(f"stock initrd lacks {sorted(missing)}")

    gone = REMOVE  # names that leave their place (removed, or moved to usr/lib/openlsc_npu)
    kept = [e for e in ents if e["name"] not in gone]
    dangling = [e["name"] for e in kept if (e["mode"] >> 12) == 0o12 and
                os.path.normpath(os.path.join(os.path.dirname(e["name"]), e["data"].decode())) in gone]
    if dangling:
        raise SystemExit(f"links into removed files: {dangling}")
    ino = max(e["ino"] for e in ents) + 1
    have = {e["name"] for e in kept}
    added, replaced = [], []
    for name, blob in overlay.items():
        if name in have:
            if (byname[name]["mode"] >> 12) != 0o10:
                raise SystemExit(f"overlay {name} would replace a non-file")
            byname[name]["data"], byname[name]["mtime"] = blob, EPOCH
            replaced.append(name)
        else:
            if os.path.dirname(name) not in have:
                raise SystemExit(f"overlay {name}: directory missing in the stock initrd")
            kept.append(entry(name, blob, 0o100755, ino)); ino += 1; added.append(name)
    certs = []
    if a.relay_certs:
        for src, dst in (("ca.pem", "ca.pem"), ("camera.pem", "cert.pem")):
            blob = (a.relay_certs / src).read_bytes()
            if b"PRIVATE KEY" in blob or blob.count(b"BEGIN CERTIFICATE") != 1:
                raise SystemExit(f"--relay-certs {src}: expected exactly one certificate and no key")
            certs.append(("etc/openlsc/relay/" + dst, blob, 0o100644))
    npu_files = []
    if npu:
        npu_files = [(dst, byname[src]["data"], 0o100644) for src, dst in NPU_KEEP.items()]
        npu_files.append(("usr/bin/openlsc_npu", npu, 0o100755))
    for d in ("usr/share", "usr/share/openlsc", "etc/openlsc") + (("etc/openlsc/relay",) if certs else ()) + \
             (("usr/lib", "usr/lib/openlsc_npu") if npu else ()):
        if d not in have:
            kept.append(entry(d, b"", 0o40755, ino)); ino += 1; added.append(d + "/")
    for name, blob, mode in (("usr/bin/ak_rtsp", ak, 0o100755), ("usr/bin/hbfeed", hb, 0o100755), ("usr/bin/osl", osl, 0o100755),
                             ("usr/bin/camera-relay", relay, 0o100755), ("usr/bin/openlsc-verify", verify, 0o100755), *keys,
                             ("usr/share/openlsc/erased-128k", b"\xff" * 0x20000, 0o100644),
                             ("etc/openlsc/rescue.md5", allow, 0o100644), *certs, *npu_files, *fsck_files):
        kept.append(entry(name, blob, mode, ino)); ino += 1; added.append(name)
    image_info = (f"LSC 3225730 openlsc AV100 image\nak_rtsp sha256 {sha(ak)}\nhbfeed sha256 {sha(hb)}\nosl sha256 {sha(osl)}\ncamera-relay sha256 {sha(relay)}\n"
                  + "".join(f"{n} sha256 {sha(b)}\n" for n, b, _ in keys + certs + npu_files + fsck_files) +
                  f"main.sh sha256 {sha(main_sh)}\nbase APP2 sha256 {STOCK['APP2']}\n").encode()
    kept.append(entry("etc/openlsc/image", image_info, 0o100644, ino)); added.append("etc/openlsc/image")
    new_cpio = newc_write(kept)
    if [e["name"] for e in newc_read(new_cpio)] != [e["name"] for e in kept]:
        raise SystemExit("newc round trip failed")
    new_lz4 = lz4(["-l", "-12", "-c"], new_cpio)
    if lz4(["-d", "-c"], new_lz4) != new_cpio:
        raise SystemExit("lz4 round trip failed")
    if new_lz4[:4] != stock_lz4[:4]:
        raise SystemExit("compressed initrd is not legacy LZ4")
    if len(new_cpio) > len(stock_cpio) or len(new_lz4) > len(stock_lz4):
        raise SystemExit(f"initrd grew: cpio {len(new_cpio)} vs {len(stock_cpio)}, lz4 {len(new_lz4)} vs {len(stock_lz4)}")

    leaks = [v for v in secret_values(a.secrets) if v in new_cpio or v in main_sh]
    if leaks:
        raise SystemExit(f"{len(leaks)} secret value(s) found in the image; not writing it")

    out = a.out
    if out.exists():
        shutil.rmtree(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        work = Path(tmp)
        src = work / "src"
        (src / "files").mkdir(parents=True)
        for n, blob in files.items():
            (src / "files" / n).write_bytes(new_lz4 if n == RAMFS else blob)
        (src / "manifest.json").write_text(json.dumps(man))
        img_path = work / "APP2.bin"
        app2.pack(src, img_path)
        img = img_path.read_bytes()
        m2, d2 = app2.parse(img)
        if app2.check(img, m2, d2) or len(img) != app2.PART_SIZE:
            raise SystemExit("candidate APP2 failed its own verification")
        if img[-app2.SIGN_TRAILER:].strip(b"\xff"):
            raise SystemExit("candidate APP2 has content in the signature trailer area (last 4096 bytes)")
        o2, end = app2.layout(m2, d2)
        got = {e["name"]: img[o:o + e["size"]] for e, o in zip(m2["files"], o2) if o is not None}
        if any(got[n] != (new_lz4 if n == RAMFS else files[n]) for n in files) or \
           [(e["name"], e["type"]) for e in m2["files"]] != [(e["name"], e["type"]) for e in man["files"]] or \
           m2["params"] != man["params"] or m2["rootfs_len"] != man["rootfs_len"]:
            raise SystemExit("candidate APP2 does not unpack to the intended contents")
        config = b"\xff" * 0x20000
        full = bytearray()
        for n, off, size in PARTS:
            full += img if n == "APP2" else config if n == "CONFIG" else parts[n]
        assert len(full) == 8 << 20
        rdir = work / "ramfs"
        for e in kept:
            p = rdir / e["name"]
            kind = e["mode"] >> 12
            if kind == 0o4:
                p.mkdir(parents=True, exist_ok=True)
            elif kind == 0o12:
                p.parent.mkdir(parents=True, exist_ok=True); p.symlink_to(e["data"].decode())
            else:
                p.parent.mkdir(parents=True, exist_ok=True); p.write_bytes(e["data"]); p.chmod(e["mode"] & 0o777 | 0o200)
        (work / "CONFIG.bin").write_bytes(config)
        md5 = lambda b: hashlib.md5(b).hexdigest()
        # card-flash/: copy to the card root (installer as test_shell/go, images under flash/)
        cf = work / "card-flash"
        (cf / "test_shell").mkdir(parents=True); (cf / "flash").mkdir()
        go = (HERE / "card/go.flash-app2.in").read_text()
        go = go.replace("@STOCK_MD5@", stock_md5).replace("@CAND_MD5@", md5(img)).replace("@HBFEED_MD5@", md5(hb))
        (cf / "test_shell/go").write_text(go)
        (cf / "flash/app2-candidate.bin").write_bytes(img)
        (cf / "flash/app2-stock.bin").write_bytes(stock_img)
        (cf / "flash/hbfeed").write_bytes(hb)
        # card-rehearsal/: the image's programs under rehearsal/, the rehearsal payload as test_shell/go
        cr = work / "card-rehearsal"
        (cr / "test_shell").mkdir(parents=True); (cr / "rehearsal").mkdir()
        rfiles = {"ak_rtsp": ak, "hbfeed": hb, "osl": osl, "camera-relay": relay, "main.sh": main_sh,
                  "erased-128k": b"\xff" * 0x20000, "rescue.md5": allow}
        for n, b in rfiles.items():
            (cr / "rehearsal" / n).write_bytes(b)
        (cr / "rehearsal/MD5SUMS").write_text("".join(f"{md5(b)} {n}\n" for n, b in rfiles.items()))
        (cr / "test_shell/go").write_text((HERE / "card/go.rehearsal.in").read_text().replace("@FILES@", " ".join(rfiles)))
        for d in (cf, cr):
            (d / "openlsc").mkdir()
            for n, b in rescue.items():
                (d / "openlsc" / ("rescue-" + n)).write_bytes(b)
            (d / "openlsc/app2-stock.bin").write_bytes(stock_img)
            check_card(img_path.read_bytes(), d, stock_md5)      # read back: what is about to be handed over
        (work / "flash-full.bin").write_bytes(bytes(full))
        (work / "layout.txt").write_text("".join(f"{off:08x}:{off + size - 1:08x} {n}\n" for n, off, size in PARTS))
        removed = sorted(REMOVE)
        lines_extra = [f"card-flash/test_shell/go: installer, stock md5 {md5(stock_img)}, candidate md5 {md5(img)}",
                       "card-rehearsal/test_shell/go: rehearsal on a stock boot (no flash writes)"]
        lines = [
            "LSC 3225730 AV100 APP2 + CONFIG candidate (offline; not flashed)",
            f"inputs: APP2 {STOCK['APP2']}  ak_rtsp {sha(ak)}  hbfeed {sha(hb)}  main.sh {sha(main_sh)}",
            f"APP2.bin       {sha(img)}  used {end} of {app2.PART_SIZE} ({app2.PART_SIZE - app2.SIGN_TRAILER - end} free before the signature trailer)",
            "signature: none (last 4096 bytes erased; sign with tools/release/sign_image.sh --board av100)",
            f"CONFIG.bin     {sha(config)}  (blank JFFS2)",
            f"flash-full.bin {sha(bytes(full))}  (stock with APP2 and CONFIG replaced; flashrom -l layout.txt -i APP2 -i CONFIG)",
            f"initrd: cpio {len(new_cpio)} (stock {len(stock_cpio)}), lz4 {len(new_lz4)} (stock {len(stock_lz4)}), sha {sha(new_lz4)}",
            f"secret scan: {len(secret_values(a.secrets))} value(s) checked, none present",
            "removed: " + " ".join(removed),
            "added: " + " ".join(added),
            "replaced: " + " ".join(replaced),
            "rescue allowlist:", allow.decode().rstrip(),
        ] + lines_extra
        (work / "MANIFEST.txt").write_text("\n".join(lines) + "\n")
        shutil.rmtree(src)
        os.replace(work, out)
        os.chmod(out, 0o700)
    print("\n".join(lines))
    print(f"-> {out}")


if __name__ == "__main__":
    main()
