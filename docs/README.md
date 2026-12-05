# Documentation index

New here? Read the [README](../README.md) and run `./openlsc`: you do not need anything below to install OpenLSC. These
pages are for details, hacking, or when something goes wrong.

## Understand OpenLSC

- [Features and protocols](features.md): everything OpenLSC implements, with ports, defaults and test status.
- [How it works](how-it-works.md): hardware, flash map, boot, `ak_rtsp`, configuration, security.
- [Compatible cameras](compatible-cameras.md): is my camera supported, and how to report a new one.
- [Legal notes](legal.md): your device, privacy, radio, interoperability.

## Install and use

- [Using OpenLSC day to day](using_openlsc.md): every command and setting, ports, updates, security notes.
- [Troubleshooting](troubleshooting.md): real problems and their fixes.
- [Two-way audio](two_way_audio.md): talk through the speaker.
- [MQTT and Home Assistant](mqtt.md).

## Hack

- [Hacking guide](hacking.md): repository layout, build from source, RAM test, tests, UART and photos.
- Manual procedures, in this order: [back up by UART](manual/backup-uart.md) or
  [by microSD](manual/backup-sd.md), [build the image](manual/build.md),
  [flash and restore](manual/flash-and-restore.md).
- [No remote shell, maintenance flag](manual/no-remote-shell.md), [the release kit](manual/kit.md),
  [stock capture](manual/stock-capture.md).

## Tests and status

- [Testing status](testing-status.md): what was tested on the host, in RAM and on hardware.
- [Hardware test checklists](hardware-test-checklists.md): tick-lists for your own camera and for the `openlsc` program.

Project history: [CHANGELOG](../CHANGELOG.md). Contributors: [CONTRIBUTING](../CONTRIBUTING.md). Exact behaviour of the
code: [specs/](../specs/README.md).
