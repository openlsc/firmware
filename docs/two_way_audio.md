# Two-way audio: talk through the camera speaker

*What this page is for: speaking through the camera from your computer or from Home Assistant, Frigate or go2rtc.
You need it only if you want sound to come out of the camera.*

OpenLSC can play your voice, or an audio file, on the camera's speaker.

It uses the standard **RTSP audio backchannel** (ONVIF Streaming Specification Require header): the client sends
sound to the camera inside the RTSP session. It runs on the RTSP port (554, the camera's video port), so there is no
extra port. Any client that speaks it (go2rtc, Frigate through go2rtc, Home Assistant's WebRTC
card, some NVRs) can talk to the camera. The
design is in [specs/audio.md](../specs/audio.md), step 1.

**Status: `talk` (the speaker) is validated on two cameras** (see [testing status](testing-status.md)). The
rest (`say`, go2rtc and Frigate set-ups) follows the same path; please report what you hear.

## What you need

- The **video password** (`./openlsc rtsp-auth set`). The camera **never offers talk without it**: anyone on
  your network could otherwise speak through the camera. There is no "open talk" mode.
- Audio output on (the default). The setting `audio.out_enable=1`, and `audio.talk_enable=1` (the default).
- An image built from this version (`./openlsc update`).

## From this computer

```bash
./openlsc talk            # your microphone, until Ctrl-C
./openlsc talk 30         # the same, at most 30 seconds
./openlsc talk test       # a 2 second test tone: checks the whole chain without a microphone
./openlsc say hello.mp3   # any audio file ffmpeg can read (a WAV at 8 kHz mono 16-bit needs no ffmpeg)
```

The native `openlsc` binary needs no external program for this on Linux and Windows: it decodes WAV, MP3, FLAC and Ogg
Vorbis files itself and captures the microphone itself (PulseAudio / PipeWire on Linux, WASAPI on Windows; macOS still
needs ffmpeg).

There is no separate talk program: any client that speaks the RTSP audio backchannel can talk to the speaker, for
example go2rtc or Home Assistant's WebRTC card (through go2rtc), as below.

## From go2rtc, Frigate and Home Assistant

go2rtc asks every RTSP camera for the backchannel (`Require: www.onvif.org/ver20/backchannel`). OpenLSC
answers it when the video password is on; without it OpenLSC answers `551 Option not supported`, and go2rtc
falls back to a plain video stream, which is exactly what a camera without a speaker does. The addresses
below use the documentation address `192.0.2.10`: replace it, and URL-encode special characters of the
password (`@` = `%40`, `:` = `%3A`, `/` = `%2F`).

`go2rtc.yaml` (also the `go2rtc:` section of Frigate's config):

```yaml
streams:
  openlsc:
    - rtsp://viewer:PASSWORD@192.0.2.10:554/
  # for a browser: add an Opus copy of the camera's audio
  openlsc_web:
    - ffmpeg:openlsc#audio=opus
```

Frigate (recording from the go2rtc restream, so that go2rtc is the **only** client of the camera):

```yaml
cameras:
  openlsc:
    ffmpeg:
      inputs:
        - path: rtsp://127.0.0.1:8554/openlsc
          input_args: preset-rtsp-restream
          roles: [detect, record]
```

Home Assistant, with go2rtc (or the Frigate add-on) and the WebRTC Camera card:

```yaml
type: custom:webrtc-camera
url: openlsc
media: video,audio,microphone
```

The browser needs HTTPS for the microphone. Press and hold the microphone button to talk.
These snippets follow the go2rtc, Frigate and card documentation; they have **not been run against an
OpenLSC camera yet**.

### One client at a time

The camera serves **one RTSP client at a time**, and this version does not change that (a second slot
costs a rewrite of the connection loop and is decided only after a hardware test). What is guaranteed:
a single RTSP connection can carry the video, the microphone and the talk track together, so a client that
adds the backchannel to its one connection works (go2rtc does this for its producer). What it means in
practice:

- Let **go2rtc be the only client of the camera**, and point Frigate, Home Assistant and your viewers at
  go2rtc (as in the Frigate example above). Do not also open the camera directly with another player or
  with Frigate's own ffmpeg: it would wait, or cut the other one.
- `./openlsc talk` opens its own connection. While go2rtc is connected, it waits like any other second client.
  Stop the stream (or the go2rtc source) first, or run `./openlsc talk` when nothing else watches.
- If a client that opens a separate connection just to talk is needed, report it: that is the case a second
  slot would solve.

## Half duplex, hiss and settings

The camera's microphone is replaced by silence **only while speech is playing** on the speaker (and for
300 ms after it): this prevents the screech of the speaker feeding the microphone, and it does not mute
the camera while a client keeps the talk channel open and sends silence, as go2rtc does. The video and
the audio timestamps are not affected. A stream of silence also does not switch the amplifier on, so no
hiss while nobody speaks.

Settings (port 8091 from the camera itself, in a root shell on the UART console or the maintenance telnet; saved in `/etc/config/openlsc/audio_out`):

| Key | Values | Meaning |
|---|---|---|
| `audio.talk_enable` | `1` (default), `0` | soft switch of talk (`0`: the camera refuses the backchannel with 551, and ends a talk in progress within a second) |
| `audio.talk_duplex` | `half` (default), `full` | `full` never mutes the microphone (use it with headphones elsewhere, or to hear the echo) |
| `audio.out_volume`, `audio.out_gain`, `audio.out_amp` | see [speaker output](troubleshooting.md#speaker-output-test-the-camera-speaker-by-ear-step-a) | volume and amplifier |

```bash
printf 'SET audio.talk_duplex full\n' | nc -w 2 127.0.0.1 8091
printf 'LIST\n' | nc -w 2 127.0.0.1 8091 | grep -E 'audio\.(talk|out)_'
```

Read-only state and counters on the same port: `audio.talk_state` (`idle` or `active`), `audio.talk_codec`
(`pcmu` or `pcma`), `audio.talk_packets`, `audio.talk_dropped`, `audio.talk_lost` (packets that never
arrived), `audio.talk_sessions`, `audio.talk_mic_muted`, and for the speaker buffer `audio.out_underruns`,
`audio.out_drops`, `audio.out_buf_ms`. During a good talk, `underruns` and `lost` stay at about 0.

## When it does not work

- **`./openlsc talk` says the camera does not offer talk:** the video password is off (`./openlsc
  rtsp-auth status`), or `audio.out_enable=0` / `audio.talk_enable=0`, or the speaker failed to start
  (`audio.out_state` should be `idle`).
- **Login refused:** the user or password is wrong; `./openlsc rtsp-auth set` chooses new ones.
- **The camera does not answer, or waits:** another client holds the camera, see above.
- **Silence, or only clicks:** check the speaker alone first with the beep (`./openlsc talk test` sends a
  tone; the beep test is in the [speaker output](troubleshooting.md#speaker-output-test-the-camera-speaker-by-ear-step-a)
  section). Then watch `audio.talk_packets` rise while you speak.
- **Choppy voice:** `audio.out_underruns` rises: the Wi-Fi link drops packets or is late. Talk is carried
  in the RTSP TCP connection, so nothing is lost, but it can arrive late.
- **Voice too quiet:** raise `audio.out_volume` (default 100, the maximum) or the hardware `audio.out_gain`.

## Security

The password is a Digest login (as for the video): the audio itself is **not encrypted**, so someone on
the same network who can capture packets hears what is said. Do not expose port 554 to the Internet; use a
VPN. Failed logins are slowed down and the connection is closed after five. Talk follows the video
password: switching the password off, or choosing another one, ends a talk in progress within a second. So does
`audio.talk_enable=0`. UDP audio is accepted only from the address of the RTSP client.

## Cost on the camera

Measured on the build: the stripped `ak_rtsp` grows by about 13 KB (the project estimate was 8 to 15 KB).
The jitter buffer already existed. Expected CPU while talking, not measured yet on a camera: well under
0.5 % (about 50 packets a second, a table-free decode and an integer energy gate); nothing when nobody
talks.

## Hardware check list (for whoever tests on a camera)

Replace `<cam>` by the camera address and `viewer` by the stream user. Prerequisite: an image with this
version flashed (`./openlsc update`), `./openlsc rtsp-auth set` done.

```bash
# 1. The plain stream is unchanged (no Require header): same SDP, no talk track
ffprobe -rtsp_transport tcp rtsp://viewer:PASSWORD@<cam>:554/ 2>&1 | grep -E 'Stream|Audio|Video'

# 2. Without the password: the camera refuses a talk request (551) and still serves video
./openlsc rtsp-auth disable && ./openlsc talk test            # expect: "does not offer talk"
./openlsc rtsp-auth set                                    # back on

# 3. Tone, file, microphone (listen at the camera)
./openlsc talk test
./openlsc say hello.wav
./openlsc talk 20

# 4. Counters during and after a 10 s talk (loopback port, in a root shell on the camera)
printf 'LIST\n' | nc -w 2 127.0.0.1 8091 | grep -E 'audio\.(talk|out)_'
#    expect packets about 500 per 10 s, dropped 0, lost 0, underruns 0, state idle afterwards,
#    and the amplifier off 2 s after the end (no hiss)

# 5. Half duplex: while talking, the camera's own microphone (ffplay of the stream) goes silent only
#    while you speak; with audio.talk_duplex=full it does not.
ffplay -rtsp_transport tcp rtsp://viewer:PASSWORD@<cam>:554/      # in another terminal, mind: one client at a time

# 6. go2rtc / Frigate / Home Assistant: the snippets above; note what works and the failure mode of the
#    single RTSP slot when go2rtc and another client are connected.
```

What to report: the exit codes, the `audio.talk_*` and `audio.out_*` lines after a talk, whether the voice
is clear, any pop when the amplifier switches, and `top` on the camera during a talk (CPU of `ak_rtsp`).
