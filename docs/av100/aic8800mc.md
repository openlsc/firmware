# AIC8800MC firmware

The AICSemi AIC8800MC is the camera's Wi-Fi/BLE radio and its always-on supervisor. It runs a vendor RTOS
application (Cortex-M4) from its own internal flash, talks to the Anyka host over SDIO (OSLINK, see
[oslink.md](oslink.md)), powers the host on and off, and keeps time and PIR wake while the host sleeps.

OpenLSC does not replace or modify the AIC firmware. It drives the stock firmware over OSLINK. This document
records what is known about that firmware, why connected standby (radio stays online while the host is off)
is experimental, and the constraints any future patch must respect.

## Identification

| Item | Value |
|---|---|
| Boot ROM banner | AICSemi Bootrom, dated Aug 4 2022 |
| RTOS version | v6.5.3.13 |
| HWVER / SWVER | `00070000` / `00061006` (GET_INFO reports `0x00070000` / `0x10060006`) |
| Application build | user build dated Jun 12 2026, git `8540466` |
| Current image | version `1781270174`, 724,112 bytes, CRC32 `0x12D21305`, SHA-256 `3548a0b9e1db2819f92eaea1255dffc369b32f9ae9ab564da4fc0f17876234de` |
| Internal NOR | 2 MiB, JEDEC ID `0xC86515`, block protection enabled by stock (`flashp get` = 1) |

Cold boot, as logged on the console: ROM countdown `count=4` … `count=0`, `Ready to boot...`, `Bootloader start`,
the RTOS banner, `SOC Power On` at about 0.07 s, SDIO ready and `CMD_INIT_SYNC` at about 1.4 s. An unpaired stock
camera then requests AP mode and BLE advertising.

## Console

