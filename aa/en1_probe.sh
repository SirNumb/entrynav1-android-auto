#!/bin/sh
# Looks at a head unit before the first test and says what en1_aa would find there. It only reads:
# nothing is written, started or changed. It prints no names, serial numbers or addresses.
#   sh en1_probe.sh

have() { if [ -e "$1" ]; then echo "  yes  $1"; else echo "  no   $1"; fi; }

echo "System"
uname -srm
sed -n 's/^Hardware[^:]*: */  /p; s/^Features[^:]*: */  /p' /proc/cpuinfo | sort -u
df -h / /tmp 2>/dev/null | awk '{print "  " $1, $2, $4, $6}'

echo "Programs and libraries"
for f in /usr/bin/vmostctl /usr/lib/libnvomx.so /usr/lib/libilmClient.so /usr/lib/libEGL.so \
         /usr/lib/libGLESv2.so /usr/lib/libasound.so.2 /etc/asound.conf /dev/nvhost-ctrl /dev/bus/usb; do
    have "$f"
done

echo "Sound devices of the kernel"
sed 's/^/  /' /proc/asound/pcm 2>/dev/null
echo "Names in asound.conf (for EN1_ALSA_DEV and EN1_ALSA_MIC)"
sed -n 's/^ *pcm\.\([A-Za-z0-9_]*\).*/  \1/p' /etc/asound.conf 2>/dev/null | sort -u

echo "USB devices (maker:model class, 18d1:2d00 to 2d05 = phone in accessory mode)"
for d in /sys/bus/usb/devices/*; do
    [ -r "$d/idVendor" ] || continue
    c=$(cat "$d"/*:*/bInterfaceClass 2>/dev/null | sort -u | tr '\n' ' ')
    echo "  $(cat "$d/idVendor"):$(cat "$d/idProduct") $c"
done

echo "Ports that en1_aa and the menu watcher use"
for p in 3490:dlt-daemon 10380:vmostd; do
    h=$(printf '%04X' "${p%%:*}")
    if grep -qi ":$h 00000000:0000 0A" /proc/net/tcp /proc/net/tcp6 2>/dev/null; then echo "  open   $p"; else echo "  closed $p"; fi
done
exit 0
