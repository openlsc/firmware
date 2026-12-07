# Documentation index

OpenLSC is pre-release: there is no published release, installer card image or browser builder yet. Read the
[README](../README.md) first. Owners of the indoor camera build the cards on their own computer with
[the guide](guide/indoor-camera.md); everything else is built from source, by people who can recover a camera over UART.

## Understand OpenLSC

- [Features and protocols](features.md): what OpenLSC implements, with ports, defaults and test status.
- [How it works](how-it-works.md): hardware, flash map, boot, `ak_rtsp`, configuration, security.
- [Compatible cameras](compatible-cameras.md): is my camera supported, and how to report a new one.
- [Solar camera (LSC 3225730)](av100/README.md): hardware, image format, power, AIC8800 link.
- [Legal notes](legal.md): your device, privacy, radio, interoperability.

## Install and use

- [Install on the indoor camera (LSC 3215672)](guide/indoor-camera.md): the step-by-step guide for beginners: backup,
  install and the way back, on a Mac, Linux or Windows.
- [The installer card](../installer/README.md): one SD card for both cameras: backup, settings, flash.
- [Using OpenLSC](using_openlsc.md): ports, the stream, changing settings, updates, security notes.
- [Troubleshooting](troubleshooting.md): real problems and their fixes.
- [Two-way audio](two_way_audio.md): talk through the speaker over the RTSP backchannel.
- [MQTT and Home Assistant](mqtt.md).

## Build and hack

- [Hacking guide](hacking.md): repository layout, build from source, RAM test, tests, UART and photos.
- Manual procedures, in this order: [back up by UART](manual/backup-uart.md) or
  [by microSD](manual/backup-sd.md), [build the image](manual/build.md),
  [flash and restore](manual/flash-and-restore.md).
- [Reproducible builds](manual/reproducible-builds.md): how to check that a build matches the source.
- [No remote shell, maintenance flag](manual/no-remote-shell.md), [the release kit](manual/kit.md),
  [stock capture](manual/stock-capture.md).

## Tests and status

- [Testing status](testing-status.md): what was tested on the host, in RAM and on hardware.
- [Hardware test checklists](hardware-test-checklists.md): tick-lists for your own camera.

Project history: [CHANGELOG](../CHANGELOG.md). Contributors: [CONTRIBUTING](../CONTRIBUTING.md). Exact behaviour of the
code: [specs/](../specs/README.md).
