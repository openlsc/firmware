# Troubleshooting

**What this page is for:** something does not work (no network, no video, a password refused, a card problem)
and you want the fix. Look for your symptom in the headings below.

Words used here: **RTSP** is the protocol the camera uses to send its video (port 554); **NVR** is a network
video recorder; **MQTT** is a messaging protocol used by home
automation; **UART** is the serial port on the camera's board used for recovery.

Real problems met while installing and using OpenLSC, with their fixes. For build problems start with
`bash tools/build/check_host.sh` (checks the tools on your PC). The installer card keeps its log and Wi-Fi
diagnostics on the card (`installer/log/`).

Back to the [README](../README.md) or the [documentation index](README.md).

## Finding the camera's IP address

The camera gets its address by DHCP. Options:

- look at your router's list of clients; the Wi-Fi chip's maker shows up as **AltoBeam**;
- scan your network for the RTSP port: `nmap -p 554 --open 192.0.2.0/24` (replace the placeholder network with yours);
- reserve a fixed address for the camera in your router, so it never changes
  ([network hardening](using_openlsc.md#network-hardening)).

In this documentation the address is always written `<camera-ip>`.

## "No medium found" with a USB card reader

The reader is detected but the card cannot be read (`No medium found`, an empty `lsblk` size).
Cheap readers often fail like this. Unplug and replug the reader, try another USB port, then another
reader (or a built-in SD slot). Check with `lsblk` that the card shows a size before going on. The SD
tool only accepts whole removable USB or SD disks, never a partition or a system disk.

## A multi-line paste ate a prompt

Pasting several lines into a terminal can feed the next line to a prompt before you read it. Paste
**one command at a time**. The destructive tools refuse to run without a real terminal and ask for a typed
confirmation, so a wrong or missing answer means nothing was written: `tools/sd/sd_card.sh` asks for
`ERASE <device>`, and on the camera `install_with_flash_tool.sh` asks for `YES` alone on its line.

## The camera has no network after removing the card

A camera that was never paired with the vendor app has no `/etc/config/wpa_supplicant.conf`. With the
toolkit card in, the card brings the Wi-Fi up; without it the camera boots with no network. The installer card
writes the Wi-Fi you type on its page; after a manual install, `preflight_check.sh --ensure-wifi` creates the file
from the card's Wi-Fi settings, but refuses a password it cannot copy safely (it contains a `"`, a `\` or a line
break, or is not 8 to 63 characters).

Fix: put the card back, power-cycle, wait two minutes, and on the camera (telnet 24) run:

```sh
sh /tmp/sd/preflight_check.sh --ensure-wifi     # or /mnt/preflight_check.sh; prints WIFI=CREATED or the reason
```

By hand (replace the two values; the file must be only readable by root):

```sh
umask 077
cat > /etc/config/wpa_supplicant.conf <<'EOF'
ctrl_interface=/var/run/wpa_supplicant
update_config=1
network={
    ssid="YOUR_WIFI_NAME"
    psk="YOUR_WIFI_PASSWORD"
    key_mgmt=WPA-PSK
}
EOF
chmod 600 /etc/config/wpa_supplicant.conf
sync
```

Then power-cycle without the card. Also check your router: the camera's address may have changed.

## VLC shows a black screen

VLC sometimes shows a black screen while the camera is fine (a VLC run of 25 minutes without a drop was
validated on hardware, so a persistent black screen is worth investigating). To tell a camera problem
from a VLC one, check with `ffplay`:

```bash
ffplay -rtsp_transport tcp rtsp://<camera-ip>:554/
```

If `ffplay` works, the camera is fine and the problem is in VLC: see the next sections.

## VLC shows the first image and then freezes (UDP)

By default VLC asks for the RTP video over UDP. The RTSP connection (TCP) works, so the player starts and shows
the first frame, but the video packets are sent from the camera to a UDP port of your PC, and a firewall on the PC
that blocks incoming UDP drops them: the picture freezes or stays black. Use TCP, which only needs the outgoing
connection: `vlc --rtsp-tcp rtsp://<camera-ip>:554/` (or Tools, Preferences, Input / Codecs, "RTP over RTSP (TCP)"),
`ffplay -rtsp_transport tcp ...`, and go2rtc over TCP. Or allow incoming UDP from the camera on the PC.

## VLC goes black or stops when its window is on another workspace

Symptom: the picture is fine, you switch to another Hyprland (or other Wayland) workspace, and when
you come back VLC shows a black screen and stays stopped; the log says `buffer deadlock prevented`.

Cause: while the window is not visible, the compositor stops sending frame callbacks. VLC's video
output then blocks, VLC stops reading the network, and the camera drops the stalled client after 15
seconds **by design** (a client that does not read must not hold the only RTSP slot).

Fix: keep the VLC window visible (a second monitor, a floating or pinned window), or put a relay in
front of the camera (go2rtc or MediaMTX) and open the relay's stream in VLC. The relay keeps reading
from the camera whatever the player does.

## The stream stops after about 13 minutes (VLC, live555)

Players that send RTCP receiver reports over the same TCP connection (VLC and anything built on
live555) were dropped after about 13 minutes by older images. This is fixed in the firmware (the
interleaved RTCP input is now read and discarded properly): flash an image built from the current source
([flash and restore](manual/flash-and-restore.md)).

## Only one viewer works at a time

The camera serves **one RTSP client at a time**. A second client is answered at once with
`RTSP/1.0 503 Service Unavailable` (with `Retry-After: 10`) and disconnected; the first viewer is not
disturbed and the video does not stutter. Before this change the second client connected and then waited in
silence until the first one left. Players show it as "server busy" or "503"; retry when the first viewer is gone.
A client that stays silent before PLAY is dropped after 20 s (60 s at most to reach PLAY), so a player
that cannot connect right after another one only has to wait that long.
To watch from several places, or to record and watch together, put a relay in front of the camera
(go2rtc is the recommended one; MediaMTX also works): the relay is the only client of the camera and serves as many viewers as you
need.

## Talk (two-way audio) does not work

The go2rtc / Home Assistant microphone button uses the RTSP audio backchannel (ONVIF Streaming Specification
Require header) on the RTSP port.
The camera offers it only with the video password on (`openlsc_rtsp_auth.sh status` on the camera), audio out enabled and
`audio.talk_enable=1`; otherwise it answers `551 Option not supported` and clients fall back to plain
video. A second client gets `503` while another one is connected (the same single-client limit as above: let
go2rtc be the only client). The full list of causes, the counters to read (`audio.talk_*`) and the
configuration examples are in [two-way audio](two_way_audio.md).

## Video settings: bitrate, frame rate, key frames

- The keys are `video.bitrate_cfg`, `video.fps_cfg` and `video.gop_cfg` on port 8091, writable only from the camera
  itself: in a root shell, `ak_rtsp ctl SET video.bitrate_cfg 900`. The values are saved in `/etc/config/openlsc/video`
  (mode 0600; removed again when every value is back to its default) and read **once, when the video service
  (`ak_rtsp`) starts**: the hardware encoder cannot be changed while it runs. Restart it with `kill` on the `ak_rtsp`
  process: the camera's own wrapper starts it again within a few seconds; nothing else is touched (never the hardware
  watchdog `/usr/bin/watchdog`). Otherwise the new values apply at the next reboot.
