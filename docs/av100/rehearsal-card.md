# The rehearsal card (AV100)

A rehearsal runs the OpenLSC image on a stock boot, from the microSD card, without writing the flash. It is the way to
try a build, or a change to `ak_rtsp`, on the LSC 3225730 before flashing it, and to get back to the stock firmware by
taking the card out.

## 1. What happens

The stock boot runs `test_shell/go` from the card (the stock `check_test_shell.sh` hook). The rehearsal `go`, made by
`compose.py` from `firmware/board/av100/card/go.rehearsal.in`:

1. checks every file of `rehearsal/` against `rehearsal/MD5SUMS`; a mismatch is logged and the stock firmware keeps
   running;
2. keeps the AIC heartbeat alive (`hbfeed`), stops `app_watchdog`, `app_boot` and `app_media`, and the two stock
   watchers left without them (`check_sleep.sh`, `check_minota.sh`);
3. copies the image's programs into the stock RAM root and mounts a tmpfs at `/etc/config/openlsc`: every setting lives
   in RAM and is gone at the next boot;
4. starts the image's own `main.sh` with `OPENLSC_REHEARSAL=1`: CONFIG is not mounted or erased, the card's
   `openlsc/` files are imported (and kept, not renamed `*.imported`), then `ak_rtsp` takes over.

A card allows six attempts. Each one is reserved in `rehearsal.log` ("boot N: rehearsal reserved") before the stock
firmware is stopped, so a crash during setup counts too; after the sixth, the stock firmware is left running and a
change that keeps rebooting the camera ends by itself. Older cards' hand-over lines also count; other log lines do not.
Delete `rehearsal.log` to start again (the older per-boot logs are kept). A card that cannot be written is refused.

Writes to flash: none by OpenLSC. The stock kernel itself still rewrites its exposure tables in AK_CONFIG
(`/etc/jffs2/lumi_ae_table.bin`, `ae_para_table.bin`) once per boot, as it does on the stock firmware (measured: one
write about 11 minutes after boot, then none for the next minutes).

## 2. Build the card

```bash
. tools/build/env.sh
make -C firmware/core av100
bash firmware/aux/build.sh                      # hbfeed, osl
bash firmware/relay/build_camera_relay.sh
make -C firmware/verify                         # openlsc-verify, read by compose.py
"$ZIG" objcopy --strip-all firmware/core/ak_rtsp-av100 /tmp/ak_rtsp-av100.stripped
python3 firmware/board/av100/compose.py --partitions ~/openlsc-backup/solar-partitions --fsck "" \
    --ak-rtsp /tmp/ak_rtsp-av100.stripped
```

Use a clean, healthy card (freshly formatted, FAT32, no file system errors).

Copy `build/av100/app2-candidate/card-rehearsal/` (`test_shell/go` and `rehearsal/`) to the root of a FAT32 card, then
add the optional files below. Unmount the card cleanly: a card pulled while mounted, or a worn card, gives files that
fail the MD5 check (the camera then stays on the stock firmware) or a read-only card.

## 3. Card layout

```
test_shell/go                  the rehearsal script (required)
rehearsal/                     ak_rtsp, hbfeed, osl, camera-relay, main.sh, erased-128k, rescue.md5, MD5SUMS (required)
openlsc/wifi.env               Wi-Fi (SSID=, PASS=), as for an install
openlsc/mqtt.env               MQTT broker (MQTT_HOST=, MQTT_USER=, MQTT_PASS=, ...)
openlsc/ntp.conf               up to 3 lines server=NAME, for example server=192.0.2.1
openlsc/power.conf             the awake policy (power.md)
openlsc/leds                   status=on|off|auto and ir_led=auto|off, seeded by go at each boot
openlsc/rtsp_auth              USER:openlsc:HA1, the RTSP Digest login, seeded by go at each boot
```

`rtsp_auth` holds `USER:openlsc:HA1` with `HA1 = md5("USER:openlsc:PASSWORD")` in lower-case hex, one line, the
format `openlsc_rtsp_auth.sh` writes on an installed camera. Clients then use `rtsp://USER:PASSWORD@<camera-ip>:8554/`.

The `openlsc/` files are described in [app2-format.md](app2-format.md) (step 6 of `main.sh`). They hold secrets in
clear text: the card is as sensitive as the Wi-Fi password.

Logs written on the card while the camera runs (copied every 3 s for the first 20 minutes):

| File | Contents |
|---|---|
| `rehearsal.log` | per boot: the reserved attempt (the boot counter), MD5 errors, the hand-over line |
| `rehearsal-openlsc.N.log` | `main.sh` of boot N |
| `rehearsal-ak.N.log` | `ak_rtsp` of boot N |
| `rehearsal-uptime.N` | the last uptime seen: how long boot N lasted |

## 4. Status

Measured on one LSC 3225730, stock firmware of the verified dump, rehearsal boots from a 1 GB card: the MD5 check (a
corrupted card leaves the stock firmware running), the hand-over, the logs on the card and the attempt cap (the card
left the stock firmware running after six boots). The attempt reservation added in #14 was not run here.
