# Power: wake, sleep and staying awake

The LSC 3225730 runs on a battery charged by a solar panel. The host (Anyka) is powered only while the AIC8800MC
allows it; most of the time it is off and only the AIC and the PIR run. This document describes how the AIC wakes
and sleeps the host and the policy OpenLSC's main program applies (`firmware/core/power.c`, on top of
`firmware/core/oslink.c`). Protocol details are in [oslink.md](oslink.md).

## How the AIC controls the host

- **Heartbeat.** The host must send OSLINK 0xb0 every second. About 4–5 s after the last one the AIC resets the
  host ([oslink.md](oslink.md#heartbeat)). A host that hangs is therefore restarted by the AIC.
- **Deep sleep.** OSLINK 0x18 asks the AIC to power the host off. The host loses power within about 3 s, without
  further notice: logs and files must be synced before the request.
- **Wake sources in deep sleep:** the PIR (reason 0x93) and a timer (0x92). Power-on and a host `reboot` report
  0x0000. Table of reasons: [oslink.md](oslink.md#get_status-0x21-and-wake-reasons).
- **Fixed timer schedule.** The AIC ignores the requested sleep length. The first deep sleep after a non-timer wake
  lasts about 300 s, every following one about 900 s (measured;
  [table](oslink.md#deep-sleep-0x18)). A timer wake is therefore not a request from anyone.
- **The PIR cannot be disabled for deep sleep.** SET_PIR off is accepted but the AIC re-arms the PIR at sleep
  entry. While the host is awake the PIR sends nothing; detection while awake is video based.
- **Wi-Fi after a wake.** The AIC is not associated after a deep sleep; the host must send a Wi-Fi connect at every
  wake. The address arrives about 9.5 s later (network up at about 17.5 s of host uptime after a PIR wake).
- **Time.** The AIC clock survives deep sleep and host reboots and resets only on power loss, which also tells a
  reboot from a power loss when both report 0x0000.

## Settings

`/etc/config/openlsc/power` (imported from `openlsc/power.conf` on the card):

| Key | Default | Meaning |
|---|---|---|
| `autosleep` | 1 | 0 keeps the camera awake (bench use; drains the battery) |
| `awake_s` | 600 | awake window after a power-on or reboot |
| `event_s` | 60 | awake window after a PIR wake |

`/etc/config/openlsc/wifi` holds `ssid=` and `pass=` and is refused unless its mode is 0600.

## Policy by wake reason

**Timer wake (0x92).** No video. Wait for the network, connect MQTT (state and discovery are published at once),
wait 3 s for a stay-awake request, then deep-sleep again. The camera is online for a few seconds about every 15
minutes. The timer path gives MQTT about 15 s to connect, while a single DNS lookup can take up to 20 s; use a
broker address that resolves quickly (or an IP address), and diagnose connection failures on a longer power-on
wake.

**PIR wake (0x93), power-on, reboot.** Full media path. The camera stays awake while any of these holds:

- the initial window (`awake_s` after power-on or reboot, `event_s` after PIR);
- an RTSP viewer is connected;
- motion is active;
- a stay-awake request is running;
- a clip is being written to the SD card, a clip transfer happened in the last 30 s, or (once, after coming
  online) clips are waiting for upload: 60 s ([sd-recording.md](sd-recording.md#power)).

Then the main program closes and syncs the clip, publishes its final state and "offline" over MQTT, stops MQTT,
caps `sync()` at 2 s and sends 0x18.

On a PIR boot the main program reports motion for the first 30 s of media start-up, even without a pixel-motion
hit, so a recorder can start an event at once.

## Control keys

On the control port (TCP 8091, `GET key` / `SET key value` lines) and over MQTT:

| Key | Meaning |
|---|---|
| `power.wake` | wake reason: `timer`, `pir`, `reboot`, `wifi`, `unknown`, … |
| `power.state` | `online`, `sleeping`, … |
| `power.battery`, `power.battery_mv`, `power.battery_state` | from GET_DATA |
| `power.rssi` | Wi-Fi signal |
| `power.awake_left` | seconds until the planned sleep |
| `power.link` | OSLINK heartbeat counters |
| `power.clock` | time source: `none`, `aic` or `ntp` |
| `power.standby` | connected standby state (below) |
| `SET power.stay_min N` | stay awake N minutes (0–120) |
| `SET power.sleep 1` | sleep now |

Example from the LAN: `printf 'GET power.battery\n' | nc -w 2 <camera> 8091`.

## Reaching a sleeping camera: the stay-awake mailbox

A camera on a timer wake is reachable for a few seconds every 15 minutes, so an ordinary MQTT command misses it.
The main program also ignores retained MQTT commands in general, so that an old command cannot replay at every
reconnect. "Stay awake" is the exception, a **mailbox**:

- its MQTT discovery document carries `"retain": true`, so Home Assistant publishes the command retained and the
  broker holds it;
- at the next wake the camera takes the retained command right after subscribing, obeys it once, and deletes it
  from the broker with an empty retained publish;
- its own empty publish coming back is ignored; a value equal to the current one still counts as a new request.

Measured: with a retained stay-awake of 5 minutes left on the broker, the next timer wake took it, the broker copy
was deleted, video started (first frame at 17.6 s of uptime), and the camera counted down the 5 minutes and slept
on its own.

## Telemetry while asleep

Battery, battery voltage, battery state, signal, wake reason and power state are published retained and without an
availability topic, so a home automation system keeps the last report instead of showing "unavailable". Stay awake
has no availability topic either, so it can be set while the camera sleeps. Before a sleep the camera publishes the
values that changed and power state `sleeping`. The other controls keep the availability topic.

If the broker limits the camera's account to topics under its own user name, set `base_topic` to the user name
(the card import does this).

## Boot-loop protection and fallback sleep

`firmware/board/av100/overlay/bin/main.sh` counts consecutive short boots (boots that neither woke from sleep, nor
requested a sleep, nor kept the main program running for 60 s). After 4 in a row it enters safe mode: no main
program, only the heartbeat for a rescue window, retrying the main program on every 5th short boot.

In safe mode, and whenever the main program exits, the heartbeat runs for 3 minutes (a rescue script can extend
this to 30 minutes with `/tmp/openlsc.hold`); then `osl` sends the same 0x18 frame. If the host is still awake 20 s
later the heartbeat stays off and the AIC resets it. Either way the next boot comes, and a stuck host cannot drain
the battery. Details: [app2-format.md](app2-format.md#mainsh-boot-order).

## Stock behaviour, for reference

Stock `app_boot` does real work only on a PIR (0x81/0x93) or ring wake; on a timer or reset wake it logs
`not PIR wakeup, skip` and goes back to sleep. Its no-work path exits after about 3 minutes, after which the AIC
resets the host because the heartbeat stops. Stock's sleep path either sends SET_PIR and 0x11 (connected standby
to the Tuya cloud) or 0x18 (deep sleep, 300 s requested); before sleeping it switches the IR LEDs off and unmounts
its configuration. `bin/check_sleep.sh` stops the stock processes when `/tmp/sleep_flag` appears.

Keeping stock awake by imitating its cloud is not practical: with the WAN blocked, stock never activates, never
learns a broker, and takes its no-work exit regardless of its MQTT-online flag.

## Connected standby (experimental)

Connected standby keeps the AIC on Wi-Fi with an MQTT session while the host is off, so that a publish to a wake
topic can wake the camera at once instead of waiting for a PIR or timer wake. It needs a patched AIC image with
OSLINK command 0x7f, which OpenLSC does not ship; see [aic8800mc.md](aic8800mc.md#why-connected-standby-is-experimental).

Host side, as implemented:

- Once the network is up, the main program loads `/etc/config/openlsc/aic_mqtt` (mode 0600, imported from
  `openlsc/aic-mqtt.conf`; five lines with the broker and account), connects the AIC's MQTT client (0x70) and
  subscribes it to `<username>/wake` (0x72). The AIC client has no TLS and does not authenticate the broker: use an
  isolated network and a dedicated account. The host's own MQTT session is separate. Host and AIC share one IP
  address, so a server side that tells clients apart by source address must give the two sessions different ports.
- `power.standby` reports `off`, `ready`, `error:config`, `error:connect`, `error:subscribe` or `error:sleep`.
- Timer, idle and explicit sleep share one path. Without the configuration file the camera uses ordinary deep
  sleep. A setup failure or a failed 0x7f ACK leaves the host awake without another sleep command. The final state
  is published before 0x7f, because nothing sent after it is sure to leave; after a successful ACK the host stops
  MQTT and syncs.

Measured: the AIC MQTT socket stays up across the host power-off (PINGREQ/PINGRESP continue with no reconnect), and
a wake publish produces wake reason 0x21. With the stock AIC image the AIC then crashes; with the bench patch one
cycle woke without a crash but did not reach working video. Remote wake stays disabled.

## Known issues

- On two occasions the AIC dropped Wi-Fi and did not reconnect until a power cycle. The field log on the card
  (`openlsc/log/`) keeps the last boot without a network for diagnosis.
- Battery consumption per mode is not measured.
