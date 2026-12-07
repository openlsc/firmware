#!/usr/bin/env python3
"""Build the camera installer card (one card for both LSC cameras).

The card carries both stock hooks: the indoor camera (LSC 3215672.3 and .2) runs _ht_ap_mode.conf + hostapd, the solar camera
(LSC 3225730) runs test_shell/go. Each stock firmware fires only its own hook. Every payload is checked against the
digests below before it is staged, and listed with its SHA-256 in installer/MANIFEST.txt.

  build-card.py --image --indoor-stock APP.bin            MBR/FAT32 card image (.img.xz + .sha256) in installer/out/
  build-card.py --dir /media/card --indoor-stock APP.bin  copy the tree onto a mounted, empty FAT card (never deletes anything)
  build-card.py --image --indoor-only --indoor-stock APP.bin   the same without the solar camera's hook and payload
  build-card.py --image --backup-only                     backup card: indoor camera only, offers the flash backup and
                                                          nothing else (no image, no stock APP needed, writes nothing)

Inputs (each can be given explicitly; the defaults are this repository's build outputs):
  indoor image      the newest ak_rtsp_firmware_*.squashfs in --indoor-build (firmware/board/av130/build_firmware.sh)
  flash_tool      --flash-tool (make -C firmware/core flash_tool)
  solar image     --solar-build: a firmware/board/av100/compose.py output directory (card-flash/flash/)
  hbfeed, osl     --hbfeed, --osl (firmware/aux/build.sh)
  setupd, hostapd --setupd, --hostapd (installer/dev/container-build.sh, installer/hostapd/build.sh)
The indoor camera's stock APP comes only from --indoor-stock, a dump of the owner's own camera; it is checked against the
pinned digest of the stock firmware and is not put on the card (only its digest is).

The setup access point gets a fresh random passphrase per build, written to SETUP.txt on the card.
Every card says what it is in installer/payload/indoor/facts (CARD=install|backup); indoor-start.sh reads it.
The backup card is for the indoor camera only: the solar camera's card path needs hbfeed and osl (a firmware build) and its
access point is not proven on hardware, so the backup card carries no solar hook and that camera ignores it.
"""
import argparse
import hashlib
import lzma
import os
import secrets
import shutil
import string
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
INDOOR = REPO / "firmware/board/av130"

# Stock and image digests the camera scripts compare the flash against (MD5: the cameras' busybox has md5sum only).
INDOOR_STOCK_APP_SHA256 = "14a2e43f9169575ff181d4027b78da652fb343714b4045b8b1f129b8a0d85294"   # LSC 3215672.3, 6.2802.78.158
INDOOR_STOCK_APP_MD5 = "45f7b0ea5a8a92bc2defe9c1e4769a2a"
# LSC 3215672.2 stock APP (6.2802.61.133, backup 2026-12-04): same kernel, DTB, ROOTFS (but inittab) and modules as
# the .3. Its dump is not needed on the card (the installer restores from the camera's own backup), only the digest.
INDOOR2_STOCK_APP_SHA256 = "45287071ff1b726fd2dd282df457cb4a63142ee6a79578e1971acd59aa59da90"
INDOOR2_STOCK_APP_MD5 = "edbcdd5092ba7f7c9293cdd1a2295bd9"
SOLAR_STOCK_APP2_MD5 = "9be8aea4b368995c78a1b31ebd196dec"
# Every indoor stock APP the cards accept: (sha256, md5, label). installer/make-card.sh reads the two *_MD5 lines above.
INDOOR_STOCKS = [
    (INDOOR_STOCK_APP_SHA256, INDOOR_STOCK_APP_MD5, "LSC 3215672.3, 6.2802.78.158"),
    (INDOOR2_STOCK_APP_SHA256, INDOOR2_STOCK_APP_MD5, "LSC 3215672.2, 6.2802.61.133"),
]
# Tests only (tests/installer_card_test.sh): a synthetic file accepted as one more stock APP, since the real one cannot
# be part of the repository.
if os.environ.get("OPENLSC_TEST_INDOOR_STOCK"):
    _t = Path(os.environ["OPENLSC_TEST_INDOOR_STOCK"]).read_bytes()
    INDOOR_STOCKS.append((hashlib.sha256(_t).hexdigest(), hashlib.md5(_t).hexdigest(), "test stock"))

INDOOR_FEATURES = "wifi,hostname,mqtt,ntp,rtsp,md,person"
# The solar image's main.sh imports Wi-Fi, MQTT, NTP, power and AIC MQTT from the card.
SOLAR_FEATURES = "wifi,mqtt,ntp,aic_mqtt,power"

