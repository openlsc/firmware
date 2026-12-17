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

After six boots with the same card (counted from the hand-over lines of `rehearsal.log`) the card leaves the stock
firmware running,
so a change that keeps rebooting the camera ends by itself. Delete `rehearsal.log` to start counting again.

Writes to flash: none by OpenLSC. The stock kernel itself still rewrites its exposure tables in AK_CONFIG
(`/etc/jffs2/lumi_ae_table.bin`, `ae_para_table.bin`) once per boot, as it does on the stock firmware (measured: one
write about 11 minutes after boot, then none for the next minutes).

## 2. Build the card

```bash
. tools/build/env.sh
make -C firmware/core av100
bash firmware/aux/build.sh                      # hbfeed, osl
bash firmware/relay/build_camera_relay.sh
python3 firmware/board/av100/compose.py --partitions ~/openlsc-backup/solar-partitions --fsck ""
```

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
.telnet                        optional root shell on port 24 (section 4)
openlsc/tshell                 the program behind it
openlsc/ssh/dropbear           optional SSH on port 22 (section 4)
openlsc/ssh/authorized_keys    public keys allowed to log in as root
```

`rtsp_auth` holds `USER:openlsc:HA1` with `HA1 = md5("USER:openlsc:PASSWORD")` in lower-case hex, one line, the
format `openlsc_rtsp_auth.sh` writes on an installed camera. Clients then use `rtsp://USER:PASSWORD@<camera-ip>:554/`.

The `openlsc/` files are described in [app2-format.md](app2-format.md) (step 6 of `main.sh`). They hold secrets in
clear text: the card is as sensitive as the Wi-Fi password.

Logs written on the card while the camera runs (copied every 3 s for the first 20 minutes):

| File | Contents |
|---|---|
| `rehearsal.log` | per boot: MD5 errors, the hand-over line (the boot counter), optional shells |
| `rehearsal-openlsc.N.log` | `main.sh` of boot N |
| `rehearsal-ak.N.log` | `ak_rtsp` of boot N |
| `rehearsal-uptime.N` | the last uptime seen: how long boot N lasted |
| `rehearsal-shell.log`, `rehearsal-ssh.log` | errors of the optional shells |

## 4. Optional shells

The image has no remote shell ([no remote shell](../manual/no-remote-shell.md)). A rehearsal card can start one, because
code on the card already runs as root: each shell needs a file on the card, and is not started once the file is
removed. Use them on a trusted network only, and remove them after use.

The vendor kernel registers no pty driver: `/dev/ptmx` gives ENXIO. BusyBox `telnetd` therefore exits at its first
client ("can't find free pty"), and SSH gets no terminal. Both shells below work without one: no prompt unless asked
for, no line editing, no `vi` or `top`.

Build both programs (static ARMv5, linked with `time32_shim`; dropbear is downloaded and checked against a pinned
SHA-256):

```bash
bash firmware/aux/rehearsal-shell/build.sh      # dist/rehearsal-shell/tshell and dropbear
```

**Port 24, no password.** Copy `dist/rehearsal-shell/tshell` to `openlsc/tshell` and create an empty `.telnet` at the
root of the card. Then `telnet <camera-ip> 24` (or `nc <camera-ip> 24`) gives `/bin/sh -i` as root to anyone on the
network. Delete `.telnet` to stop it.

**SSH, key only.** Make a key pair for this purpose, copy `dist/rehearsal-shell/dropbear` to `openlsc/ssh/dropbear` and
the public key to `openlsc/ssh/authorized_keys`:

```bash
ssh-keygen -t ed25519 -N "" -f rehearsal-key
cp rehearsal-key.pub <card>/openlsc/ssh/authorized_keys
ssh -i rehearsal-key root@<camera-ip> sh -i
```

The host key is made in RAM at each boot: expect a new one every time. `ssh` prints "PTY allocation request failed",
then the shell answers. There is no `scp` on the camera; copy a file with `ssh ... 'cat /path' > file`. Remove
`openlsc/ssh/` to stop it.

From a shell, `ak_rtsp ctl "GET key"` and `ak_rtsp ctl "SET key value"` reach every control key
([control port](../../specs/control-port.md)): `SET` is accepted from the camera itself.

## 5. Status

Measured on one LSC 3225730, stock firmware of the verified dump, rehearsal boots from a 1 GB card: the hand-over, the
SSH key login (with and without a command) and the port 24 shell (several clients in a row). The pty finding is from
`/proc/tty/drivers` and `/proc/devices` on the same camera.
