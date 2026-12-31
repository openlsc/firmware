# APP2 format and the OpenLSC image

APP2 (4,272 KiB at flash `0x3C4000`, see [hardware.md](hardware.md#flash-layout)) holds everything the board runs
after the kernel: the ISP tuning file, the kernel modules, `app_fast` and the initrd. It is an Anyka "fast fs"
(`FAST V1.0.07` in the SPL, `Anyka-Fast-V1.0.07` in the kernel). The format below was decoded from the stock SPL
(Thumb, load base `0x80effa00`, loader at `0x80f02044`) and from the kernel's fast-init parser (raw Image at
`0xc0008000`, function `0xc047b898`).

`firmware/board/av100/app2.py` unpacks and repacks it. Repacking the stock partition reproduces it byte for byte.
`firmware/board/av100/compose.py` builds the OpenLSC APP2 from the stock one.

## Boot path

1. U-Boot's environment reads only KERNEL and DTB (`boot_normal`). The SPL boots Linux directly (Falcon style)
   and also copies the first `0x19000` bytes of APP2 to `0x81200000` (DTB address − 1 MiB). If the header starts
   with `F\n<run_len>\n` (at most `0x5fffff`), it preloads that many bytes to `0x83a00000`. Stock has no `F` line.
2. The SPL reads the number on the `S` line as the length of the ROOTFS cpio to load (stock 2048; the 15-entry
   ROOTFS archive is 1,872 bytes).
3. The kernel parses the same header, reads the payloads, writes them to `/mnt/<name>`, loads the `&` modules in
   list order, starts the `*` files with the `v` parameters as hex arguments (`/mnt/app_fast 05 02 02 04`, before
   init), and unpacks the `#` payload as the initrd (legacy LZ4 + newc).
4. AK_CONFIG (mtdblock10) is mounted at `/etc/jffs2` before user space. CONFIG (mtdblock8) is mounted by user space:
   stock `app_boot` mounts it at `/tmp/usr_config`, OpenLSC's `main.sh` at `/etc/config/openlsc`.

## Header grammar

```
[F\n<run_len>\n]                    optional SPL preload length
S\n<rootfs_len>\n                   ROOTFS cpio length for the SPL
[\n...]                             newline filler: the kernel skips to '[' (app2.py uses it for alignment)
[<name>]<type>\n                    one per file, at most 30 (0x1e); the kernel scans at most 0x3ff header bytes
[?\n<4 bytes>]                      check bytes (stock: the initrd's first 4 bytes, the LZ4 legacy magic)
<size>\n                            decimal
E\n                                 end of the file list
v\n<b0 b1 b2 b3 [sub_res] [fps] [drop] [ae]>e\n   fast-start parameters; kernel limits b0≤10, b1≤3, b2≤2,
                                    fps≤30, drop≤30, fast_ae≤16; or "-Z<text>" for a program to parse
```

| Type | Code | Meaning |
|---|---|---|
| (none) | 0 | plain file (the tuning `.conf`) |
| `*` | 1 | executable, started by the kernel |
| `&` | 2 | kernel module |
| `#` | 3 | initrd |
| `$` | 4 | parameter |
| `!` | 5 | ? |
| `@` | 6 | config file read from the CONFIG (or CONFIG2) partition instead of APP2 (at most 4) |
| `.` | 7 | ? |

Stock has no `@` entries, so CONFIG holds nothing the boot needs.

Payloads follow the header back to back in list order (`@` files take no space). Stock payloads all start 4-byte
aligned because the header and all sizes happen to be multiples of 4. The image then has zero fill to the next
4 KiB sector and `0xFF` (erased) to the partition end. There is no checksum beyond the 4 check bytes.

Stock: header 240 bytes, 10 files, payload end 3,808,884, parameters `05 02 02 04 00 1e 00 04`.

## The OpenLSC image

`compose.py` starts from verified stock partitions and changes only the initrd. It edits the stock newc archive
entry by entry, so kept files keep their bytes and metadata. Vendor files are never part of the source tree; the
build reads them from the owner's own stock dump.

- **Removed:** `app_boot` with all its multi-call links (`iot`, `fota`, `ota`, `upmtd`, `param`, `factory`, `ao`,
  `app_watchdog`), `app_media` and its data (`svp_param.bin`, `ak_font_16.bin`), `minota`, and the SD OTA,
  `test_shell`, sleep and factory scripts. Together these are the Tuya stack, every flash writer, and every path
  that ran card files. (With the NPU option, `app_media` and `svp_param.bin` are kept as data for the person
  detector; see [npu.md](npu.md).)
- **Replaced:** `bin/main.sh` and `sbin/reboot` from `firmware/board/av100/overlay/`. Stock `reboot` ran
  `iot reset` through `app_boot`; the replacement stops the heartbeat holders so the AIC resets the board, and
  falls back to `busybox reboot -f`.
- **Added:** the main program, `hbfeed`, `osl`, the relay client, the FAT/exFAT `fsck` tools, a 128 KiB erased
  block for CONFIG recovery, the rescue allowlist and an image identifier.
- **Unchanged:** the kernel, the modules, `app_fast`, the tuning file, the fast-start parameters, the serial root
  shell on `ttySAK0`, and every other partition.

### `main.sh` boot order

1. Start `hbfeed` on netlink port 778, so the heartbeat runs from the first second.
2. Mount CONFIG as JFFS2 at `/etc/config/openlsc`. If that fails, erase it once and retry; if it still fails, keep the
   settings in RAM. Remove the stock Tuya files.
3. Crash-loop guard: a counter on CONFIG counts consecutive short boots. After 4 in a row, run safe mode (rescue
   hook and a heartbeat-only window, no main program); retry the main program on every 5th short boot.
4. `insmod ak_motor`, `ak_mmc` and `exfat` (stock `app_media` used to load them).
5. Kill `app_fast` and wait until its encoder channel is gone from `/proc/venc/stat` (see
   [media.md](media.md#app_fast-and-the-stale-encoder)).
6. Provision from the card's `openlsc/` directory: `wifi.env` (`SSID=`, `PASS=`), `mqtt.env` (`MQTT_HOST`,
   `MQTT_PORT`, `MQTT_USER`, `MQTT_PASS`), `power.conf`, `ntp.conf`, `relay/` (`ca.pem`, `cert.pem`, `key.pem`,
   optional `address` and `time-key`) and `aic-mqtt.conf`. Each file is parsed rather than sourced, imported once
   into CONFIG (mode 0600 for secrets), then renamed `*.imported` on the card. Write default power settings when
   none exist.
7. Guarded rescue: run `openlsc/rescue.sh` only if its MD5 is in the image's allowlist or in CONFIG's `rescue.md5`.
   This is not cryptographic; it keeps stray card files from running as root.
8. Send GET_MAC from port 779 until `iot0` has the board MAC (see [oslink.md](oslink.md#get_mac-0x25-and-the-iot0-address)).
9. Hand the heartbeat to the main program. If it exits, `hbfeed` takes the heartbeat back.
10. Once the main program reports the network, send `0x62 01` and start the relay client (restarted while the main
    program runs).
11. Reset the short-boot counter on a wake from sleep, on a sleep request, or once the main program has run 60 s.
12. Field log: the tails of this boot's logs go to `openlsc/log/` on the card every 15 s; the three previous boots are
    kept, plus the last boot with an unusual wake reason and the last boot without a network. `openlsc/logs/` on the
    card additionally turns on a 3 s log mirror for bench work.

**Fallback sleep.** In safe mode and after a main-program exit, the heartbeat runs only for a 3-minute rescue
window. A rescue script can create `/tmp/openlsc.hold` to extend it to at most 30 minutes. Then `osl` sends the same
0x18 deep-sleep frame the main program uses. If the board is still awake 20 s later, the heartbeat stays off and
the AIC resets it. Either way the board reaches a next boot, so the retry happens and a stuck host cannot drain
the battery. Safe mode has no Wi-Fi (only the main program drives it), so recovery there is through the card and
the UART.

### Build checks

`compose.py` checks the stock input hashes, the `AK3918AV100N` SPL string, `app_hwver` `0x070000`, that added
binaries are static ARM, no links into removed files, newc and LZ4 round trips, an initrd no larger than stock
(compressed and uncompressed), no secret values anywhere in the image, exactly one ISP tuning file under the name
`main.sh` uses, and that the result unpacks to exactly the intended files with stock types, parameters and `S` value.
`rescue_binding.py` then reads the image and both cards back: the allowlist, the restore script, the stock APP2 on the
card and the one-shot installer must all belong to the APP2 the image was built from. `own_risk_card.py` checks an image
the owner wants to flash from a card: the APP2 format, the initrd, and that it was built from the owner's backup. `firmware/board/av100/test_app2.py` runs synthetic
format tests. `firmware/board/av100/test_main_sh.sh` runs `main.sh` under BusyBox ash in a container with
hardware stubs, covering provisioning, the rescue guard, the restore to stock, the erase fallback, safe mode, the fallback sleep and the
counter.

### Not verified

- Whether the AIC honours a 0x18 frame from `osl` when no main-program session ran (the reset fallback covers a
  refusal).
- The AIC's heartbeat deadline when nothing ticks before `main.sh` starts (stock `app_boot` started at a similar
  point).
- Recovery by writing the flash with a CH341B clip (two reads are verified, a write is not); the host UART pads
  are not identified.
