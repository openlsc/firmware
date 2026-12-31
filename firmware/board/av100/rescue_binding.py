#!/usr/bin/env python3
"""Ties an AV100 image, its rescue script and the owner's stock APP2 together (issue #24).

The way back to stock is a chain: main.sh runs openlsc/rescue.sh only when the image's etc/openlsc/rescue.md5 lists it,
restore-stock.sh writes openlsc/app2-stock.bin only when its MD5 is STOCK_MD5, and all three are fixed the moment the
image is on the camera. A chain that does not hold leaves the owner without a card rollback. So:
  render()      fills the stock APP2's MD5 into a script of rescue/, before anything hashes it;
  check_card()  reads a finished image and a finished card directory back and stops (SystemExit) unless they agree.
compose.py checks both cards it writes, installer/build-card.py the build it is given and the card it stages.
"""
import fnmatch
import hashlib
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import app2  # noqa: E402

RAMFS = "ramfs4.cpio.lz4"
ALLOWLIST = "etc/openlsc/rescue.md5"
RESTORE = "restore-stock.sh"
PLACEHOLDER = b"@STOCK_MD5@"
TUNING = "216-15fps-mo*.conf"    # the ISP tuning file in the stock APP2; the kernel puts it at /mnt
FIELDS = ("ino", "mode", "uid", "gid", "nlink", "mtime", "filesize", "devmajor", "devminor",
          "rdevmajor", "rdevminor", "namesize", "check")


def md5(b):
    return hashlib.md5(b).hexdigest()


def lz4(args, data):
    return subprocess.run(["lz4", *args], input=data, stdout=subprocess.PIPE, check=True).stdout


def newc_read(buf):
    out, pos = [], 0
    while True:
        if buf[pos:pos + 6] != b"070701":
            raise ValueError(f"newc: bad magic at {pos}")
        h = {k: int(buf[pos + 6 + 8 * i:pos + 14 + 8 * i], 16) for i, k in enumerate(FIELDS)}
        npos = pos + 110
        name = buf[npos:npos + h["namesize"] - 1].decode()
        dpos = (npos + h["namesize"] + 3) & ~3
        data = buf[dpos:dpos + h["filesize"]]
        pos = (dpos + h["filesize"] + 3) & ~3
        if name == "TRAILER!!!":
            return out
        h["name"], h["data"] = name, data
        out.append(h)


def render(name, template, stock_md5):
    """A script of rescue/ as it goes into the allowlist and onto the card."""
    blob = template.replace(PLACEHOLDER, stock_md5.encode())
    left = re.findall(rb"@[A-Z0-9_]+@", blob)
    if left:
        raise SystemExit(f"rescue/{name}: unknown placeholder {left[0].decode()}")
    return blob


def allowlist(scripts):
    """etc/openlsc/rescue.md5 for {name: bytes}."""
    return b"".join(b"%s  %s\n" % (md5(b).encode(), n.encode()) for n, b in scripts.items())


def check_tuning(names, main_sh):
    """main.sh hands ak_rtsp one tuning file by name. Without it ak_rtsp exits at every boot, so the APP2 must hold
    exactly that one."""
    found = sorted(n for n in names if fnmatch.fnmatchcase(n, TUNING))
    if len(found) != 1:
        raise SystemExit(f"the APP2 has {len(found)} ISP tuning files ({TUNING}: {', '.join(found) or 'none'}), expected one")
    used = re.findall(rb"^cp /mnt/(\S+) /tmp/sensor_isp\.conf$", main_sh, re.M)
    if used != [found[0].encode()]:
        raise SystemExit(f"the APP2's ISP tuning file is {found[0]}, but main.sh uses "
                         f"{b' '.join(used).decode() or 'none'}: ak_rtsp would not start")


def image_files(img):
    """The names of an APP2 image's own files, and the files of its initrd as {name: bytes}."""
    man, data = app2.parse(img)
    offs, _ = app2.layout(man, data)
    blobs = [(e["name"], img[o:o + e["size"]]) for e, o in zip(man["files"], offs) if o is not None]
    ramfs = [b for n, b in blobs if n == RAMFS]
    if len(ramfs) != 1:
        raise SystemExit(f"the image has {len(ramfs)} files named {RAMFS}, expected one")
    return [n for n, _ in blobs], {e["name"]: e["data"] for e in newc_read(lz4(["-d", "-c"], ramfs[0]))}


def image_file(img, name):
    """One file of the initrd in an APP2 image, or None."""
    return image_files(img)[1].get(name)


def allowed(allow):
    """etc/openlsc/rescue.md5 as {script name: MD5}."""
    return {name: digest for digest, name in (line.split() for line in (allow or b"").decode().splitlines())}


def _read(path):
    if not path.is_file():
        raise SystemExit(f"rescue check: {path} is missing: no way back to stock from this card")
    return path.read_bytes()


def _assigned(blob, var, where):
    """The one value a shell script assigns to var."""
    got = re.findall(rb"^%s=(\S*)" % var.encode(), blob, re.M)
    if len(got) != 1:
        raise SystemExit(f"rescue check: {where} sets {var} {len(got)} times, expected once")
    return got[0].decode()


def check_card(img, card, stock_md5):
    """img: APP2 image bytes; card: a directory with the card's contents; stock_md5: the APP2 the image was built from."""
    card = Path(card)

    def same(got, want, what):
        if got != want:
            raise SystemExit(f"rescue check: {what} ({got}, expected {want}): the camera could not go back to stock")

    allow = image_file(img, ALLOWLIST)
    if not allow:
        raise SystemExit(f"rescue check: the image has no {ALLOWLIST}: it would run no rescue script")
    listed = allowed(allow)
    on_card = {p.name[len("rescue-"):]: md5(p.read_bytes()) for p in sorted((card / "openlsc").glob("rescue-*.sh"))}
    if RESTORE not in listed:
        raise SystemExit(f"rescue check: the image does not allow {RESTORE}")
    same(on_card, listed, "the card's rescue scripts are not the ones the image allows")
    script = _read(card / "openlsc" / f"rescue-{RESTORE}")
    same(_assigned(script, "STOCK_MD5", RESTORE), stock_md5, f"{RESTORE} is made for another stock APP2")
    same(md5(_read(card / "openlsc/app2-stock.bin")), stock_md5, "openlsc/app2-stock.bin is another file")
    if (card / "flash").is_dir():        # compose.py's one-shot installer
        go = _read(card / "test_shell/go")
        same(_assigned(go, "STOCK_MD5", "the installer"), stock_md5, "the installer is made for another stock APP2")
        same(_assigned(go, "CAND_MD5", "the installer"), md5(img), "the installer is made for another image")
        same(md5(_read(card / "flash/app2-stock.bin")), stock_md5, "flash/app2-stock.bin is another file")
        same(md5(_read(card / "flash/app2-candidate.bin")), md5(img), "flash/app2-candidate.bin is another image")
    if (card / "rehearsal").is_dir():
        same(md5(_read(card / "rehearsal/rescue.md5")), md5(allow), "the rehearsal's allowlist is not the image's")
