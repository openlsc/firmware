# SD rescue scripts

The image runs `openlsc/rescue.sh` from the card at boot only when its MD5 is in the allowlist. The allowlist is
`/etc/openlsc/rescue.md5`, which `compose.py` builds from the `*.sh` files in this directory, or
`/etc/config/openlsc/rescue.md5` on the CONFIG partition.

The files here are templates: `compose.py` replaces `@STOCK_MD5@` with the MD5 of the stock APP2 the image is built from,
then hashes the result into the allowlist. The finished scripts are in the build's `card-flash/openlsc/` and
`card-rehearsal/openlsc/` and on the installer card, as `rescue-<name>`. Copy one from the build you flashed to the card
as `openlsc/rescue.sh`, unchanged: any other bytes are ignored. `rescue_binding.py` stops a build whose allowlist,
script and stock APP2 do not belong together.

The guard is not cryptographic. It keeps stray or leftover card files from running as root. Anyone with the
card slot and a copy of an allowed script can still run that script.

- `restore-stock.sh`: rollback. It writes `openlsc/app2-stock.bin` (only if it is the stock APP2 the image was built from) to the
  partition named APP2 in `/proc/mtd`, verifies the write and reboots into stock. It works in safe mode, needs no
  network, and holds the board awake for the write. Under `OPENLSC_REHEARSAL=1` it only reports.

Safe mode and an `ak_rtsp` exit both give a 3-minute heartbeat-only window, then a deep sleep (fallback: a reset by the
AIC), so the board always reaches a next boot. A rescue script that needs longer can `touch /tmp/openlsc.hold`; the window
then lasts until the file is removed, at most 30 minutes. Safe mode has no Wi-Fi, because only `ak_rtsp` drives the
AIC's Wi-Fi. In safe mode, use the card (fix the settings, or put `openlsc/logs/` there) and the UART; network
rescue scripts work only while `ak_rtsp` runs.
