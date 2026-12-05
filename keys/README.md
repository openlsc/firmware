# Release keys

`release-ed25519.pub` is the public half of the firmware release key: 64 hex digits (ed25519, RFC 8032). It is
built into every image as `/etc/akam/release.pub` and checked by `akam-verify` before an OTA or card install
writes flash. A `release-ed25519.next.pub` may sit next to it during a key change; images carry both.

The secret half is **never** in this repository, in a kit or on a build host. The key owner keeps it in the macOS
Keychain (item `akam-release-ed25519`) or in `~/.config/akam/release-ed25519.key` (mode 0600), with an
encrypted backup off the machine. Losing it means new images can only be installed over UART.

Generate (once, by the key owner):

    make -C firmware/verify host
    firmware/verify/akam-sign keygen ~/.config/akam/release-ed25519.key keys/release-ed25519.pub

Sign a release: `tools/release/sign_image.sh --board av130|av100 --version V --counter N IMAGE`.
The trailer format is in `firmware/verify/trailer.h`.
