#!/usr/bin/env python3
"""Make a card that writes an APP2 image of your choice to a solar camera (LSC 3225730), AT YOUR OWN RISK.

For a camera that runs OpenLSC, still starts, but is broken: for example to flash a corrected build. To go back to stock,
use the restore script of your build instead (docs/manual/flash-and-restore.md).

  own_risk_card.py --partitions BACKUP_DIR --app2 APP2.bin [--build BUILD_DIR] --out DIR

Copy the contents of DIR to the root of an empty FAT32 card and start the camera with it. The camera writes the image
only when own-risk.txt matches the image, the camera's kernel and its device tree. The log is openlsc/flash-own-risk.log.

It works only if the image on the camera was built with rescue/flash-own-risk.sh: older images ignore the card. The way
back is itself part of APP2: if the new image does not boot, only a programmer clipped to the flash chip helps.

This tool checks that the image has the APP2 format, that its initrd unpacks, and that it was built from your own backup.
It cannot check that the image boots. Never touches the camera.
"""
import argparse
import hashlib
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import app2  # noqa: E402
from rescue_binding import ALLOWLIST, allowed, check_tuning, image_files, md5  # noqa: E402

HERE = Path(__file__).resolve().parent
SCRIPT = "flash-own-risk.sh"
MAGIC = {"KERNEL": (0x35A000, bytes.fromhex("27051956")), "DTB": (0x10000, bytes.fromhex("d00dfeed"))}


def read(path, size=None):
    if not path.is_file():
        raise SystemExit(f"{path} is missing")
    b = path.read_bytes()
    if size is not None and len(b) != size:
        raise SystemExit(f"{path} is {len(b)} bytes, expected {size}")
    return b


def check_image(img, stock, other_base):
    """The image parses, its initrd unpacks, and it belongs to this backup. Returns (what it is, its initrd files)."""
    try:
        man, data = app2.parse(img)
        probs = app2.check(img, man, data)
        names, files = image_files(img)
    except (ValueError, OSError, subprocess.CalledProcessError) as e:
        raise SystemExit(f"the image is not a valid APP2: {e}")
    if probs:
        raise SystemExit("the image is not a valid APP2: " + "; ".join(probs))
    if "bin/main.sh" not in files:
        raise SystemExit("the image's initrd has no bin/main.sh: it would not start")
    if img == stock:
        return "the stock APP2 of this backup", files
    info = files.get("etc/openlsc/image")
    if info is not None:
        check_tuning(names, files["bin/main.sh"])
        if f"base APP2 sha256 {hashlib.sha256(stock).hexdigest()}\n".encode() in info:
            return "an OpenLSC image built from this backup", files
    if not other_base:
        raise SystemExit("the image is neither this backup's stock APP2 nor an OpenLSC image built from it: it may not work with "
                         "this camera's kernel. --i-understand-other-base makes the card anyway")
    return "an image that was NOT built from this backup", files


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--partitions", type=Path, required=True,
                    help="your own backup of THIS camera, one file per partition (APP2.bin, KERNEL.bin and DTB.bin are read)")
    ap.add_argument("--app2", type=Path, required=True, help="the APP2 image to write")
    ap.add_argument("--build", type=Path,
                    help="compose.py's output directory of the image the camera runs now: its own copy of the script is used, "
                         "after checking that the image allows it. Without it, this checkout's script is used unchecked")
    ap.add_argument("--out", type=Path, required=True, help="a new directory for the card's contents (holds stock files: keep it private)")
    ap.add_argument("--i-understand-other-base", dest="other_base", action="store_true",
                    help="accept an image that was not built from this backup")
    a = ap.parse_args()

    if a.out.exists():
        raise SystemExit(f"{a.out} already exists: give a new directory")
    stock = read(a.partitions / "APP2.bin", app2.PART_SIZE)
    sums = {}
    for n, (size, magic) in MAGIC.items():
        b = read(a.partitions / f"{n}.bin", size)
        if not b.startswith(magic):
            raise SystemExit(f"{a.partitions / n}.bin does not look like a {n} partition")
        sums[n] = md5(b)
    img = read(a.app2, app2.PART_SIZE)
    what, files = check_image(img, stock, a.other_base)

    if a.build:
        script = a.build / "card-flash/openlsc" / f"rescue-{SCRIPT}"
        if not script.is_file():
            raise SystemExit(f"{a.build} was built without {SCRIPT}: the camera would ignore this card")
        script = script.read_bytes()
        now = allowed(image_files(read(a.build / "APP2.bin", app2.PART_SIZE))[1].get(ALLOWLIST))
        if now.get(SCRIPT) != md5(script):
            raise SystemExit(f"the image in {a.build} does not allow its {SCRIPT}: the camera would ignore this card")
    else:
        script = read(HERE / "rescue" / SCRIPT)

    card = a.out / "openlsc"
    card.mkdir(parents=True)
    a.out.chmod(0o700)
    (card / "rescue.sh").write_bytes(script)
    (card / "app2-own-risk.bin").write_bytes(img)
    (card / "own-risk.txt").write_bytes(
        f"# made by own_risk_card.py: {what}\nAPP2_MD5={md5(img)}\nKERNEL_MD5={sums['KERNEL']}\nDTB_MD5={sums['DTB']}\n".encode())

    after = allowed(files.get(ALLOWLIST))
    print(f"-> {a.out}: copy its contents to the root of an empty FAT32 card")
    print(f"image: {what}, md5 {md5(img)}")
    if not a.build:
        print("not checked: whether the image on the camera allows this script (--build)")
    print("after this, a card can flash the camera again" if SCRIPT in after else
          "after this, an own-risk card no longer works: the new image does not allow it")
    print("AT YOUR OWN RISK: if this image does not boot, only a programmer clipped to the flash chip can repair the camera.\n"
          "Charge the camera first and do not switch it off while it writes.")


if __name__ == "__main__":
    main()
