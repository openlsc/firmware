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
  build-card.py --image --restore-only BACKUP_DIR         restore card: the camera's boot loader writes the original
                                                          firmware (APP only) from this card at power-on
  build-card.py --image --update-only --indoor-stock APP.bin   update card: the boot loader writes the OpenLSC image
                                                          (APP only) at power-on; for a camera that runs OpenLSC

Inputs (each can be given explicitly; the defaults are this repository's build outputs):
  indoor image      the newest ak_rtsp_firmware_*.squashfs in --indoor-build (firmware/board/av130/build_firmware.sh)
  flash_tool      --flash-tool (make -C firmware/core flash_tool)
  solar image     --solar-build: a firmware/board/av100/compose.py output directory (card-flash/flash/)
  hbfeed, osl     --hbfeed, --osl (firmware/aux/build.sh)
  setupd, hostapd --setupd, --hostapd (installer/dev/container-build.sh, installer/hostapd/build.sh)
The indoor camera's stock APP comes only from --indoor-stock, a dump of the owner's own camera; it is checked against the
stock APPs of the model registry (kit/models/*.txt) and is not put on the card (only the digests of its model's stock
APPs are: the card writes over no other).

The setup access point gets a fresh random passphrase per build, written to SETUP.txt on the card.
Every card with the setup page says what it is in installer/payload/indoor/facts (CARD=install|backup|restore);
indoor-start.sh reads it. The update card has no setup page and no facts: only the boot loader reads it (below).
The restore card uses the boot loader's own card recovery (docs/manual/flash-and-restore.md): at power-on, before
anything in the flash runs, U-Boot reads ht_recover_fw.conf from the card root and writes the file it names over the
APP partition. The card root gets usr.sqsh4 (BACKUP_DIR/mtd7-APP.bin) and ht_recover_fw.conf (type 100 = APP only, a
new version on every build so that a remade card is never skipped as "same version"). The backup folder is checked
here (complete, of an indoor camera whose MAC is known, APP one of the stock APPs of kit/models/) and is NOT copied to the
card: no CONFIG, no Wi-Fi password, no keys. The card also carries the setup page, which only reads the flash after
the write and says whether it matches (RESTORE_MD5 in the facts); nothing on the card writes the flash from Linux.
The update card uses the same boot loader path for an OpenLSC image (built from the owner's own stock APP, which is
checked like an install card's): usr.sqsh4 + ht_recover_fw.conf (version u...) and SETUP.txt, nothing else. No hook
runs, so the camera boots straight into the new image with its settings (CONFIG) untouched.
The backup card is for the indoor camera only: the solar camera's card path needs hbfeed and osl (a firmware build) and its
access point is not proven on hardware, so the backup card carries no solar hook and that camera ignores it.
"""
import argparse
import hashlib
import lzma
import os
import re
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
sys.path.insert(0, str(REPO / "firmware/board/av100"))
from rescue_binding import check_card  # noqa: E402

# The model registry; OPENLSC_TEST_MODELS_DIR is for tests only (tests/installer_card_test.sh).
MODELS = Path(os.environ.get("OPENLSC_TEST_MODELS_DIR") or REPO / "kit/models")
SOLAR_STOCK_APP2_MD5 = "9be8aea4b368995c78a1b31ebd196dec"
# The model the tests' synthetic stock APP belongs to (OPENLSC_TEST_INDOOR_STOCK, below).
TEST_MODEL = "lsc-indoor-1080p-ak3918"


class Stock:
    """One stock APP of the model registry: the camera scripts compare the flash against its MD5 (the cameras'
    busybox has md5sum only), this script and build_firmware.sh against its SHA-256."""

    def __init__(self, model, status, sha256, md5, label):
        self.model, self.status, self.sha256, self.md5, self.label = model, status, sha256, md5, label


def load_stocks(models_dir=MODELS):
    """Every stock APP of kit/models/*.txt (supported_hardware_format=2) that has both digests. The same registry
    decides build_firmware.sh's verdict and installer/make-card.sh's checks, so a model is added in one place."""
    stocks = []
    files = sorted(Path(models_dir).glob("*.txt"))
    if not files:
        sys.exit(f"No camera records in {models_dir}")
    result = subprocess.run(["awk", "-f", REPO / "kit/read_stocks.awk", *files], stdout=subprocess.PIPE, text=True)
    if result.returncode:
        sys.exit("Invalid camera registry")
    for line in result.stdout.splitlines():
        md, status, model, sha, label = line.split(" ", 4)
        stocks.append(Stock(model, status, sha, md, label))
    # Tests only (tests/installer_card_test.sh): a synthetic file accepted as one more stock APP, since the real one
    # cannot be part of the repository.
    if os.environ.get("OPENLSC_TEST_INDOOR_STOCK"):
        t = Path(os.environ["OPENLSC_TEST_INDOOR_STOCK"]).read_bytes()
        stocks.append(Stock(TEST_MODEL, "validated", hashlib.sha256(t).hexdigest(), hashlib.md5(t).hexdigest(), "test stock"))
    return stocks


STOCKS = load_stocks()

# No "person": person detection needs the NPU helper (openlsc_npu), which the indoor image does not have yet.
INDOOR_FEATURES = "wifi,hostname,mqtt,ntp,rtsp,md"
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


def stock_facts(stocks):
    """STOCK_MD5 lists every accepted stock APP; STOCK_<md5>=label names each (the camera scripts look it up by md5)."""
    return (f"STOCK_MD5={' '.join(s.md5 for s in stocks)}\n" +
            "".join(f"STOCK_{s.md5}={s.label}\n" for s in stocks))


def indoor_image(args):
    """The newest indoor image in --indoor-build, checked (5242880 bytes, its .sha256 when there is one)."""
    images = sorted(Path(args.indoor_build).glob("ak_rtsp_firmware_*.squashfs"))
    if not images:
        sys.exit(f"no ak_rtsp_firmware_*.squashfs in {args.indoor_build}")
    indoor_img = images[-1]
    if indoor_img.stat().st_size != 5242880:
        sys.exit(f"{indoor_img} is not 5242880 bytes")
    side = indoor_img.with_name(indoor_img.name + ".sha256")
    if side.is_file() and side.read_text().split()[0] != sha256(indoor_img):
        sys.exit(f"{indoor_img} does not match its .sha256")
    return indoor_img


def check_indoor_stock(args):
    """The owner's stock APP (--indoor-stock) the image was built from: a stock APP of the model registry. Returns the
    stock APPs of its model, the only ones the card may write over: an image is built for one model, and a card made
    from one model's backup must never write a camera of another."""
    stock_app = need(args.indoor_stock, "the indoor camera's stock APP dump (--indoor-stock)")
    digest = sha256(stock_app)
    base = next((s for s in STOCKS if s.sha256 == digest), None)
    if base is None:
        known = "; ".join(s.label for s in STOCKS) or "none"
        sys.exit(f"{stock_app} is not a known stock APP (kit/models/ knows: {known})")
    return [s for s in STOCKS if s.model == base.model]


def stage_indoor_install(args, inst):
    indoor_img = indoor_image(args)
    stocks = check_indoor_stock(args)
    shutil.copyfile(indoor_img, inst / "payload/indoor/app.squashfs")
    shutil.copyfile(need(args.flash_tool, "flash_tool (make -C firmware/core flash_tool)"), inst / "payload/indoor/flash_tool")
    (inst / "payload/indoor/facts").write_text(
        "CARD=install\n" + stock_facts(stocks) +
        f"IMAGE_MD5={md5(indoor_img)}\n"
        f"FLASH_TOOL_MD5={md5(inst / 'payload/indoor/flash_tool')}\nfeatures={INDOOR_FEATURES}\n"
        f"IMAGE_NAME={indoor_img.name}\n")
    return indoor_img.name


def stage_solar(args, st, inst):
    shutil.copyfile(HERE / "card/test_shell/go", st / "test_shell/go")
    build = Path(args.solar_build) / "card-flash"
    flash = build / "flash"
    cand = need(flash / "app2-candidate.bin", "APP2 candidate (compose.py; --indoor-only builds a card without it)")
    stock2 = need(flash / "app2-stock.bin", "stock APP2")
    if md5(stock2) != SOLAR_STOCK_APP2_MD5:
        sys.exit(f"{stock2} is not the known stock APP2")
    shutil.copyfile(cand, inst / "payload/solar/app2-candidate.img")
    shutil.copyfile(stock2, inst / "payload/solar/app2-stock.img")
    # The way back to stock, inert until the owner copies the script to openlsc/rescue.sh.
    (st / "openlsc").mkdir()
    for src in [*sorted((build / "openlsc").glob("rescue-*.sh")), need(build / "openlsc/app2-stock.bin", "stock APP2 for the way back")]:
        shutil.copyfile(src, st / "openlsc" / src.name)
    check_card(cand.read_bytes(), st, SOLAR_STOCK_APP2_MD5)
    for name, src in (("hbfeed", Path(args.hbfeed)), ("osl", Path(args.osl))):
        shutil.copyfile(need(src, f"{name} (firmware/aux/build.sh)"), inst / "bin" / name)
    (inst / "payload/solar/facts").write_text(
        f"STOCK_MD5={md5(stock2)}\nIMAGE_MD5={md5(cand)}\nHBFEED_MD5={md5(inst / 'bin/hbfeed')}\n"
        f"features={SOLAR_FEATURES}\nIMAGE_FROM={Path(args.solar_build).name}\n")


def check_backup(bdir):
    """The restore card's backup folder, checked on the computer. Returns (mac, stock label)."""
    bdir = Path(bdir)
    if not bdir.is_dir():
        sys.exit(f"{bdir} is not a directory")
    sums = bdir / "MD5SUMS"
    if not sums.is_file():
        sys.exit(f"{bdir} has no MD5SUMS: the backup is incomplete (the card writes MD5SUMS last)")
    listed = {}
    for line in sums.read_text().splitlines():
        if line.strip():
            m, name = line.split(None, 1)
            listed[name.strip()] = m
    for name, m in listed.items():
        if "/" in name or not (bdir / name).is_file() or md5(bdir / name) != m:
            sys.exit(f"{bdir}/{name} is damaged or missing (MD5SUMS): copy the backup from the card again")
    if len(listed) != 8 or "mtd7-APP.bin" not in listed or "mtd6-CONFIG.bin" not in listed:
        sys.exit(f"{bdir}: MD5SUMS does not list the 8 partitions of an indoor camera (mtd0 ... mtd7-APP.bin)")
    info = {}
    if (bdir / "INFO.txt").is_file():
        for line in (bdir / "INFO.txt").read_text(errors="replace").splitlines():
            if "=" in line and not line.startswith("#"):
                k, v = line.split("=", 1)
                info.setdefault(k, v)
    model, mac = info.get("model", ""), info.get("mac", "").replace(":", "").lower()
    name = re.fullmatch(r"indoor-([0-9a-f]{12})(\.[0-9]+)?", bdir.name)
    # Older backup cards use "indoor" for the AV130 layout. Newer metadata may name the exact model.
    if model and model != "indoor" and not any(
            s.model == model and s.md5 == listed["mtd7-APP.bin"] for s in STOCKS):
        sys.exit(f"{bdir} is a backup of another camera model ({model})")
    if not mac and name:
        mac = name.group(1)
    if not re.fullmatch(r"[0-9a-f]{12}", mac):
        sys.exit(f"{bdir}: cannot tell which camera this backup belongs to (no mac= in INFO.txt, folder not indoor-<mac>)")
    if not model and not name:
        sys.exit(f"{bdir}: cannot tell that this is a backup of the indoor camera (no model= in INFO.txt, folder not indoor-<mac>)")
    labels = {s.md5: s.label for s in STOCKS}
    if listed["mtd7-APP.bin"] not in labels:
        sys.exit(f"{bdir}: its APP is not a known stock firmware, so no restore card is made from it (UART route: "
                 "docs/manual/flash-and-restore.md)")
    if (bdir / "mtd7-APP.bin").stat().st_size != 5242880:
        sys.exit(f"{bdir}/mtd7-APP.bin is not 5 MiB")
    return ":".join(mac[i:i + 2] for i in range(0, 12, 2)), labels[listed["mtd7-APP.bin"]]


def recover_conf(version, usr_size):
    """ht_recover_fw.conf: the 0x50-byte header the indoor camera's U-Boot reads from the card root before autoboot.

    0x00 char[8] magic "HT_FW"; 0x08 u32 type (decimal digits: ones = kernel uImage, tens = system root.sqsh4,
    hundreds = APP usr.sqsh4; 100 = APP only); 0x0c, 0x10, 0x14 u32 sizes of kernel, rootfs, usrfs (the file on the
    card must be exactly that long); 0x18 u32 check bundle (0 = skip); 0x1c char[36] bundle; 0x40 char[16] version
    (U-Boot writes nothing when its variable ht_fw_version already equals it). Little endian.
    """
    conf = struct.pack("<8sIIIII36s16s", b"HT_FW", 100, 0, 0, usr_size, 0, b"", version.encode())
    assert len(conf) == 0x50 and usr_size == 5242880
    return conf


def setup_text(kind, ssid, passphrase, port, solar, extra=""):
    join = f"Join the Wi-Fi network  {ssid}  with the password  {passphrase}"
    if kind == "restore":
        return ("OpenLSC restore card (AV130)\n"
                "=================================================\n\n"
                f"This card puts the original firmware back on ONE camera: {extra}.\n"
                "The camera's boot loader does it at power-on: it reads the original firmware (usr.sqsh4, from your backup)\n"
                "from this card and writes it over the firmware part (APP) of the flash. Nothing else is restored: the\n"
                "settings (CONFIG) are not touched, so the original firmware must be set up again in its app.\n\n"
                "1. Power the camera off, insert this card, power the camera on.\n"
                "2. Wait until the camera starts with its original firmware (about a minute). Keep it powered.\n"
                f"3. Optional check: {join}\n"
                "   and open  http://172.14.10.1/ . The page reads the flash and says whether the original firmware is back.\n"
                "4. Power the camera off and take the card out.\n\n"
                "WARNING: this card writes whatever camera with this boot loader it is put in at power-on, without asking. Use it only in\n"
                "the camera the backup came from.\n"
                "The card works once: the firmware deletes ht_recover_fw.conf at boot. For another try, make the card again\n"
                "(installer/make-card.sh restore) and write it to the card again.\n"
                "If the camera does not start: make the card again and retry. If that does not help, the camera needs the\n"
                "UART route: docs/manual/flash-and-restore.md.\n\n"
                "This card holds the vendor's firmware from your camera: do not publish it. Logs: installer/log/.\n")
    if kind == "update":
        return ("OpenLSC update card (AV130)\n"
                "================================================\n\n"
                f"This card writes OpenLSC ({extra}) onto an AV130 camera that already runs OpenLSC.\n"
                "The camera's boot loader does it at power-on: it reads the new firmware (usr.sqsh4) from this card and\n"
                "writes it over the firmware part (APP) of the flash. The settings (CONFIG: Wi-Fi, camera name, stream\n"
                "password, MQTT) are not touched: the camera comes back on its network as before.\n\n"
                "1. Power the camera off, insert this card, power the camera on.\n"
                "2. Keep it powered for 3 minutes. The first minute is the write: do not cut the power then.\n"
                "3. Check that the camera is back (video, Home Assistant, or  GET fw.version  on port 8091).\n"
                "4. Power the camera off, take the card out, power it on.\n\n"
                "WARNING: this card writes whatever camera with this boot loader it is put in at power-on, without asking. Use it only in\n"
                "the camera whose backup it was built from, and only while that camera runs OpenLSC: a camera with the\n"
                "original firmware needs the install card (it makes the backup and sets Wi-Fi and the passwords).\n"
                "The card works once: the firmware deletes ht_recover_fw.conf at boot. For another try, make the card again\n"
                "(installer/make-card.sh update) and write it to the card again.\n"
                "If the camera does not come back: power it off and on once more with the card in. If it still does not\n"
                "come back, the restore card puts the original firmware back: docs/manual/flash-and-restore.md.\n\n"
                "This card holds a firmware built from your camera's own files: never share it.\n")
    if kind == "backup":
        return ("OpenLSC backup card (AV130)\n"
                "================================================\n\n"
                "This card only makes a backup. It writes nothing to the camera.\n\n"
                "1. Power the camera off, insert this card, power the camera on.\n"
                f"2. Wait 1 to 2 minutes. {join}\n"
                "3. Open  http://172.14.10.1/  and press Back up.\n"
                "4. When the page says the backup is done: power the camera off and take the card out.\n"
                "5. Copy the folder backup/ from this card to your computer, and keep a second copy somewhere else.\n\n"
                "Never share the backup: it holds your Wi-Fi password and the camera's own keys.\n"
                "Logs: installer/log/.\n")
    solar_url = f"  or  http://192.168.66.1{'' if port == 80 else ':' + str(port)}/  (solar camera)" if solar else ""
    return ("Camera installer card\n=====================\n\n"
            "1. Insert this card into the camera (stock firmware) and power it on.\n"
            f"2. {join}\n"
            f"3. Open  http://172.14.10.1/  (AV130 camera){solar_url}.\n"
            "4. Fill in the settings and press Install. The camera backs up its flash to backup/ on this card first.\n\n"
            "Logs: installer/log/. After a successful run the hooks are renamed to *.done; rename them back to run again.\n"
            "Keep backup/ safe: it is the only copy of this camera's original flash.\n")


def stage_update(args, work):
    """Update card: only the boot loader's card recovery files (usr.sqsh4 = the OpenLSC image, ht_recover_fw.conf with
    a new u... version), SETUP.txt and the manifest. No hook, no setup page, no flash_tool: nothing on the card runs on
    the camera, and the firmware that starts after the write is the new one with its settings untouched."""
    st = work / "stage"
    (st / "installer").mkdir(parents=True)
    indoor_img = indoor_image(args)
    check_indoor_stock(args)
    shutil.copyfile(indoor_img, st / "usr.sqsh4")
    version = "u" + secrets.token_hex(5)
    (st / "ht_recover_fw.conf").write_bytes(recover_conf(version, (st / "usr.sqsh4").stat().st_size))
    extra = f"{indoor_img.name}, recovery version {version}"
    (st / "SETUP.txt").write_text(setup_text("update", None, None, args.port, False, extra))
    lines = ["Camera update card", f"indoor image: {indoor_img.name} (as usr.sqsh4, md5 {md5(st / 'usr.sqsh4')})",
             f"recovery version: {version}", "SHA-256:"]
    for p in sorted(st.rglob("*")):
        if p.is_file() and p.name != "MANIFEST.txt":
            lines.append(f"{sha256(p)}  {p.relative_to(st)}")
    (st / "installer/MANIFEST.txt").write_text("\n".join(lines) + "\n")
    assert not list(st.glob("*.bin")), "a *.bin at the card root would be flashed by the indoor stock tf_update.sh"
    return st, None, None, extra


def stage(args, work):
    if args.update_only:
        return stage_update(args, work)
    kind = "backup" if args.backup_only else "restore" if args.restore_only else "install"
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
    extra = ""
    if kind == "install":
        image_name = stage_indoor_install(args, inst)
    elif kind == "restore":
        mac, label = check_backup(args.restore_only)
        bdir = Path(args.restore_only)
        # The boot loader's card recovery: usr.sqsh4 + ht_recover_fw.conf at the card root (see recover_conf).
        shutil.copyfile(bdir / "mtd7-APP.bin", st / "usr.sqsh4")
        version = "r" + secrets.token_hex(5)
        (st / "ht_recover_fw.conf").write_bytes(recover_conf(version, (st / "usr.sqsh4").stat().st_size))
        (inst / "payload/indoor/facts").write_text(
            "CARD=restore\n" + stock_facts(STOCKS) +
            f"RESTORE_MD5={md5(st / 'usr.sqsh4')}\nRESTORE_MAC={mac}\nRECOVER_VERSION={version}\nfeatures=\n")
        extra = f"the camera with MAC {mac} ({label})"
        image_name = f"none (restore card for {mac}, recovery version {version})"
    else:
        # backup card: the stock digests only name the firmware on the page; no image, no flash_tool.
        (inst / "payload/indoor/facts").write_text("CARD=backup\n" + stock_facts(STOCKS) + "features=\n")
        image_name = "none (backup card)"

    if solar:
        stage_solar(args, st, inst)

    (st / "SETUP.txt").write_text(setup_text(kind, ssid, passphrase, args.port, solar, extra))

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
    return st, ssid, passphrase, extra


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
    kind.add_argument("--restore-only", metavar="BACKUP_DIR",
                      help="restore card for one indoor camera, made from this backup folder (backup/indoor-<mac>/ from an "
                           "installer or backup card): the boot loader writes its APP back at power-on (APP only; the "
                           "backup folder itself is not put on the card)")
    kind.add_argument("--update-only", action="store_true",
                      help="update card for an indoor camera that runs OpenLSC: the boot loader writes the image (from "
                           "--indoor-build, built from --indoor-stock) at power-on; no hook, no setup page, settings kept")
    ap.add_argument("--indoor-only", action="store_true", help="leave the solar camera's hook and payload out")
    ap.add_argument("--ssid", help="setup network name (default camera-setup-XXXX)")
    ap.add_argument("--port", type=int, default=80, help="setupd port on the solar camera (default 80)")
    ap.add_argument("--setupd", default=HERE / "out/setupd", help="static ARM setupd (installer/dev/container-build.sh)")
    ap.add_argument("--hostapd", default=str(HERE / "out/hostapd"), help="static hostapd for the indoor camera (installer/hostapd/build.sh)")
    ap.add_argument("--indoor-build", default=INDOOR,
                    help="directory with the indoor image ak_rtsp_firmware_*.squashfs (default: build_firmware.sh's FW_DIR)")
    ap.add_argument("--flash-tool", default=REPO / "firmware/core/flash_tool",
                    help="flash_tool for the indoor camera (install card only)")
    ap.add_argument("--indoor-stock",
                    help="the indoor camera's stock APP (mtd7) from the owner's own flash backup, checked against the "
                         "stock APPs of kit/models/ (needed for an install or update card)")
    ap.add_argument("--solar-build", default=REPO / "build/av100/app2-candidate",
                    help="a firmware/board/av100/compose.py output directory (default: compose.py's default --out)")
    ap.add_argument("--hbfeed", default=REPO / "dist/aux/hbfeed", help="hbfeed for the solar camera (firmware/aux/build.sh)")
    ap.add_argument("--osl", default=REPO / "dist/aux/osl", help="osl for the solar camera (firmware/aux/build.sh)")
    args = ap.parse_args()
    if not args.backup_only and not args.restore_only and not args.indoor_stock:
        ap.error("--indoor-stock is needed for an install or update card (or build a --backup-only or --restore-only card)")
    if (args.backup_only or args.restore_only) and args.indoor_stock:
        ap.error("--backup-only and --restore-only take no --indoor-stock: those cards carry no image")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        st, ssid, passphrase, extra = stage(args, work)
        if args.image:
            out = args.out.resolve()
            make_image(st, work, out)
            print(out)
        else:
            copy_to_dir(st, args.dir)
            print(f"card ready at {args.dir}")
    if ssid:
        print(f"setup network: {ssid}  password: {passphrase}")
    if args.restore_only:
        print(f"restore card for {extra}. At power-on it writes the original firmware into ANY camera with this boot loader it is put "
              "in: use it only in that camera. It holds the vendor's firmware: do not publish it.")
    if args.update_only:
        print(f"update card ({extra}). At power-on it writes this OpenLSC image into ANY camera with this boot loader it is put in: use "
              "it only in the camera it was built for, while that camera runs OpenLSC. Never share it.")


if __name__ == "__main__":
    main()