SIZE = 256 * 1024 * 1024
OFFSET = 1024 * 1024


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def md5(p):
    return hashlib.md5(Path(p).read_bytes()).hexdigest()


def need(path, what):
    path = Path(path)
    if not path.is_file():
        sys.exit(f"missing {what}: {path}")
    return path


def stock_facts():
    """STOCK_MD5 lists every accepted stock APP; STOCK_<md5>=label names each (the camera scripts look it up by md5)."""
    return (f"STOCK_MD5={' '.join(m for _, m, _ in INDOOR_STOCKS)}\n" +
            "".join(f"STOCK_{m}={label}\n" for _, m, label in INDOOR_STOCKS))


def stage_indoor_install(args, inst):
    images = sorted(Path(args.indoor_build).glob("ak_rtsp_firmware_*.squashfs"))
    if not images:
        sys.exit(f"no ak_rtsp_firmware_*.squashfs in {args.indoor_build}")
    indoor_img = images[-1]
    if indoor_img.stat().st_size != 5242880:
        sys.exit(f"{indoor_img} is not 5242880 bytes")
    side = indoor_img.with_name(indoor_img.name + ".sha256")
    if side.is_file() and side.read_text().split()[0] != sha256(indoor_img):
        sys.exit(f"{indoor_img} does not match its .sha256")
    shutil.copyfile(indoor_img, inst / "payload/indoor/app.squashfs")
    shutil.copyfile(need(args.flash_tool, "flash_tool (make -C firmware/core flash_tool)"), inst / "payload/indoor/flash_tool")
    stock_app = need(args.indoor_stock, "the indoor camera's stock APP dump (--indoor-stock)")
    if sha256(stock_app) not in [s for s, _, _ in INDOOR_STOCKS]:
        sys.exit(f"{stock_app} is not a known stock APP (LSC 3215672.3 or .2)")
    if args.indoor2_stock and Path(args.indoor2_stock).is_file():
        if sha256(args.indoor2_stock) != INDOOR2_STOCK_APP_SHA256 or md5(args.indoor2_stock) != INDOOR2_STOCK_APP_MD5:
            sys.exit(f"{args.indoor2_stock} is not the known LSC 3215672.2 stock APP")
    (inst / "payload/indoor/facts").write_text(
        "CARD=install\n" + stock_facts() +
        f"IMAGE_MD5={md5(indoor_img)}\n"
        f"FLASH_TOOL_MD5={md5(inst / 'payload/indoor/flash_tool')}\nfeatures={INDOOR_FEATURES}\n"
        f"IMAGE_NAME={indoor_img.name}\n")
    return indoor_img.name


def stage_solar(args, st, inst):
    shutil.copyfile(HERE / "card/test_shell/go", st / "test_shell/go")
    flash = Path(args.solar_build) / "card-flash/flash"
    cand = need(flash / "app2-candidate.bin", "APP2 candidate (compose.py; --indoor-only builds a card without it)")
    stock2 = need(flash / "app2-stock.bin", "stock APP2")
    if md5(stock2) != SOLAR_STOCK_APP2_MD5:
        sys.exit(f"{stock2} is not the known stock APP2")
    shutil.copyfile(cand, inst / "payload/solar/app2-candidate.img")
    shutil.copyfile(stock2, inst / "payload/solar/app2-stock.img")
    for name, src in (("hbfeed", Path(args.hbfeed)), ("osl", Path(args.osl))):
        shutil.copyfile(need(src, f"{name} (firmware/aux/build.sh)"), inst / "bin" / name)
    (inst / "payload/solar/facts").write_text(
        f"STOCK_MD5={md5(stock2)}\nIMAGE_MD5={md5(cand)}\nHBFEED_MD5={md5(inst / 'bin/hbfeed')}\n"
        f"features={SOLAR_FEATURES}\nIMAGE_FROM={Path(args.solar_build).name}\n")


