/* Offline validation/write-plan tests; never reads a device. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "ec_curve_config.h"

static void exercise(struct ux_curve curve, int shifted)
{
	const unsigned int stock_rpm[] = {UX_STOCK_RPMS};
	const unsigned int stock_temp[] = {UX_STOCK_TEMPERATURES};
	struct ux_curve_op ops[UX_PLAN_MAX];
	unsigned int memory[256] = {0}, i, j, word;
	int count = ux_curve_plan(&curve, shifted, ops);
	assert(count >= 0 && count <= UX_PLAN_MAX);
	for (i = 0; i < UX_POINTS; i++) {
		memory[0x40 + i] = stock_temp[i];
		memory[0xb0 + i * 2] = stock_rpm[i] & 255;
		memory[0xb1 + i * 2] = stock_rpm[i] >> 8;
	}
	if (shifted) memory[0x4b] = 110;
	for (i = 0; i < (unsigned int)count; i++) {
		struct ux_curve_op op = ops[i];
		assert((op.selector >= 0x40 && op.selector <= 0x4b) ||
		       (op.selector >= 0xb0 && op.selector <= 0xc7));
		assert(op.value <= 255);
		memory[op.selector] = op.value;
		if (op.word_selector)
			assert((memory[op.word_selector] | memory[op.word_selector + 1] << 8) == op.word_value);
		for (j = 0; j < UX_POINTS; j++) {
			if (j) assert(memory[0x40 + j] > memory[0x40 + j - 1]);
			word = memory[0xb0 + j * 2] | memory[0xb1 + j * 2] << 8;
			assert(word >= stock_rpm[j] && word <= UX_MAX_TRANSIENT_RPM);
		}
	}
	for (i = 0; i < UX_POINTS; i++) {
		assert(memory[0x40 + i] == curve.temperatures[i]);
		assert((memory[0xb0 + i * 2] | memory[0xb1 + i * 2] << 8) == curve.rpm[i]);
	}
}

int main(void)
{
	struct ux_curve defaults = {{UX_STOCK_TEMPERATURES}, {UX_DEFAULT_RPMS}}, curve;
	struct ux_curve_op ops[UX_PLAN_MAX];
	unsigned int i, j, value;
	assert(ux_curve_valid(&defaults));
	for (i = 0; i <= 1; i++) {
		exercise(defaults, i);
		curve = defaults;
		for (j = 0; j < UX_POINTS; j++) curve.temperatures[j] = 30 + j;
		exercise(curve, i);
		curve = defaults;
		curve.rpm[9] = 5500; curve.rpm[10] = 6000; curve.rpm[11] = 6200;
		exercise(curve, i);
	}
	/* Every permitted target at each point, with valid neighboring values.
	 * Exercises high/low/bridge byte orders and both activation contexts. */
	{
		const unsigned int stock_rpm[] = {UX_STOCK_RPMS};
	for (i = 0; i < UX_POINTS; i++) {
		for (value = stock_rpm[i]; value <= UX_MAX_RPM; value++) {
			curve = defaults;
			for (j = i; j < UX_POINTS; j++)
				if (curve.rpm[j] < value) curve.rpm[j] = value;
			exercise(curve, 0); exercise(curve, 1);
		}
	}
	}
	/* Every reachable threshold at each position, in both activation contexts. */
	{
		const unsigned int stock_temp[] = {UX_STOCK_TEMPERATURES};
	for (i = 0; i < UX_POINTS; i++) {
		for (value = UX_MIN_TEMP + i; value <= stock_temp[i]; value++) {
			curve = defaults;
			for (j = 0; j < i; j++) {
				unsigned int limit = value - (i - j);
				curve.temperatures[j] = stock_temp[j] < limit ? stock_temp[j] : limit;
			}
			curve.temperatures[i] = value;
			exercise(curve, 0); exercise(curve, 1);
		}
		for (j = 0; j < 5; j++) {
			const unsigned int invalid_rpm[] = {0, 1749, 6201, 65535, ~0u};
			curve = defaults; curve.rpm[i] = invalid_rpm[j];
			assert(!ux_curve_valid(&curve));
			assert(ux_curve_plan(&curve, 0, ops) == -EINVAL);
		}
	}
	}
	/* Rejected inputs must not produce even the first operation. */
	for (i = 0; i < UX_POINTS; i++) {
		for (value = 0; value < 65536; value++) {
			curve = defaults; curve.temperatures[i] = value;
			if (!ux_curve_valid(&curve)) {
				memset(ops, 0x5a, sizeof(ops));
				assert(ux_curve_plan(&curve, 0, ops) == -EINVAL);
				assert(ops[0].selector == 0x5a5a5a5a);
			}
		}
	}
	assert(ux_curve_plan(&defaults, 2, ops) == -EINVAL);
	puts("PASS: full-curve bounds, all point RPM values, intermediate word bounds, threshold ordering and final readback model; no hardware accessed");
	return 0;
}
