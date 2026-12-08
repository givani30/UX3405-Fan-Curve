#!/bin/sh
# Leave stock firmware control in place and remove this package's installed files.
set -eu
if [ "$(id -u)" != 0 ]; then
    printf '%s\n' 'Run with: sudo sh uninstall.sh' >&2
    exit 1
fi
systemctl disable --now ux3405-fan-curve
if [ -d /sys/module/ux3405_fan_curve ]; then
    printf '%s\n' 'The module is still loaded. Check the service journal or stop the foreground service before removing it.' >&2
    exit 1
fi
dkms remove -m ux3405-fan-curve -v 0.3.0 --all
# Explicit installed files only; retain source and any user logs.
rm -f /etc/systemd/system/ux3405-fan-curve.service \
    /usr/local/lib/ux3405-fan-curve/fancontrol.py \
    /usr/local/lib/ux3405-fan-curve/curve_config.py \
    /usr/local/lib/ux3405-fan-curve/ux3405_fan_curve.ko
systemctl daemon-reload
printf '%s\n' 'Service and DKMS module removed; the user curve config, DKMS source and run logs are retained.'