def setup_text(kind, ssid, passphrase, port, solar):
    join = f"Join the Wi-Fi network  {ssid}  with the password  {passphrase}"
    if kind == "backup":
        return ("OpenLSC backup card (indoor camera LSC 3215672)\n"
                "================================================\n\n"
                "This card only makes a backup. It writes nothing to the camera.\n\n"
                "1. Power the camera off, insert this card, power the camera on.\n"
                f"2. Wait 2 to 3 minutes. {join}\n"
                "3. Open  http://172.14.10.1/  and press Back up.\n"
                "4. When the page says the backup is done: power the camera off and take the card out.\n"
                "5. Copy the folder backup/ from this card to your computer, and keep a second copy somewhere else.\n\n"
                "Never share the backup: it holds your Wi-Fi password and the camera's own keys.\n"
                "Logs: installer/log/.\n")
    solar_url = f"  or  http://192.168.66.1{'' if port == 80 else ':' + str(port)}/  (solar camera)" if solar else ""
    return ("Camera installer card\n=====================\n\n"
            "1. Insert this card into the camera (stock firmware) and power it on.\n"
            f"2. {join}\n"
            f"3. Open  http://172.14.10.1/  (indoor camera){solar_url}.\n"
            "4. Fill in the settings and press Install. The camera backs up its flash to backup/ on this card first.\n\n"
            "Logs: installer/log/. After a successful run the hooks are renamed to *.done; rename them back to run again.\n"
            "Keep backup/ safe: it is the only copy of this camera's original flash.\n")


def stage(args, work):
    kind = "backup" if args.backup_only else "install"
    solar = kind == "install" and not args.indoor_only
    st = work / "stage"
    inst = st / "installer"
    for d in ("bin", "scripts", "payload/indoor", "log") + (("payload/solar",) if solar else ()):
        (inst / d).mkdir(parents=True)
    if solar:
        (st / "test_shell").mkdir()

    # Common: setupd, scripts, AP identity.
    shutil.copyfile(need(args.setupd, "setupd (installer/dev/container-build.sh)"), inst / "bin/setupd")
    for s in sorted((HERE / "scripts").glob("*.sh")):
        shutil.copyfile(s, inst / "scripts" / s.name)
    tag = secrets.token_hex(2)
    ssid = args.ssid or f"camera-setup-{tag}"
    alphabet = "".join(c for c in string.ascii_lowercase + string.digits if c not in "l1o0")
    passphrase = "".join(secrets.choice(alphabet) for _ in range(12))
    (inst / "ap.conf").write_text(f"SSID={ssid}\nPASS={passphrase}\nPORT={args.port}\n")

    # Indoor: hook (every card) + payload.
    shutil.copyfile(HERE / "card/hostapd", st / "hostapd")
    hostapd_conf = (f"interface=wlan0\ndriver=nl80211\nssid={ssid}\nhw_mode=g\nchannel=6\nauth_algs=1\n"
                    f"wpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\nwpa_passphrase={passphrase}\n")
    assert len(hostapd_conf) < 1024          # stock service.sh copies the first 1 KiB only
    (st / "_ht_ap_mode.conf").write_text(hostapd_conf)
    (st / "OPENLSC_MAINTENANCE").write_text("Lets OpenLSC run the installer hook (settings only).\n")
    # for Akam installs: an indoor camera still running an Akam image only honours the Akam flag name
    (st / "AKAM_MAINTENANCE").write_text("Lets an Akam image run the installer hook (settings only).\n")
    if args.hostapd:
        shutil.copyfile(need(args.hostapd, "hostapd (installer/hostapd/build.sh)"), inst / "bin/hostapd")
    if kind == "install":
        image_name = stage_indoor_install(args, inst)
    else:
        # backup card: the stock digests only name the firmware on the page; no image, no flash_tool.
        (inst / "payload/indoor/facts").write_text("CARD=backup\n" + stock_facts() + "features=\n")
        image_name = "none (backup card)"

    if solar:
        stage_solar(args, st, inst)

    (st / "SETUP.txt").write_text(setup_text(kind, ssid, passphrase, args.port, solar))

    lines = [f"Camera {kind} card", f"indoor image: {image_name}",
             f"solar image: {Path(args.solar_build).name if solar else 'none'}", "SHA-256:"]
    for p in sorted(st.rglob("*")):
        if p.is_file() and p.name != "MANIFEST.txt":
            lines.append(f"{sha256(p)}  {p.relative_to(st)}")
    (inst / "MANIFEST.txt").write_text("\n".join(lines) + "\n")
    if solar:
        visible = [p.name for p in (st / "test_shell").iterdir() if not p.name.startswith(".")]
        assert visible == ["go"], visible
    assert not list(st.glob("*.bin")), "a *.bin at the card root would be flashed by the indoor stock tf_update.sh"
    return st, ssid, passphrase


def inventory(root):
    return {p.relative_to(root): sha256(p) if p.is_file() else None for p in root.rglob("*")}