The diagnostic UART (pads `T`/`R`, see [hardware.md](hardware.md#pads-and-consoles)) runs at 921600 baud, 8N1.
If nothing comes back, swap RX and TX. The running firmware shows an `aic> ` prompt. Relevant commands:

| Command | Effect |
|---|---|
| `h` | help |
| `r <addr> <cnt> <sz>` | read memory (`.b`/`.h` sizes) |
| `sleep` | "no wifi sleep" |
| `wsleep` | "wifi sleep": host power-down while Wi-Fi and the MQTT session stay up (see below) |
| `scan` | Wi-Fi scan from the console (not reachable from the host) |
| `flashp get` | flash block protection state |

The console interleaves asynchronous diagnostics with command output; a memory dump parser must skip them and
still require complete, contiguous address lines. **The stock firmware prints the Wi-Fi password on this
console.** Treat console captures as secret.

The console only reads the UART receive register (`0x40032000`). No stock host binary contains console command
strings or opens a tty to the AIC, so console commands cannot be issued from the host. The stock CLI's
`iot scan` is OSLINK 0x64, a separate path.

## Flash layout

The internal NOR is mapped at `0x08000000` (code) and also through a raw window at `0x04000000`.

| Address | Content |
|---|---|
| `0x08000000` | bootloader (20 KiB) |
| `0x08005000` | `IMGI` header of the current image |
| `0x08006000` | current image (Thumb code, executed in place) |
| `0x080B8000` | backup header (zeroed on the unit examined) |
| `0x08156000` | `IMGH` header of the OEM upgrade slot |
| `0x08157000` | upgrade payload: LZMA stream |
| `0x081BB000` | FMACFW slot (no header on the unit examined) |

The upgrade slot location differs from the AICSemi SDK's default (`bootloader_fw_lzma.h` places the upgrade area
at `0x08136000`); the OEM bootloader and the OTA handler use `0x08156000`. Wi-Fi and calibration data live in
the same flash.

Header words read from a stock unit:

| Address | Words | Meaning |
|---|---|---|
| `0x08005000` | `49474D49 08006000 000B0C90 12D21305` | `IMGI`, load address, size, CRC32 |
| `0x08006000` | `00172400 08006175 0800B08D 08009611` | initial SP, reset vector, NMI, HardFault |
| `0x08156000` | `48474D49 08157000 00069F6E EA2D15F1` | `IMGH`, payload address, LZMA length, CRC32 |

The stock upgrade slot holds a 434,030-byte LZMA stream that decodes byte for byte to the current image. The
bootloader checks the upgrade header and payload CRC and installs a valid upgrade into the current slot, unless
its version equals the current one. Restoring only the current slot therefore lets a still-valid modified upgrade
be reapplied; restore the upgrade slot.

The reset handler (`0x08006174`) copies two initialised-data ranges from flash to RAM: `0x080b5710..0x080b5b7c` to
`0x00130280` and `0x080b5bc0..0x080b6c90` (to the end of the image) to `0x0014c1a8`. Zero runs inside these
ranges are data (for example newlib's `_reent`), not free space.

## Boot ROM recovery console

Pressing Enter during the ROM countdown on a cold boot prints `Boot abort` and a `Boot >` prompt. Its commands
include `r` (read), `crc`, `x` (Xmodem-1k receive), `g` (go) and `e` (execute). SRAM at `0x00100000` accepts
Xmodem transfers and reads back correctly. Read-only checks of a stock unit:

```text
r 0x08005000 8
r 0x08006000 8
r 0x08156000 8
crc 1 0x08006000 0xb0c90      -> 0x12D21305
crc 1 0x08157000 0x69f6e      -> 0xEA2D15F1
g 1 0x08000000                -> normal stock boot
```

**An Xmodem ACK does not mean the flash was written.** With block protection enabled, all blocks of a transfer to
the flash are acknowledged and nothing changes. Writing needs block protection cleared, the data staged in SRAM,
the ROM erase and write routines called with no UART traffic during programming, a CRC check of the result, and
protection restored. Streaming Xmodem directly to flash failed mid-transfer even with protection off. This
procedure has restored the stock upgrade slot of one camera. The restore tooling is not part of OpenLSC.

The AICSemi SDK's [Generic User Guide, §7.3](https://gitee.com/im-eks-dev/aic8800-sdk/blob/release/v6.5.8.6/docs/UserGuide/GenericUserGuide-v1.2.03.pdf)
describes the ROM downloader for the evaluation board (921600 baud, Xmodem-1k); its documented upload erases
flash. The [Fhostif guide](https://gitee.com/im-eks-dev/aic8800-sdk/blob/release/v6.5.8.6/docs/UserGuide/Fhostif-UserGuide.pdf)
documents an SDIO virtual NIC, low-power states and host power control, but leaves the host power GPIO to the
board designer. The SDK targets are a starting point for a replacement AIC application, not drop-in images for
this camera. The stock host driver has no `request_firmware` import: the AIC always boots from its own flash.

## Connected standby in the stock image

Addresses: AIC addresses refer to the current image at `0x08006000`; host addresses refer to the reference
`app_boot` in [oslink.md](oslink.md#reference-binary). These are static findings unless stated.

### The 0x11 keepalive

The host's sleep path (`0x581f4`) configures the PIR, builds a login record and sends OSLINK 0x11 (payload in
[oslink.md](oslink.md#connected-standby-0x11)). The AIC dispatcher (`0x0801280c`) posts an internal event handled
by `0x08016538`, emits 0x5c and continues into low-power setup. `0x08016110` opens a TCP connection, sends the
host's login bytes and reads up to 512 bytes of response.

- The login record is proprietary: length-prefixed identity and authorisation fields, HMAC-SHA256 over a body
  with time and random strings, and fields encrypted with AES-128-CBC.
- **The AIC does not validate the server's response** and authenticates neither the server nor wake messages.
  The receive task (`0x080154f8`) can queue a network wake (reason 0x21) from a record header without checking a
  message authenticator. A socket close takes a separate wake path (0x22).
- The keepalive interval is nominally 60 s with shorter retries.
- **On setup failure the AIC reboots itself:** after three attempts it logs `keepalive error!!! wait reboot`,
  waits 5 s and calls a non-returning reboot routine. The host cannot cancel this.
- 0x7a and 0x7b, despite their "MQTT sleep" labels, enter the same proprietary TCP setup.

This path cannot give an authenticated standby that fails safe (host stays awake when setup fails). OpenLSC does
not use it.

### The AIC's own MQTT client

OSLINK 0x70 configures and connects an MQTT 3.1.1 client in the AIC, 0x71 disconnects, 0x72 subscribes.
Received publishes come to the host as 0x74.

- Transport is plain TCP: no TLS, no CA, no broker identity check. The broker can require a user name and
  password, but the AIC cannot tell a real broker from an impostor. Use an isolated network and a dedicated
  account.
- Three failed connection attempts reach the same non-returning reset path as 0x11. The sleeping-state MQTT
  heartbeat handler also has a reset branch.
- Verified with the host awake: the client connects to a local broker with credentials and a 45 s keepalive, and
  disconnects on 0x71.
- Stock 0x18 (deep sleep) tears the MQTT session down before the host is powered off.

### `wsleep` keeps the session

The console's `wsleep` handler takes the host power-down path and sets the same standby state that the MQTT
heartbeat and receive callbacks check, without tearing MQTT down. No OSLINK command reaches this routine in the
stock image.

Measured on one camera:

- After `wsleep` the host became unreachable within about a second, and the broker kept seeing PINGREQs on the
  **original** connection, with no reconnect.
- A single non-retained publish to the subscribed wake topic reached the AIC: the console logged the delivered
  message at +0.06 s, wake reason 0x21 and host power-on at +0.07 s, and `boot:0021` at +1.87 s.
- **About 3 s later the AIC took a HardFault and restarted through the boot ROM.** The host came back, but as a
  fresh boot, about 21 s after the publish, with a decoded frame at about 27 s. The same fault occurs after a PIR
  wake in this mode.

### The post-wake HardFault

Every trace shows the same precise bus fault: `CFSR=0x00008200`, `BFAR=0xE72C0016`, `PC=0x08043108`,
`R4=0xE72C0002`. The instruction is `ldr r2, [r4, #0x14]` inside a routine (`0x080430d4`) that walks the BLE
scheduler's circular timer list (strings `HostTimerStart`, `IsListCircular(&(bt->timerList))`).

The cause: after a Wi-Fi connect the stock firmware shuts BLE down (`aic_ble_deinit done` follows
`CMD_WIFI_CONNECT` in the log); the deinit frees the BLE environment and stores NULL in its pointer. After a
standby wake the scheduler's timer walk runs again and loads `[env + 0x4c14]` without a NULL check. With a NULL
environment that is boot ROM address `0x00004c14`, which holds `0xE72C0002`: exactly the faulting `R4`. About
300 other code references use the same pointer, so other faults after wake remain possible.

## Patching: approach and status

Connected standby needs two changes to the AIC image: an OSLINK command that enters the `wsleep` path (so the
host can request standby without the UART), and a NULL guard so the BLE task skips its work when its environment
has been freed. A bench patch exists that adds command 0x7f (ACK `0xffffffff` when no MQTT session exists, so
the host stays awake; ACK 0 before entering standby) and the BLE guard. **The patcher is not part of OpenLSC.**
It may be published later.

Constraints learned the hard way, for any patch of this image:

- Keep the image at its stock size. Do not append code, and do not use zero runs inside the initialised-data
  load ranges (they are copied to RAM at reset). Place new code in code that is provably unreachable, such as an
  unused console command handler, and make its entry return immediately.
- Generate every PC-relative operand (wide branches, literal loads, `cbz`) from target addresses and verify them
  with an independent disassembler. A literal load that was off by one word produced a boot-time reset loop.
- Install through the stock OTA path (OSLINK 0x92, 0xa0–0xa3) in an OEM-format `IMGH` container with the stock
  LZMA dictionary size, no larger than the OEM slot (`0x6b000` bytes). Use a version string distinct from stock.
- A zero ACK of 0xa2 only verifies readback; the bootloader decides later. Have a tested UART restore path (boot
  ROM, protection off, SRAM staging) before installing anything.

## Why connected standby is experimental

- The stock 0x11 keepalive is proprietary, unauthenticated and reboots the AIC on failure.
- The AIC's MQTT client has no TLS and resets the AIC after three failed connects, so a broker outage during
  standby resets the radio.
- Keeping the MQTT session across host power-off needs a patched AIC image, which OpenLSC does not ship.
- With the patch, one bench cycle went standby → retained session → wake publish → `boot:0021` without a
  HardFault within 30 s. The host did not return to a working state in that cycle (shell without output, RTSP
  unreachable), so wake-to-video is not demonstrated.
- Battery cost of standby versus deep sleep is not measured.

Until these are resolved, OpenLSC sleeps with 0x18 (deep sleep: PIR and timer wakes only) and treats remote wake
as disabled. The host side of the experimental mode is described in [power.md](power.md#connected-standby-experimental).
