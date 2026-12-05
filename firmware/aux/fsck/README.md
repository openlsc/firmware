# Static fsck for the LSC 3225730 image

`fsck.fat` (dosfstools 4.2) and `fsck.exfat` (exfatprogs 1.2.6), static ARMv5 (zig cc, arm-linux-musleabi,
arm926ej_s, -Os, stripped), linked with `firmware/common/time32_shim.c` like every static binary on this camera.
`firmware/board/av100/compose.py` puts them in the image as `sbin/fsck.fat` and `sbin/fsck.exfat`. ak_rtsp's SD
clip recorder (`firmware/core/rec.c`) runs them when the card fails a write, turns read-only or does not mount, or on
`SET rec.repair 1`.

Both programs are GPL. Nothing of them is kept in this repository: `build-fsck.sh` downloads the upstream release
tarballs, checks them against pinned SHA-256s and builds into `dist/aux/fsck/` (git-ignored). Whoever distributes an
image that contains them must also offer their source (the two tarballs).

    tools/build/bootstrap.sh                 # once: the pinned Zig
    firmware/aux/fsck/build-fsck.sh          # -> dist/aux/fsck/fsck.fat, dist/aux/fsck/fsck.exfat

Checked under qemu-arm on a FAT32 image with a damaged FAT (`-n` finds it, `-a -w` repairs it with exit 1, a second
`-n` is clean) and on an exFAT image (clean: exit 0). Both print a codepage warning on stderr (no iconv in musl); it is
harmless.
