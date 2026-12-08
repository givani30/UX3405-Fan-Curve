#!/usr/bin/env python3
"""Maintain the configured UX3405MA.309 performance curve; never select a profile."""
import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import time

from curve_config import load_curve

PROFILE = Path('/sys/firmware/acpi/platform_profile')
DEVICE = '/dev/ux3405-fan-curve'
MODULE = 'ux3405_fan_curve'


def status(fd):
    os.lseek(fd, 0, os.SEEK_SET)
    return json.loads(os.read(fd, 4096))


def read_profile_snapshot(fd):
    """Request a read-only snapshot of the currently selected firmware table."""
    os.write(fd, b'probe')
    snapshot = status(fd)
    if not valid_profile_snapshot(snapshot):
        raise RuntimeError(f"profile snapshot failed: {snapshot}")
    return snapshot


def valid_profile_snapshot(snapshot):
    """Reject incomplete or malformed table captures before printing them."""
    if not isinstance(snapshot, dict) or snapshot.get('profile_snapshot') is not True:
        return False
    arrays = (('context', 4, 255), ('thresholds', 12, 255),
              ('hysteresis', 12, 255), ('targets', 24, 65535))
    for key, length, maximum in arrays:
        values = snapshot.get(key)
        if not isinstance(values, list) or len(values) != length:
            return False
        if any(type(value) is not int or not 0 <= value <= maximum for value in values):
            return False
    for key, maximum in (('sensor', 255), ('step', 255), ('speed', 65535),
                         ('pwm', 255), ('table_target', 65535)):
        value = snapshot.get(key)
        if type(value) is not int or not 0 <= value <= maximum:
            return False
    return True


def decide(profile, state):
    """An EC error ends this run; successful suspend cleanup permits reapply."""
    if state['error'] or state['phase'] == 'restore_failed':
        raise RuntimeError(f"driver stopped: {state}")
    if profile != 'performance':
        # The driver observes the EC policy change. Do not reload performance
        # while a user's new profile request is still pending.
        return None
    if state['active']:
        return b'renew'
    if state['phase'] in ('ready', 'restored', 'profile_changed'):
        return b'shift'
    raise RuntimeError(f"unexpected inactive driver: {state}")


def throttle_counts():
    values = {}
    for path in Path('/sys/devices/system/cpu').glob('cpu*/thermal_throttle/*'):
        if not (path.name.endswith('_count') or path.name.endswith('_total_time_ms')):
            continue
        try:
            values[str(path.relative_to('/sys/devices/system/cpu'))] = int(path.read_text())
        except (OSError, ValueError):
            pass
    return values


def throttle_delta(before, after):
    # Keep per-CPU values: package counters are duplicated across CPUs and
    # summing them would exaggerate throttling.
    return {key: value - before[key] for key, value in after.items()
            if key in before and value >= before[key] and value != before[key]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modules = parser.add_mutually_exclusive_group()
    modules.add_argument('--installed', action='store_true',
                         help='load the DKMS module for the running kernel with modprobe')
    modules.add_argument('--module', type=Path,
                        default=Path(__file__).resolve().parent / 'build/ux3405_fan_curve.ko')
    parser.add_argument('--config', type=Path, help='TOML file containing 12 performance points')
    parser.add_argument('--check-config', action='store_true',
                        help='validate and print the curve without root or hardware access')
    parser.add_argument('--capture-profile', action='store_true',
                        help='read the active firmware profile table without changing it')
    args = parser.parse_args()
    if args.config is None:
        args.config = (Path('/etc/ux3405-fan-curve.toml') if args.installed else
                       Path(__file__).resolve().parent / 'config/fan-curve.toml')
    try:
        curve = load_curve(args.config)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    if args.check_config:
        print(curve.table())
        return
    if os.geteuid() != 0:
        parser.error('run with sudo')
    for name in (MODULE, 'ux3405_curve_test', 'ux3405_ec_probe'):
        if Path('/sys/module', name).exists():
            parser.error(f'{name} is already loaded; stop the other EC tool first')
    stopping = False

    def stop(signum, frame):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGINT, stop)
    signal.signal(signal.SIGTERM, stop)
    loader = ['modprobe', MODULE] if args.installed else ['insmod', str(args.module.resolve())]
    subprocess.run(loader + curve.module_arguments(), check=True)
    if args.capture_profile:
        fd = None
        try:
            fd = os.open(DEVICE, os.O_RDWR | os.O_CLOEXEC)
            snapshot = read_profile_snapshot(fd)
            print(json.dumps({'captured_at_epoch': time.time(),
                              'platform_profile': PROFILE.read_text().strip(),
                              'driver': snapshot}, indent=2), flush=True)
        finally:
            try:
                if fd is not None:
                    os.close(fd)
            finally:
                subprocess.run(['rmmod', MODULE], check=True)
        return
    fd = None
    baseline = throttle_counts()
    try:
        fd = os.open(DEVICE, os.O_RDWR | os.O_CLOEXEC)
        print(f'Configured curve from {args.config}:\n{curve.table()}', flush=True)
        print('Curve service ready; waiting for performance mode. Ctrl-C restores stock.', flush=True)
        previous = None
        next_report = 0
        performance_since = None
        while not stopping:
            profile = PROFILE.read_text().strip()
            state = status(fd)
            if profile == 'performance':
                if performance_since is None:
                    performance_since = time.monotonic()
            else:
                performance_since = None
            command = decide(profile, state)
            # Let a newly selected firmware policy finish loading its tables.
            if command == b'shift' and time.monotonic() - performance_since < 2:
                command = None
            if command:
                os.write(fd, command)
                state = status(fd)
            summary = (profile, state['phase'])
            if summary != previous or time.monotonic() >= next_report:
                print(json.dumps({'profile': profile, 'driver': state,
                                  'throttle_delta': throttle_delta(baseline, throttle_counts())}), flush=True)
                previous = summary
                next_report = time.monotonic() + 10
            time.sleep(1)
    finally:
        try:
            if fd is not None:
                try:
                    os.write(fd, b'stop!')
                    final = status(fd)
                    print('Final driver status: ' + json.dumps(final), flush=True)
                    if final['attempted'] and not (final['restored'] or final['superseded']):
                        raise RuntimeError('Stock restoration was not verified; select another normal profile.')
                finally:
                    os.close(fd)
        finally:
            print('Workload throttle delta: ' + json.dumps(throttle_delta(baseline, throttle_counts())), flush=True)
            subprocess.run(['rmmod', MODULE], check=True)


if __name__ == '__main__':
    main()
