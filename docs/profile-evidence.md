# Profile evidence for future curve support

This note records what is known before adding quiet and balanced curve
activation. Firmware profile selection and editable curve data are separate:
`FANL` selects an existing firmware policy, while the driver changes the
firmware's first twelve-point temperature/target row.

## Evidence matrix

| OS profile | `FANL` request | EC mode byte `0x14` | Stock first-row evidence | Status |
|---|---:|---:|---|---|
| Quiet | 1 | 2 in a live quiet capture | Live capture, including thresholds, hysteresis and both exposed target rows | Stock readback observed; custom quiet curve unsupported |
| Balanced | 0 | 1 inferred from the single-bit mode mapping | BIOS static policy 0 data only | No live capture; custom balanced curve unsupported |
| Performance | 2 | 4 in a live performance capture | Live capture matches BIOS static policy 2 | Default upper-point boost demonstrated by the prior fixed driver; configurable curves remain unverified |

The `FANL` argument mapping comes from the extracted BIOS SMI trace and the
Linux ASUS WMI mode mapping. The EC value relation is consistent with quiet
mask 2 selecting policy index 1 and performance mask 4 selecting index 2. The
balanced mask 1 / policy index 0 relation is an inference; it needs a live
balanced capture before code can rely on it.

## Captured stock tables

The recorded quiet snapshot (BIOS UX3405MA.309, OS profile quiet, EC byte
`0x14 = 2`) contains:

- Thresholds: `42,45,50,56,59,63,68,70,72,74,76,78`.
- Falling deltas: `1,3,4,4,4,4,4,4,3,3,3,3`.
- First exposed target row: `1750,2000,2500,2700,2900,2900,2900,2900,2900,2900,2900,2900` RPM.
- Second exposed target row: `2000,2200,2210,2220,2230,2240,2250,2260,2270,2280,2290,2300` RPM.

The recorded performance snapshot (OS profile performance, EC byte
`0x14 = 4`) contains:

- Thresholds: `42,45,50,55,58,61,64,67,71,73,75,80`.
- Falling deltas: `1,3,4,4,4,4,4,4,3,3,3,4`.
- First exposed target row: `1750,2000,2500,2700,2900,3100,3400,3700,4000,4400,5000,5000` RPM.
- Second exposed target row: `2200,2500,2800,3100,3600,4100,4700,5000,5100,5200,5300,5400` RPM.

The BIOS EC image also contains model-0 policy 0 data, which is the static
candidate for balanced. Its first-row thresholds are
`42,45,50,56,59,63,68,70,80,85,90,92`, falling deltas are
`1,3,4,4,4,4,4,4,4,4,4,4`, and the first target row is
`1750,2000,2500,2700,2900,3100,3400,3700,3700,3700,3700,3700` RPM. The live
balanced mapping and table must be captured before this candidate is treated as
the laptop's actual balanced baseline.

These are sequential RAM snapshots, not atomic reads. The firmware exposes
only two of its four initialized target rows through the current indexed
interface. The observed table still reflects firmware sensor selection and
hysteresis; point temperatures are not direct CPU-core thresholds.

## Driver implications

The current production driver checks EC mode byte `0x14 == 4`, assumes the
performance stock table, and restores it by requesting `FANL(2)`. It must not
apply the performance config while quiet or balanced is selected. Multi-profile
activation needs all of the following before it is ready for hardware use:

1. Build the module, stop the service, select balanced, then capture with
   `sudo python3 fancontrol.py --module build/ux3405_fan_curve.ko
   --capture-profile`, including EC mode byte, context flags, all exposed
   thresholds, hysteresis, both target rows, fan step and current fan RPM.
   The returned context array follows selector order `0x14,0x30,0x31,0x2f`.
2. Give each profile its own stock baseline and configuration validation. A
   write must be rejected unless the selected mode and complete expected stock
   table agree before the first EC write.
3. Restore with the matching `FANL` request and poll the complete exposed stock
   table for that profile. A profile change must remain firmware-owned and must
   not cause the driver to force another profile.
4. Exercise profile switching, service termination, lease expiry and suspend
   restoration on the controller before describing any custom profile as
   supported.

The configuration shipped by this repo currently contains only performance.
This evidence note does not enable quiet or balanced curve writes.