def make_image(st, work, out):
    disk = work / "disk"
    mbr = bytearray(512)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, bytes.fromhex("202100"), 0x0C, bytes.fromhex("feffff"),
                     OFFSET // 512, (SIZE - OFFSET) // 512)
    mbr[510:] = b"\x55\xaa"
    with disk.open("wb") as f:
        f.write(mbr)
        f.truncate(SIZE)
    vol = f"{disk}@@{OFFSET}"
    subprocess.run(["mformat", "-i", vol, "-F", "-H", str(OFFSET // 512), "-T", str((SIZE - OFFSET) // 512),
                    "-v", "CAMSETUP", "::"], check=True)
    subprocess.run(["mcopy", "-i", vol, "-s", *map(str, sorted(st.iterdir())), "::/"], check=True)
    back = work / "back"
    back.mkdir()
    subprocess.run(["mcopy", "-i", vol, "-s", "::/*", str(back)], check=True)
    if inventory(st) != inventory(back):
        sys.exit("card image read-back differs from the staged tree")
    out.parent.mkdir(parents=True, exist_ok=True)
    with disk.open("rb") as src, lzma.open(out, "wb") as dst:
        shutil.copyfileobj(src, dst)
    out.with_name(out.name + ".sha256").write_text(f"{sha256(out)}  {out.name}\n")


def copy_to_dir(st, target):
    target = Path(target)
    if not target.is_dir():
        sys.exit(f"{target} is not a directory")
    clash = [p.name for p in st.iterdir() if (target / p.name).exists()]
    if clash:
        sys.exit(f"{target} already has {', '.join(clash)}: use an empty card (nothing was written)")
    for p in sorted(st.iterdir()):
        (shutil.copytree if p.is_dir() else shutil.copyfile)(p, target / p.name)
    if inventory(st) != {k: v for k, v in inventory(target).items() if (st / k).exists()}:
        sys.exit("read-back from the card differs from the staged tree")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--image", action="store_true", help="write a card image (default installer/out/camera-installer.img.xz)")
    mode.add_argument("--dir", type=Path, help="copy onto a mounted, empty card")
    ap.add_argument("--out", type=Path, default=HERE / "out/camera-installer.img.xz", help="the card image --image writes")
    kind = ap.add_mutually_exclusive_group()
    kind.add_argument("--backup-only", action="store_true",
                      help="backup card for the indoor camera: offers the flash backup only, writes nothing to the camera")
    ap.add_argument("--indoor-only", action="store_true", help="leave the solar camera's hook and payload out")
    ap.add_argument("--ssid", help="setup network name (default camera-setup-XXXX)")
    ap.add_argument("--port", type=int, default=80, help="setupd port on the solar camera (default 80)")
    ap.add_argument("--setupd", default=HERE / "out/setupd", help="static ARM setupd (installer/dev/container-build.sh)")
    ap.add_argument("--hostapd", default=str(HERE / "out/hostapd"), help="static hostapd for the indoor camera (installer/hostapd/build.sh)")
    ap.add_argument("--indoor-build", default=INDOOR,
                    help="directory with the indoor image ak_rtsp_firmware_*.squashfs (default: build_firmware.sh's FW_DIR)")
    ap.add_argument("--flash-tool", default=REPO / "firmware/core/flash_tool", help="flash_tool for the indoor camera")
    ap.add_argument("--indoor-stock",
                    help="the indoor camera's stock APP (mtd7) from the owner's own flash backup, checked against the "
                         "pinned LSC 3215672.3 and .2 digests (needed for an install card)")
    ap.add_argument("--indoor2-stock",
                    help="optional LSC 3215672.2 stock APP dump, checked against the pinned digest when given")
    ap.add_argument("--solar-build", default=REPO / "build/av100/app2-candidate",
                    help="a firmware/board/av100/compose.py output directory (default: compose.py's default --out)")
    ap.add_argument("--hbfeed", default=REPO / "dist/aux/hbfeed", help="hbfeed for the solar camera (firmware/aux/build.sh)")
    ap.add_argument("--osl", default=REPO / "dist/aux/osl", help="osl for the solar camera (firmware/aux/build.sh)")
    args = ap.parse_args()
    if not args.backup_only and not args.indoor_stock:
        ap.error("--indoor-stock is needed for an install card (or build a --backup-only card)")
    if args.backup_only and args.indoor_stock:
        ap.error("--backup-only takes no --indoor-stock: the backup card carries no image")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        st, ssid, passphrase = stage(args, work)
        if args.image:
            out = args.out.resolve()
            make_image(st, work, out)
            print(out)
        else:
            copy_to_dir(st, args.dir)
            print(f"card ready at {args.dir}")
    print(f"setup network: {ssid}  password: {passphrase}")


if __name__ == "__main__":
    main()
