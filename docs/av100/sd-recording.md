# Event clips on the SD card

Every motion or PIR event is also written to the camera's SD card, so events survive a lost uplink, relay or
server. A client fetches the clips it has no recording of whenever the camera is awake. The implementation is
`firmware/core/rec.c`.

## Clips

- Location: `/tmp/sdcard/openlsc/rec/YYYYMMDD/HHMMSS-NNN.akc`. A clip is renamed `…-u.akc` once a client marks it
  uploaded, and kept.
- A clip starts with the lead-in ring (the frames buffered before the trigger) and ends 5 s after the motion. Long
  events are split at 120 s.
- `.akc` is the main program's own container for the encoded video and audio frames. A client converts it to FLV
  and remuxes it with standard tools (for example to 10 s MPEG-TS segments with AAC audio).
- On a PIR wake there is no footage from before the boot: the lead-in starts once the encoder runs (see
  [media.md](media.md#wake-to-first-frame)).

## Rotation

Rotation keeps 5 % of the card, and at least 256 MB, free. It deletes the oldest uploaded clips first, then the
oldest clips not yet uploaded.

## Clip server

HTTP on **127.0.0.1:8092**, loopback only. It is meant for a client with loopback access, in practice a remote
client through the relay (the relay client in `firmware/relay` exposes it as its `files` service).

| Route | Purpose |
|---|---|
| `/rec/list` | list the clips |
| `/rec/file` | download one clip |
| `/rec/mark` | mark a clip uploaded (renames it to `-u.akc`) |
| `/rec/log`, `/rec/logs` | the field logs that `main.sh` keeps in `openlsc/log/` on the card |

A typical client skips clips that its own live recordings already cover (for example ≥ 90 %), converts and imports
the rest as events marked "recorded on camera", and then marks them.

## Card health

`rec.card` reports `ok`, `missing`, `unmounted`, `readonly`, `error` or `repairing`.

- A failed write, a read-only remount or a card that does not mount triggers one `fsck.fat` / `fsck.exfat` run per
  boot (the tools are in the image under `sbin/`).
- `SET rec.repair 1` runs a repair on request.
- `SET rec.format erase-all-clips` erases the card. The confirmation word is part of the command.

Repeated hard power cuts can corrupt the card's FAT, after which the kernel mounts it read-only. Deep sleep cuts the
host's power without notice, which is why clips are closed and synced before every sleep.

## Video never depends on the card

The encoder and audio threads only copy frames into a 1.5 MiB RAM queue; a separate writer drains it. A writer
stuck for 15 s keeps nobody awake, and the sleep path's `sync()` is capped at 2 s.

## Power

- A clip being written, or a clip transfer within the last 30 s, holds the camera awake.
- Before sleeping, the open clip is closed and fsynced.
- When the camera comes online with clips not yet uploaded, it stays awake 60 s so a client can fetch them.

See [power.md](power.md) for the rest of the sleep policy.
