---
name: Bug report
about: Something does not work on your camera or with the installer
labels: bug
---

**Never attach dumps, backups or firmware images. Remove passwords, Wi-Fi names and IP addresses from logs.**

**Camera**
- Model and the two codes on the back (article number and SI code):
- Stock or already running OpenLSC:

**OpenLSC**
- OpenLSC version (`/usr/local/openlsc/MANIFEST.txt` on the camera, or the kit name):
- The `installer/make-card.sh` command you used (or how you built and flashed the image by hand), and your OS:

**What happened**
What you did, what you expected, what you saw:

**Logs**
`installer/log/indoor.log` from the card (redacted). If you have a UART console: the output of `openlsc_hwcheck.sh`
on the camera and the end of the camera log:
