# shellcheck shell=sh
# Sourced first by the test_*_inner.sh scripts. Strips the container's busybox down to the commands the image
# links (the stock initrd's /bin, /sbin, /usr/bin and /usr/sbin), so a script that calls a missing command (touch,
# sync, head, grep, ...) fails here as it does on the camera. The removed tools move to /hostbin for the harness.
STOCK_LINKS="arp ash awk busybox cat chmod cp date devmem df dmesg echo free getty hostid hostname httpd id ifconfig
 init insmod kill killall klogd ln login ls lsmod md5sum mdev mkdir mkfs.vfat mount mv ping ps pwd reboot rm rmmod
 route sh sleep syslogd tail telnet tftp top udhcpc umount uptime usleep vi wget"
mkdir -p /hostbin
for f in /bin/* /sbin/* /usr/bin/* /usr/sbin/*; do
  [ -e "$f" ] || continue
  # shellcheck disable=SC2086,SC2116 # the unquoted echo turns the multi-line list into single spaces
  case " $(echo $STOCK_LINKS) " in *" ${f##*/} "*) ;; *) mv "$f" /hostbin/ ;; esac
done
PATH=$PATH:/hostbin; export PATH
