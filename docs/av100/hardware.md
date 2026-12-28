# LSC 3225730 hardware

The LSC 3225730 is a battery-powered pan/tilt camera with a solar input. Two processors share the work: an Anyka
AK3918AV100N runs Linux and does video, audio, motors and storage; an AICSemi AIC8800MC handles Wi-Fi and BLE and
supervises power. The host only runs while the AIC lets it (see [power.md](power.md) and [oslink.md](oslink.md)).

## Components

| Component | Identification |
|---|---|
| Host SoC | Anyka AK3918AV100N. The SPL contains `AK3918AV100N_V1` (offset `0x8c28`). ARMv5TE, 64 MB RAM, of which about 20.6 MB is available to user space under the stock kernel. |
| Host flash | 8 MiB SPI NOR, SOP-8, package marked as a Zetta ZD25Q64D. JEDEC ID `5E 40 17`, 8 MiB by SFDP. |
| Wi-Fi/BLE and supervisor | AICSemi AIC8800MC, connected to the host over SDIO, with a coaxial lead to a separate antenna. 2 MiB internal NOR. See [aic8800mc.md](aic8800mc.md). |
| Auxiliary MCU | Puya PY32F002B (QFN-20), with nearby `SWC` and `RST` pads. Its connections to the host, the PIR and the power rails are not traced. |
| Image sensor | SmartSens SC431AI (MIPI, 2560 × 1440), identified from the two profile labels in the stock tuning file. |
| Audio | Microphone, 8 Ω 2 W speaker, an eight-pin amplifier near the speaker connector. |
| Pan/tilt | Two stepper motors on multiwire connectors; a ULN2803-type Darlington array (QFN-20) is the likely driver. |
| PIR | Built-in passive infrared sensor; wakes the camera from deep sleep. |
| Lights | IR LEDs, a white LED, a mechanical IR-cut filter. |
| Storage | microSD socket on the main board. |

## Pads and consoles

