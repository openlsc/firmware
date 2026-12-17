# ONVIF gateway for OpenLSC cameras

`onvif_gateway.py` makes an OpenLSC camera (AK3918AV100 solar PTZ) visible as
an ONVIF device (a subset of Profile S, plus PTZ). It runs on a host next to
the camera (a home server, a Raspberry Pi, ...), not on the camera.
It uses only the Python 3 standard library (written for 3.8 and later, tested
with 3.14).

```
ONVIF client ── SOAP/HTTP :8000 ──> gateway ── GET ptz.* (TCP 8091, read only) ──> camera
             <─ WS-Discovery :3702 ─┘        └─ MQTT publish BASE/ptz_<dir>/set ──> broker ──> camera
ONVIF client ── RTSP (URI given by the gateway) ──> restream (go2rtc, ...) ──> camera :554
```

- Video: the gateway does not touch RTSP. `GetStreamUri` returns the URI set
  in the config. The camera serves one RTSP client at a time, so use a
  restream (go2rtc, mediamtx, ...) and give its URI.
- PTZ position and state: read from the camera's control port (8091),
  which is read only from the network.
- PTZ moves: published over MQTT as the camera's pan/tilt buttons.

## Files

| File | Purpose |
| --- | --- |
| `onvif_gateway.py` | main program: config, SOAP services, HTTP server |
| `ptz_control.py` | control port client, ONVIF move to MQTT nudge mapping |
| `mqtt_lite.py` | minimal MQTT 3.1.1 publisher (QoS 0, keepalive, reconnect) |
| `wsdiscovery.py` | WS-Discovery responder (Probe, Hello, Bye) |
| `gateway.example.ini` | example configuration, every key documented |
| `onvif-gateway.service` | example systemd unit |
| `tests/test_gateway.py` | unit tests (local fakes only) |

## Usage

```
cp gateway.example.ini gateway.ini     # edit: camera.host, camera.rtsp_uri, [mqtt], [auth]
python3 onvif_gateway.py --config gateway.ini
python3 onvif_gateway.py --config gateway.ini --print-config   # effective config, secrets hidden
python3 onvif_gateway.py --help
```

Command line flags override the file: `--bind`, `--http-port`,
`--advertise-host`, `--camera-host`, `--rtsp-uri`, `--snapshot-uri`,
`--mqtt-host`, `--mqtt-port`, `--mqtt-user`, `--base-topic`,
`--no-discovery`, `--log-level`.
Passwords are read from the file or from the environment
(`ONVIF_GW_PASSWORD`, `ONVIF_GW_MQTT_PASSWORD`); they are never logged.

As a service: copy the files to `/opt/openlsc-onvif-gateway/`, the config to
`/etc/openlsc-onvif-gateway/gateway.ini`, install `onvif-gateway.service`
in `/etc/systemd/system/` and run `systemctl enable --now onvif-gateway`.

## Configuration

See `gateway.example.ini`. The main keys:

- `[camera] host`: camera address (control port 8091).
- `[camera] rtsp_uri`: URI returned by `GetStreamUri`, e.g. a go2rtc stream
  `rtsp://192.0.2.20:8554/openlsc`. `snapshot_uri` is optional; without it
  `GetSnapshotUri` returns an `ActionNotSupported` fault.
- `[mqtt]`: broker, user, password and `base_topic` (the camera's
  base topic, e.g. `openlsc/openlsc-0f0f`).