- `GET video.cfg_pending` is `1` while the saved values differ from what the running encoder uses.
- Allowed values: bitrate 500 to 3000 kbit/s (it is a ceiling for the variable-bitrate encoder, not a fixed rate: a still scene stays well under it), fps 10, 15, 20 or 25 (the frame rates for which the sensor timing was checked on a real camera: it delivered exactly that rate over RTSP with no encoder error; 30 was tested too and is refused because the picture came out dark, grainy and nearly grey), key frame interval 1 to 4 seconds (shorter = quicker start of a viewer and faster recovery after a lost packet, bigger stream). A bad line in the file is ignored with a line in the log and that value stays at its default.
- What a higher frame rate costs (20 or 25 fps): the longest exposure is one frame time, so it gets shorter (25 fps: 40 ms instead of 66 ms at 15 fps). In daylight the picture is the same as at 15 fps, but in dim light it gets darker and grainier, and night mode starts earlier. With a bitrate cap, each frame gets fewer bits at the same cap: raise the cap if the Wi-Fi allows it, or the picture gets softer. Night mode always runs at 10 fps, whatever is configured. If dim scenes look worse than before, go back to 15 fps.
- Resolution (always 1920x1080) and flip/mirror (ceiling mount) cannot be changed in this version.
- If the picture is wrong after a change (no video, a reboot loop): remove the file from a root shell on the camera (`rm /etc/config/openlsc/video`) and restart `ak_rtsp`.

