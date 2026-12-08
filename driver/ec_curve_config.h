/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UX3405_EC_CURVE_CONFIG_H
#define UX3405_EC_CURVE_CONFIG_H

#define UX_POINTS 12
#define UX_MIN_TEMP 30
#define UX_MAX_TEMP 80
#define UX_MIN_RPM 1750
#define UX_MAX_RPM 6200
#define UX_STOCK_TEMPERATURES 42,45,50,55,58,61,64,67,71,73,75,80
#define UX_STOCK_RPMS 1750,2000,2500,2700,2900,3100,3400,3700,4000,4400,5000,5000
#define UX_DEFAULT_RPMS 1750,2000,2500,2700,2900,3100,3400,3700,4000,5500,6000,6200
#define UX_MAX_TRANSIENT_RPM 6286
#define UX_PLAN_MAX (UX_POINTS * 4)

struct ux_curve {
	unsigned int temperatures[UX_POINTS];
	unsigned int rpm[UX_POINTS];
};
struct ux_curve_op {
	unsigned int selector, value;
	/* Nonzero for a target byte: verify the entire intermediate/final word. */
	unsigned int word_selector, word_value;
};

static inline int ux_curve_valid(const struct ux_curve *curve)
{
	static const unsigned int stock_temperatures[UX_POINTS] = {UX_STOCK_TEMPERATURES};
	static const unsigned int stock_rpm[UX_POINTS] = {UX_STOCK_RPMS};
	unsigned int i;
	for (i = 0; i < UX_POINTS; i++) {
		if (curve->temperatures[i] < UX_MIN_TEMP || curve->temperatures[i] > UX_MAX_TEMP ||
		    curve->rpm[i] < UX_MIN_RPM || curve->rpm[i] > UX_MAX_RPM)
			return 0;
		if (curve->temperatures[i] > stock_temperatures[i] || curve->rpm[i] < stock_rpm[i])
			return 0;
		if (i && (curve->temperatures[i] <= curve->temperatures[i - 1] ||
		          curve->rpm[i] < curve->rpm[i - 1])) return 0;
	}
	/* This performance profile may request more cooling than stock, never less. */
	return curve->rpm[UX_POINTS - 1] >= 5000;
}

/* Pure write planner: called only after complete stock readback. No port I/O.
 * Addresses are derived here, never accepted from configuration or userspace.
 * Target byte order avoids an intermediate below both original and requested
 * speeds. Lower thresholds first (ascending), then higher ones (descending),
 * preserves strictly ordered temperature thresholds after every byte write.
 */
static inline int ux_curve_plan(const struct ux_curve *curve, int shifted,
				struct ux_curve_op ops[UX_PLAN_MAX])
{
	const unsigned int old_rpm[UX_POINTS] = {UX_STOCK_RPMS};
	unsigned int old_temp[UX_POINTS] = {UX_STOCK_TEMPERATURES};
	unsigned int i, count = 0, selector, old, value, first, middle;
	if (!ux_curve_valid(curve) || (shifted != 0 && shifted != 1)) return -EINVAL;
	if (shifted) old_temp[UX_POINTS - 1] = 110;
	for (i = 0; i < UX_POINTS; i++) {
		old = old_rpm[i]; value = curve->rpm[i]; selector = 0xb0 + i * 2;
		if (value == old) continue;
		first = (value >> 8) >= (old >> 8); /* high byte first when increasing */
		middle = first ? ((value & 0xff00) | (old & 255)) : ((old & 0xff00) | (value & 255));
		/* A large increase from a stock low byte such as 0xd6 would
		 * overshoot the observed full-speed range if high-byte first.
		 * Bridge one high-byte unit below the requested target instead. */
		if (middle > UX_MAX_TRANSIENT_RPM) {
			ops[count++] = (struct ux_curve_op){selector + 1, (value >> 8) - 1,
				selector, ((value & 0xff00) - 256) | (old & 255)};
			ops[count++] = (struct ux_curve_op){selector, value & 255, selector, value - 256};
			ops[count++] = (struct ux_curve_op){selector + 1, value >> 8, selector, value};
			continue;
		}
		ops[count++] = (struct ux_curve_op){selector + first,
			first ? value >> 8 : value & 255, selector, middle};
		ops[count++] = (struct ux_curve_op){selector + !first,
			first ? value & 255 : value >> 8, selector, value};
	}
	for (i = 0; i < UX_POINTS; i++)
		if (curve->temperatures[i] < old_temp[i])
			ops[count++] = (struct ux_curve_op){0x40 + i, curve->temperatures[i], 0, 0};
	for (i = UX_POINTS; i-- > 0;)
		if (curve->temperatures[i] > old_temp[i])
			ops[count++] = (struct ux_curve_op){0x40 + i, curve->temperatures[i], 0, 0};
	return count;
}
#endif