- `[ptz]`: topics and payloads. Default (the OpenLSC firmware's layout):
  one button entity per direction, payload `PRESS` on `{base}/ptz_up/set`,
  `{base}/ptz_down/set`, `{base}/ptz_left/set`, `{base}/ptz_right/set` and
  `{base}/ptz_stop/set`. Alternative: set `move_topic = {base}/ptz_move/set`
  (it replaces the five topics) with payloads `up`, `down`, `left`, `right`
  and `stop`, as shown in the example file.
- `[auth]`: WS-UsernameToken user and password (PasswordDigest, and
  PasswordText unless `allow_password_text = false`). Empty username: no
  authentication. `GetSystemDateAndTime`, `GetCapabilities`, `GetServices`,
  `GetServiceCapabilities`, `GetWsdlUrl` and `GetEndpointReference` are
  always allowed, as ONVIF specifies.
- `[discovery]`: WS-Discovery on UDP 3702 (multicast 239.255.255.250).

## Supported operations

- Device: GetDeviceInformation, GetCapabilities, GetServices,
  GetServiceCapabilities, GetSystemDateAndTime, GetScopes,
  GetNetworkInterfaces (minimal), GetHostname, GetWsdlUrl, GetDiscoveryMode,
  GetEndpointReference.
- Media (ver10): GetProfiles, GetProfile (one H.264 profile with a PTZ
  configuration), GetStreamUri, GetSnapshotUri, GetVideoSources,
  GetVideoSourceConfiguration(s), GetVideoEncoderConfiguration(s),
  GetServiceCapabilities.
- PTZ (ver20): GetNodes, GetNode, GetConfigurations, GetConfiguration,
  GetConfigurationOptions, GetStatus, ContinuousMove, RelativeMove, Stop,
  GetPresets (always empty), GetServiceCapabilities.

Anything else returns a `ter:ActionNotSupported` fault.

Device information (firmware version, hostname, MAC used as serial number)
comes from the control port (`fw.version`, `sys.hostname`, `net.mac`), with
the `[camera]` fallbacks when the camera does not answer.

### PTZ mapping

The camera has no velocity or absolute move from the network, only button
presses: one press ("nudge") moves about 100 motor steps (about 9 degrees),
`stop` stops.

- ContinuousMove: the sign of x and y gives the direction (|v| <= `deadzone`
  is ignored, speed is otherwise ignored). One nudge is sent at once, then
  one every `nudge_interval` seconds (0.6) until Stop or the Timeout
  (`default_timeout` when the request has none, at most `max_timeout`). A
  diagonal alternates pan and tilt nudges. On timeout the stop command is sent.
- RelativeMove (TranslationGenericSpace): 1.0 is half of the axis range, so
  the number of nudges is `round(|x| * (pan_max - pan_min) / 2 / steps_per_nudge)`,
  at least 1 for a non-zero move, at most `max_nudges`. Pan nudges go
  first, then tilt, `nudge_interval` apart.
- Stop: cancels the nudges and publishes the stop command (`send_stop`).
- GetStatus: `GET ptz.pan`, `ptz.tilt`, `ptz.state` and `ptz.range`
  (`pan_min,pan_max,tilt_min,tilt_max`) mapped to PositionGenericSpace
  -1..1. On this camera "up" lowers the tilt value, hence `tilt_invert = true`.
  MoveStatus is MOVING while the gateway sends nudges or the camera reports
  `moving`/`calibrating`, UNKNOWN when the control port does not answer.

## Home Assistant

Add the ONVIF integration with the gateway host and HTTP port (8000), and the
`[auth]` user and password if set. The gateway answers WS-Discovery, so it
may also be proposed automatically (Home Assistant must be on the same
network segment; in Docker this needs host networking).

- Home Assistant streams from the URI given by `GetStreamUri`, so point
  `rtsp_uri` at a restream; a second direct client would be refused by the
  camera. Home Assistant adds the ONVIF user and password to that URI.
- Without `snapshot_uri`, Home Assistant takes snapshots from the stream.
- The `onvif.ptz` action defaults to ContinuousMove with a 0.5 s duration,
  i.e. one nudge followed by Stop. If Stop cuts the nudge short on your
  camera, use `move_mode: RelativeMove` (distance 0.1 is 2 nudges with the
  default range) or set `send_stop = false`.
- The camera time is the gateway host's clock (`GetSystemDateAndTime`).

## Tests

```
cd tools/onvif-gateway
python3 -m unittest -v
```

The tests start the gateway on 127.0.0.1 with a fake control port and a fake
MQTT broker, and cover GetDeviceInformation, GetCapabilities/GetServices,
GetProfiles, GetStreamUri, GetStatus, ContinuousMove/Stop/timeout,
RelativeMove, both topic layouts (per-entity default and shared topic),
MQTT keepalive and reconnect, WS-Discovery Hello and Probe (unicast), and UsernameToken digest, text,
replay and clock skew checks.

What has been tried beyond that: the python clients `onvif-zeep` 0.2.12 and
`onvif-zeep-async` 4.3.0 (the library Home Assistant uses), in a throwaway
virtualenv, against the gateway and the same fakes on localhost (device info,
capabilities, profiles, stream URI, PTZ status, moves, presets, auth). Not
tested yet: Home Assistant itself, other ONVIF clients (ONVIF Device Manager,
NVRs), multicast discovery on a real network, and the real camera.

## Limitations

- One RTSP client on the camera: the gateway only advertises a URI; use a
  restream.
- PTZ moves are nudge based: ContinuousMove ignores speed and moves in
  steps of about 9 degrees; RelativeMove is approximate; no AbsoluteMove,
  presets, home position or zoom.
- Moves need the MQTT broker; if it is unreachable the move returns a fault.
- Only SOAP 1.2 replies, HTTP only (no TLS, no HTTP digest auth), one
  profile, IPv4 discovery, no events, imaging or audio.
- GetNetworkInterfaces is minimal (camera MAC and address from the config).