## VLC cannot open the stream, or hardware decoding fails

- Missing plugins (seen on Arch): install `vlc-plugin-live555` (RTSP) and `vlc-plugin-ffmpeg`
  (H.264 decoding).
- Hardware decoding errors or garbage picture: turn it off with

  ```bash
  vlc --rtsp-tcp --avcodec-hw=none rtsp://<camera-ip>:554/
  ```

- The camera serves **one RTSP client at a time** (see above): close the other viewer first.

## 401 Unauthorized, or a password prompt on the stream

The stream is protected by a password when you switched on the RTSP login (with the installer card or
`openlsc_rtsp_auth.sh`). Check it in a root shell on the camera:

```sh
openlsc_rtsp_auth.sh status
```

- **`401 Unauthorized`, or the player asks for credentials:** use
  `rtsp://<user>:<password>@<camera-ip>:554/`. VLC may also ask in a dialog; ffplay and ffmpeg want the
  credentials in the address.
- **Still 401 with the right password:** special characters in the password must be URL-encoded in the
  address: `@` is `%40`, `:` is `%3A`, `/` is `%2F`, `?` is `%3F`, `#` is `%23`, `%` is `%25`, a space is
  `%20`. The quickest test is a password with letters and digits only
  (set it again with the installer card or `openlsc_rtsp_auth.sh set USER`). The user name takes letters, digits and `. _ @ + -`.
- **Several wrong tries in a row:** the camera slows the answers down (up to 2 seconds) and closes the
  connection after 5 failures; wait a minute, then try again with the right password.
- **Forgot the password:** set a new one with the installer card. In a root shell on the camera,
  `openlsc_rtsp_auth.sh disable` removes it (and the stored copy), `openlsc_rtsp_auth.sh set USER` sets a new one
  (root can also read `/etc/config/openlsc/credentials`, but do not rely on it).
- **`no plain copy` in `status`:** the camera has the RTSP login but not the clear-text copy
  `/etc/config/openlsc/credentials` (set by an older image or by hand). No service in the image reads that copy today;
  `openlsc_rtsp_auth.sh set USER` writes it again.
- **`INVALID` in `status`:** the credentials file is damaged. The camera then refuses every request
  until you run `openlsc_rtsp_auth.sh set USER` or `disable`.
- **A player that was working stops after you changed the password:** expected; it is disconnected and
  must log in again with the new one.
- Frigate and go2rtc: put the credentials in the stream URL as above (URL-encoded).

## `nc` stays waiting on a Telnet session

