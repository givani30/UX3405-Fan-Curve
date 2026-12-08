# UX3405 Fan Curve

Automatic fan control for the ASUS Zenbook UX3405MA with BIOS **UX3405MA.309**.
The laptop firmware still selects fan steps and drives the fan. This project
changes the firmware's first performance target row and returns to the factory
performance table when the service stops.

## Current support and evidence

Implemented: the service and driver accept one configurable twelve-point
**performance** curve. Quiet and balanced stay under factory control; this
release has no editable curves for those profiles.

Offline-tested: TOML validation, the constrained EC write plan, modeled
intermediate values, transition bounds, read-only capture command handling and
protocol fault injection pass without accessing EC hardware. The complete
configurable driver builds against the running kernel headers.

Hardware-verified: the default file keeps the first nine stock targets and
raises the last three to 5500/6000/6200 RPM at 73/75/80°C. That exact upper-point
path ran under the prior fixed-curve driver and reached roughly 6200 RPM under a
synthetic workload; thermal throttling still occurred. Earlier single-point
stock restoration was independently verified.

Not hardware-verified: the new read-only capture command, arbitrary twelve-point
edits, the configurable planner, full-table restoration, and this version's
suspend, profile-change and crash cleanup. Quiet and balanced custom curves are
not supported. The firmware also uses an auxiliary sensor, so configured
thresholds are not direct CPU-core temperature limits.

## Configure

Edit `config/fan-curve.toml` before a foreground run, or
`/etc/ux3405-fan-curve.toml` after installation. The file contains twelve
`[temperature, RPM]` pairs. Validation requires temperatures to increase from
30 to 80°C and be no later than the stock performance thresholds. Targets must
stay between 1750 and 6200 RPM, never decrease, and meet or exceed the stock
performance target at every point.

Check a file without root access or hardware access:

```sh
python3 fancontrol.py --config config/fan-curve.toml --check-config
```

To collect the active firmware table without changing it, stop the service,
select the desired normal platform profile, then run:

```sh
sudo systemctl stop ux3405-fan-curve
sudo python3 fancontrol.py --module build/ux3405_fan_curve.ko --capture-profile
```

The capture reads the mode/context bytes, both exposed threshold and target
rows, hysteresis, and current fan telemetry. It is sequential and must not be
treated as an atomic snapshot. It does not apply a configured curve.

Any non-default curve is currently an unverified user configuration. Change it
only if you can recover through the normal firmware profile controls.

## Install and use

Requires Python 3.11+, DKMS and headers for the running kernel. When upgrading,
stop the existing service first; skip the first command on a new installation.

```sh
sudo systemctl stop ux3405-fan-curve
sudo sh install.sh
sudo systemctl start ux3405-fan-curve
```

Select **performance** in the laptop's normal profile settings. To start the
service automatically at boot:

```sh
sudo systemctl enable ux3405-fan-curve
```

Stopping, closing the device, suspend and lease expiry request the stock
performance table. The service renews a 180-second kernel lease. A detected EC
error stops the service; if restoration cannot be verified, retain the journal
and select another normal profile, then performance.

```sh
systemctl status ux3405-fan-curve
journalctl -u ux3405-fan-curve -f
sudo systemctl stop ux3405-fan-curve
sudo sh uninstall.sh
```

DKMS rebuilds the module for kernel updates. Uninstalling keeps the user's
`/etc/ux3405-fan-curve.toml` file and DKMS source.

## Development

```sh
make                       # Builds in build/; does not load the module
make test                  # Offline tests; no EC access
sudo python3 fancontrol.py # Foreground run; stop the installed service first
```

Profile-specific firmware findings and the remaining evidence needed for quiet
and balanced support are summarized in [docs/profile-evidence.md](docs/profile-evidence.md).
