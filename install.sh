#!/bin/sh
# Install a DKMS-managed module and an initially disabled systemd service.
set -eu
cd "$(dirname "$0")"
if [ "$(id -u)" != 0 ]; then
    printf '%s\n' 'Run from the repository with: sudo sh install.sh' >&2
    exit 1
fi
for command in dkms systemctl install python3; do
    command -v "$command" >/dev/null || {
        printf 'Required command is missing: %s\n' "$command" >&2
        exit 1
    }
done
if [ -d /sys/module/ux3405_fan_curve ]; then
    printf '%s\n' 'Stop the service first: sudo systemctl stop ux3405-fan-curve' >&2
    printf '%s\n' 'For a leftover idle module, run: sudo rmmod ux3405_fan_curve' >&2
    exit 1
fi
if [ ! -d "/lib/modules/$(uname -r)/build" ]; then
    printf '%s\n' 'Install the kernel headers matching the running kernel first.' >&2
    exit 1
fi
# Reject a bad user curve before changing DKMS or installed files.
if [ -e /etc/ux3405-fan-curve.toml ]; then
    python3 fancontrol.py --config /etc/ux3405-fan-curve.toml --check-config
else
    python3 fancontrol.py --config config/fan-curve.toml --check-config
fi
package=ux3405-fan-curve
version=0.3.0
source_dir="/usr/src/$package-$version"
install -d "$source_dir/driver"
install -m 644 packaging/dkms.conf "$source_dir/dkms.conf"
install -m 644 driver/Makefile driver/ux3405_fan_curve.c \
    driver/ec_read_protocol.h driver/ec_curve_protocol.h driver/ec_curve_config.h "$source_dir/driver/"
if [ ! -e "/var/lib/dkms/$package/$version/source" ]; then
    dkms add -m "$package" -v "$version"
fi
dkms build -m "$package" -v "$version" -k "$(uname -r)" --force
# Retire the fixed-curve registration only after the configurable module builds.
if dkms status -m "$package" -v 0.2.0 | grep -q .; then
    dkms remove -m "$package" -v 0.2.0 --all
fi
dkms install -m "$package" -v "$version" -k "$(uname -r)" --force
install -d /usr/local/lib/ux3405-fan-curve
install -m 644 fancontrol.py curve_config.py /usr/local/lib/ux3405-fan-curve/
if [ ! -e /etc/ux3405-fan-curve.toml ]; then
    install -m 644 config/fan-curve.toml /etc/ux3405-fan-curve.toml
fi
install -m 644 packaging/ux3405-fan-curve.service /etc/systemd/system/
systemctl daemon-reload
printf '%s\n' 'Installed without starting or enabling. Start with: sudo systemctl start ux3405-fan-curve'