**AIC diagnostic UART.** A group of four pads on the sensor side of the board, labelled `G T R 3V3`. G is
ground; T idles high at 3.3 V on battery. The AIC console runs at **921600 baud, 8N1** on T (AIC TX) and R (AIC
RX). It prints timestamped diagnostics (for example `CMD_GET_DATA` lines with battery voltage and current) and
accepts console commands; see [aic8800mc.md](aic8800mc.md#console). With USB power and the battery
disconnected, the 3V3 pad measured only about 1 V.

**Host console.** The boot environment selects `ttySAK0` at 115200 8N1, and the stock `inittab` runs a
respawning root shell on it (the `getty` entry is commented out). The device tree enables `uart0@20130000` with
pinctrl group `0x11` (SoC pins `0x34` and `0x33`). The board location of these pins is not identified.

**SPI programmer.** A CH341B programmer with a SOIC-8 clip, running at 3.3 V (supply and idle CS measured at
3.3 V), reads the host flash in circuit. Two independent reads compared equal. An in-circuit write has not been
tested.

## Flash layout

Both copies of the U-Boot environment describe this layout. The partitions cover the 8 MiB without gaps.

| Offset | Partition | KiB | mtdblock | Contents |
| --- | --- | ---: | ---: | --- |
| 0x000000 | SPL | 64 | 0 | Anyka SPL (Falcon-style boot) |
| 0x010000 | ENV | 4 | 1 | U-Boot environment |
| 0x011000 | ENVBK | 4 | 2 | environment backup |
| 0x012000 | DTB | 64 | 3 | device tree |
| 0x022000 | KERNEL | 3432 | 4 | uImage, Linux 4.4.282 (header and payload CRC32 valid) |
| 0x37C000 | ROOTFS | 16 | 5 | 15-entry cpio read by the SPL |
| 0x380000 | FACTORY | 16 | 6 | factory data |
| 0x384000 | PARAM | 128 | 7 | parameters |
| 0x3A4000 | CONFIG | 128 | 8 | stock: Tuya state (JFFS2); OpenLSC: settings at `/etc/config/openlsc` |
| 0x3C4000 | APP2 | 4272 | 9 | fast fs: tuning file, modules, `app_fast`, initrd; see [app2-format.md](app2-format.md) |
| 0x7F0000 | AK_CONFIG | 64 | 10 | JFFS2, mounted by the kernel at `/etc/jffs2` |

The mtdblock numbers for CONFIG, APP2 and AK_CONFIG are the ones used at run time; the others follow the
partition order.

FACTORY, PARAM, CONFIG and the AIC's own flash hold unit-specific data (MAC address, calibration, keys). Keep a
verified backup of the whole flash before writing anything, and do not publish it.

## Stock software versions

Two stock versions are known. `compose.py` tells them apart by the SHA-256 of the SPL, DTB, KERNEL and APP2
partitions (`STOCK_VERSIONS`), needs all four to belong to the same version, and checks `etc/app_swver` against it. A
mixed or unknown set is refused.

| `etc/app_swver` | Version | Status | What `compose.py` writes |
|---|---|---|---|
| `0x061033` | 6.10.33 | the reference: OpenLSC images flashed and running | the rehearsal card and the flash outputs |
| `0x061042` | 6.10.42 | reported on one unit (issue #15), rehearsal only | the rehearsal card only: no `APP2.bin`, `CONFIG.bin`, `flash-full.bin`, `card-flash/` or stock restore files (`restore-stock.sh` only knows 6.10.33) |

- Kernel: Linux 4.4.282, AnyCloud39AV100 SDK V1.08 kernel.
- APP2 initrd: a legacy LZ4 stream that decompresses to a 5,399,040-byte newc archive with 137 entries.
  `etc/app_hwver` `0x070000` and `etc/Version` SDK V1.02.05, on both versions. The APP2 header area contains the string
  `6.107-26031903` on 6.10.33 and `6.107-260702` on 6.10.42, whose kernel was built on 2026-07-01.
- `etc/mcu_swver` `0x061006` and `etc/mcu_hwver` `0x070000` describe the AIC firmware and agree with its boot log.
- Tuning file: `216-15fps-mo.conf` on 6.10.33 and `216-15fps-mo_0702.conf` on 6.10.42 (188,512 bytes, version 7, 24
  modules and a 159-register sensor section), tuning tool 6.107, two SC431AI profiles at 2560 × 1440; the file name says
  15 fps and the profile metadata 30 fps. The camera runs at 15 fps (see [media.md](media.md)). `main.sh` needs exactly
  one `/mnt/216-15fps-mo*.conf`.
- APP2 lists `aic8800_netdrv.ko` (the OSLINK/SDIO driver) and `ak_npu.ko` 1.0.01 (see [npu.md](npu.md)).

## Stock start-up

`etc/inittab` runs `etc/init.d/rcS`, which runs `rc.local`, which starts `bin/main.sh`. That script sets up
loopback and starts `app_media` (video, audio, detection) and `app_boot` (OSLINK, Wi-Fi, Tuya, sleep policy). The
kernel has already started `/mnt/app_fast` from APP2 for a fast first frame.

- `bin/check_sleep.sh` polls for `/tmp/sleep_flag` every 0.1 s; when it appears it stops `app_watchdog`,
  `app_boot` and `app_media`, unmounts `/tmp/usr_config` and exits.
- `/bin/check_test_shell.sh` runs every visible file in the card's `test_shell` directory in `ls` order. This is
  the stock SD hook used for bench work before flashing.
- BusyBox (58 applets) includes `sh`, `telnetd`, `httpd`, `devmem` and `awk`, but no `grep`, `nc`, `head`,
  `cut`, `sed`, `tr` or `wc`. `telnetd` has no link and is not started by stock.
- Two DHCP server configurations ship: `/etc/udhcpd.conf` (pool 192.168.0.20–254) and `/etc/config/udhcpd.conf`
  (on `wlan0`, pool 172.14.10.1–52). In AP mode the camera itself is at 192.168.66.1 on `iot0`.
- A `hostapd` configuration for `wlan0` ships but is not used; Wi-Fi is the AIC's job.

## Stock Tuya state in CONFIG

Stock keeps its cloud state in CONFIG (mounted at `/tmp/usr_config`): `tuya_user.db`, a backup copy and
`tuya_enckey.db`. OpenLSC deletes these files at the first boot; back up CONFIG first if they matter.

`tuya_user.db` has a 28-byte little-endian header (CRC32, version 2, data bytes, data offset, `0x55aa55aa`,
capacity 512, record count), followed by 56-byte descriptors and encrypted record data. Records are encrypted
with AES-128-ECB and PKCS#7 padding. The key is the 16-byte `tuya_enckey.db` with its bytes permuted to the order
`[9,8,11,10,13,12,15,14,1,0,3,2,5,4,7,6]`. The records on an unpaired camera are `tuya_seed`, `gw_bi`, `gw_wsm`,
`gw_di` and `gw_ai`; on an unpaired camera the activation and broker fields are empty.

## GPIO map

From the stock scripts (`/sbin/ir`, `/sbin/led`), the stock `app_media` and live tests.

| Function | GPIO | Notes |
|---|---|---|
| IR-cut A / B | 65 / 66 | pulsed 0.2 s, then both 0; night: A=0 B=1, day: A=1 B=0 |
| IR LEDs | 2 (IR_EN) + 48 (LED_PWM) | |
| White LED | 3 (+ 48) | |
| Speaker amplifier enable | 37 | 1 while playing, 0 idle (stock writes 1 to enable although the device tree flags the pin active-low) |
| Speaker supply | 98 | set to 1 once at start and left on |

Motors are `/dev/motor0` (tilt) and `/dev/motor1` (pan) from `ak_motor.ko`; see [media.md](media.md#pan-and-tilt).
The NPU is `/dev/npu` (misc 10,61, IRQ 27).