When driving the maintenance Telnet by hand (`nc <camera-ip> 24`), `nc` does not exit by itself: it
waits for the camera to close the connection. That is normal. Press `Ctrl+C` once you have the
output you wanted. The image has no Telnet server: port 24 is only open when a maintenance card that brings its
own Telnet hook is in the camera ([maintenance flag](manual/no-remote-shell.md#3-maintenance-flag)); with no card it is
closed on purpose.

## GitHub error 5xx while downloading (bootstrap)

A `502` or `503` from GitHub is temporary. `tools/build/bootstrap.sh` already retries by itself; if it still
fails, wait a few minutes and run it again. With no network, run it offline from what is already in
`tools/.cache` (`bash tools/build/bootstrap.sh --offline`).

## An NVR or app does not find the camera

The camera has no device discovery: add it by hand as a generic RTSP camera with its address,
`rtsp://<user>:<password>@<camera-ip>:554/` (any path gives the same stream; URL-encode special characters of the
password). Only the RTSP port and 8091 listen; 80/tcp and 3702/udp are closed. go2rtc, Frigate and Home Assistant all take
the RTSP address.

## The router still shows the old camera name

The camera announces its name (`openlsc-XXXX`, or the one set with `openlsc_hostname.sh set NAME`) only when
it asks the router for an address, and it is deliberately not restarted live. After a change, power-cycle
the camera; the router lists the new name after its next DHCP lease (some routers cache the old name
until the lease expires: release it in the router, or wait). `openlsc_hostname.sh status` in a root shell on
the camera (UART or maintenance telnet) shows the effective, configured and kernel names.

## Speaker output: test the camera speaker by ear (step A)

Work in progress (specs/audio.md): this image makes `ak_rtsp` drive the camera speaker, with a
built-in beep to check it. It is on by default and follows the sequence of the stock firmware (mono, 8 kHz,
route 4, gain 2, taken from a capture of the stock application). It is **not validated end to end on
hardware yet**: an earlier build used a wrong ioctl number for the amplifier and stayed silent, this one
should be audible. The route and amplifier are switched on at start, then off again after 2 seconds of
silence, and on during a beep and for 2 seconds after.

Port 8091 is read-only from the network, so these lines are sent from the camera itself, in a root shell (UART
or maintenance telnet). The volume, the beep and the talk switch are also MQTT entities ([MQTT](mqtt.md)). No
confirmation is asked:

```sh
ak_rtsp ctl LIST | grep -E 'audio\.(out|talk|mic)_'   # 1. Is it running? volume, speaker on/off, talk on/off, underruns and drops
ak_rtsp ctl SET audio.out_volume 30                  # 2. Volume 0 to 100 (saved on the camera)
ak_rtsp ctl SET audio.out_test 1                     #    A short 1 kHz tone (about 1 s); "audio out is not running" when the speaker is off
ak_rtsp ctl SET audio.out_enable 0                   # 3. Speaker off (saved; 1 turns it on, "(restart to apply)" when it only starts after a reboot)
ak_rtsp ctl SET audio.talk_enable 0                  #    Soft switch of the network talk (RTSP audio backchannel); 1 to allow it again
ak_rtsp ctl SET audio.mic_enable 0                   #    Microphone off: never opened, no audio track in the stream (applies at the next start); 1 undoes it
```

The hardware gain, the route (source), the amplifier mode and the volume sweeps below are developer
experiments. Run them in the same root shell, where port 8091
accepts writes; reads (`GET`, `LIST`) also work from the PC with `nc`. The answer starts with `OK` or `ERR`.

```bash
# On the camera, in a root shell:
printf 'LIST\n' | nc -w 2 127.0.0.1 8091 | grep audio.out_

# Silence or a click only? Check the [audio_out] log lines for "failed", raise the gain, then replay.
#    Source 4 is the stock route and the default; 6 is an experiment, put 4 back if it changes nothing.
printf 'SET audio.out_gain 5\nSET audio.out_test 1\n' | nc -w 3 127.0.0.1 8091
printf 'SET audio.out_source 6\nSET audio.out_test 1\n' | nc -w 3 127.0.0.1 8091

# Levels: hardware gain 0..5 at volume 100, then software volume 100, 50, 25, 10, 0
for g in 0 1 2 3 4 5; do printf 'SET audio.out_volume 100\nSET audio.out_gain %s\nSET audio.out_test 1\n' "$g" | nc -w 2 127.0.0.1 8091; sleep 3; done
for v in 100 50 25 10 0; do printf 'SET audio.out_gain 2\nSET audio.out_volume %s\nSET audio.out_test 1\n' "$v" | nc -w 2 127.0.0.1 8091; sleep 3; done

# Amplifier hiss: hold your ear near the speaker in a quiet room
printf 'SET audio.out_amp on\n'   | nc -w 2 127.0.0.1 8091   # amplifier always on: listen for hiss
printf 'SET audio.out_amp auto\n' | nc -w 2 127.0.0.1 8091   # default: route and amplifier off 2 s after the last sound
```

What to note: the combination that is audible (source, gain), the comfortable gain and volume, hiss with
`on`, any pop when the amplifier switches, and whether the video and microphone of the RTSP stream stay
normal while a beep plays (the beep itself is heard on the stream, about a second late).

To see what the camera did, read the log lines on port 8091 (`nc <cam> 8091` from the PC and wait; reads
need no permission) or the serial console: lines starting with `[audio_out]` show the device calls and every error.

- **`audio.out_state=disabled_crash`:** the previous start crashed while opening the speaker, so audio out
  stays off to avoid a reboot loop. In a root shell on the camera: `rm /etc/config/openlsc/audio_out.trying`, then restart `ak_rtsp`
  (or reboot) to try again. Send the log lines to the project if it happens twice.
- **A `SET_SPEAKER(0)` line in the log:** the stock firmware never switches the speaker off, only the route
  (`SET_SOURCES 0`), so a refused `SET_SPEAKER(0)` is logged once and is harmless; the muted route is
  what silences the speaker.
- **`audio.out_state=error`:** a device call failed; the `[audio_out]` lines say which. Video and microphone
  carry on. If it failed at start, the old silence path is used; if it failed later, the speaker stays
  silent until `ak_rtsp` restarts.
- **Saved settings:** `audio.out_volume`, `audio.out_gain` and `audio.out_source` are saved like `enable`
  (only when the value changes), so the last tuning survives a restart. `audio.out_amp` is not saved.
- **Turn it off:** `SET audio.out_enable 0` from the camera silences it at once and the choice is saved in
  `/etc/config/openlsc/audio_out` (`enable=0`), so it stays off after a restart. `SET audio.out_enable 1` turns it back
  on; when `ak_rtsp` started with it off, the answer says `(restart to apply)`: the speaker starts after a reboot.
- **`audio out is not running`** (from `SET audio.out_test 1`): it was disabled or failed at boot; see
  `audio.out_state` and the `[audio_out]` log lines.
- **Sound over the network:** an RTSP backchannel client (go2rtc, Home Assistant's WebRTC card) sends sound to this speaker
  through the RTSP port ([two-way audio](two_way_audio.md)). A client that streams G.711 silence does not
  switch the amplifier on: the amp follows sound above about -56 dBFS.

## No sound on the stream, or the sound came back late

The microphone capture is supervised: after 5 read errors in a row the camera closes the device and opens it again
after 1, 2, 4, 8, 16, 32, then 60 seconds (it used to give up until the next reboot). The log shows
`[audio] capture down, retrying` and then `capture recovered`. Sound returns by itself; players that dropped the
audio track during the gap may need a reconnect.

If you do not want the microphone at all (privacy, less work for the camera): `ak_rtsp ctl SET audio.mic_enable 0` in a
root shell on the camera, then power cycle it. With the microphone off the capture device is never opened and the stream has **no audio track**
(video only), which every player accepts; a track that never carries data makes some players wait for it.
`GET audio.mic_enable` shows `1` or `0`; `SET audio.mic_enable 1` and a reboot bring it back. The setting is
`mic_enable` in `/etc/config/openlsc/audio_out`, saved like the speaker settings.

## The camera clock is wrong (1970 or the build date)

The camera has no battery clock: it starts in the past after every power cut. Nothing sets it unless you ask:
NTP servers set with the installer card, or `openlsc_ntp.sh set ntp.example.org` in a root shell on the camera (you choose the server: there is no default one; your router's address works, up to 3 servers), make it ask those servers at start-up
and every 6 hours (UDP 123, outgoing only); `openlsc_ntp.sh status` shows the clock and `openlsc_ntp.sh off` removes the
setting. If `openlsc_ntp.sh status` still shows a year near 1970, the camera cannot reach the server (outgoing UDP 123 is blocked, or the name does not resolve): try your router's address or an IPv4 address. Without a clock
the RTCP sender reports carry a wrong date; the video itself is not affected. `GET sys.time_set` on port 8091 is
`1` once the year is 2024 or later. The helper is `/usr/sbin/openlsc_ntp.sh`, it logs to `/tmp/openlsc_ntp.log`.

## Port 8091 refuses SET ("read-only mode")

`SET`, `SAVE` and `RESET` from another machine answer `ERR read-only mode, see openlsc_debug.sh`: this is by design,
the port has no password. Reading (`LIST`, `GET`) always works. To change settings from the PC, open debug mode for a while with
`openlsc_debug.sh on [MINUTES]` in a root shell on the camera (default 60, up to 1440), and close it with
`openlsc_debug.sh off`; it also ends at the timeout and at every reboot. A `SET` from the network in debug mode
changes the running value only; a `SET` from the camera itself (`ak_rtsp ctl SET ...`) is saved. While debug mode is on, the log lines and the
Wi-Fi name and MAC address on 8091 are visible to the network too.

## The camera restarted itself, or the stream came back after a gap

In a root shell on the camera (UART, or the maintenance telnet on port 24):

```sh
cat /tmp/openlsc_respawn        # count=<short runs in a row> total=<exits since boot> last_rc=<code> last_run=<s>
cat /tmp/openlsc_wrapper.log    # one line per exit of ak_rtsp (also in syslog: logread | grep openlsc_wrapper)
```

`total` is how many times `ak_rtsp` ended since the camera booted (the files are in RAM, they restart at 0 after a
reboot). `count` is the number of runs shorter than 10 minutes in a row: it sets the wait before the next start
(0, 2, 5, 10, then 30 seconds), and a run of 10 minutes or more resets it. A camera stuck in a loop therefore shows a
large `count` and the wrapper log gives the exit code of each run. Exit code 70 means the software watchdog stopped
`ak_rtsp` because the encoder produced no frame for 30 s or one of its threads stopped answering; the line it wrote
is on the serial console (`[swdog] ...`). Other codes are crashes or start-up failures (read the log above it).

Lines lost by the console tee (a console that cannot keep up): `ak_rtsp ctl GET log.dropped` on the camera, or
`GET log.dropped` on port 8091. It only counts lost log lines; a growing number is harmless for the video.

## The system log (`/var/log/messages`)

The camera keeps its syslog in RAM: up to 4 files of 200 KB (`/var/log/messages`, `messages.0` to `messages.2`),
read with `logread` or `cat`. The vendor kernel drivers are very chatty (a line for every LED write, bursts of
identical encoder errors while the Wi-Fi is bad), so the stock `klogd` filled these files in about five minutes.
The image therefore starts `ak_rtsp klog` (shown as `openlsc_klog` in `ps`) instead of `klogd -n`:

- the LED driver trace (`gpio_led_set value=...`) is dropped;
- a kernel message that repeats is written once, then counted: you get one line such as
  `kern.err kernel: message repeated 599 times since the last report: [1234]:[venc_encode_tasklet_process:...] ...`
  per message and per minute. Numbers are ignored when comparing, so `sh (101): drop_caches: 3` and
  `sh (102): drop_caches: 3` are the same message;
- everything else is forwarded unchanged with its original priority (`kern.err` stays `kern.err`).

If a signal kills it, it is restarted (up to 5 crashes in a row; a run longer than a minute resets the count and a plain `kill` is not counted); if it cannot start or keeps crashing, the stock `klogd -n` runs instead (`openlsc_hwcheck.sh` warns about it). Check with
`ps | grep klog`. Kernel messages are also still on the serial console and in `dmesg`, unfiltered.

## The camera falls off the Wi-Fi and does not come back

`openlsc_net.sh` checks `wpa_supplicant`, `udhcpc` and the IPv4 address of `wlan0` every 30 seconds and restarts what is
missing, waiting longer between attempts (30 s up to 5 min). Its log: `cat /tmp/openlsc_net.log` (also in syslog). It
does nothing at all if `/etc/config/wpa_supplicant.conf` does not exist. `/usr/sbin/openlsc_net.sh status` says whether
it runs. If the router was off for a while the camera should be back within about five minutes after the router is
up; if not, send that log.

## The camera does not start any more (bricked)

No chime, no setup Wi-Fi even with an installer card in, nothing on the network: the firmware part of the flash (APP)
does not start, for example after the power was cut during a write. On the indoor camera, make the **restore card**
from your backup (`installer/make-card.sh restore`) and power the camera on with it: the boot loader, which OpenLSC never
changes, writes the original firmware back before anything from the broken APP runs
([guide](guide/indoor-camera.md#the-camera-is-bricked),
[details](manual/flash-and-restore.md#card-recovery-by-the-boot-loader)). If that does not help, UART is next
([U-Boot repair](manual/flash-and-restore.md#recovery-when-the-app-is-bad-no-network-no-shell)). The solar camera has
its own [rescue](manual/flash-and-restore.md#5-restore).

## Still stuck

Open an issue on the project's repository with what you did, what you saw, and the (redacted) logs: the
installer card's `installer/log/`, `openlsc_hwcheck.sh` output, or the camera's log lines. Never attach your backup or keys. For
a camera that no longer boots, see [recovery](manual/flash-and-restore.md#5-restore).
