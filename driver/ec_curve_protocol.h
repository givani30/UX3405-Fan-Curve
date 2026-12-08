/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UX3405_EC_CURVE_PROTOCOL_H
#define UX3405_EC_CURVE_PROTOCOL_H
#include "ec_read_protocol.h"

/* Step 11 persists strictly above 75 - 3; the shifted final step falls
 * strictly below 110 - 4. Both adjacent stock speed targets are 5000. */
#define UX_TRANSITION_SENSOR_MIN 73
#define UX_TRANSITION_SENSOR_MAX 105
static inline int ux_transition_sample_allowed(unsigned int sample)
{
	return sample >= UX_TRANSITION_SENSOR_MIN && sample <= UX_TRANSITION_SENSOR_MAX;
}

/* Internal indexed write transport. Device commands expose only the fixed
 * curve and activation operations below, never arbitrary selector/value pairs.
 * Restoration uses firmware's existing FANL(2) profile request. */
static inline int ux_curve_write_index(struct ux_io *io, unsigned int selector,
				unsigned int value, struct ux_result *r)
{
	unsigned long long deadline;
	const unsigned short ports[] = {UX_STATUS_PORT, UX_STATUS_PORT,
		UX_DATA_PORT, UX_DATA_PORT, UX_DATA_PORT};
	unsigned char bytes[] = {0xff, 0xcd, 0, selector, value};
	int i, err;
	*r = (struct ux_result){ .phase = UX_IDLE };
	deadline = io->now_us(io->context) + UX_DEADLINE_US;
	for (i = 0; i < 5; i++) {
		err = ux_wait(io, r, deadline, 0);
		if (err) return err;
		r->phase = i + 1;
		io->out(io->context, ports[i], bytes[i]);
	}
	err = ux_wait(io, r, deadline, 0);
	if (!err) r->phase = UX_DONE;
	return err;
}

/* Production curve: fixed bytes for points 10/11/12, no arbitrary write API. */
static inline int ux_custom_write(struct ux_io *io, unsigned int selector,
                                  unsigned int value, struct ux_result *r)
{
	*r = (struct ux_result){ .phase = UX_IDLE };
	if (!((selector == 0xc3 && value == 0x15) ||
	      (selector == 0xc2 && value == 0x7c) ||
	      (selector == 0xc5 && value == 0x17) ||
	      (selector == 0xc4 && value == 0x70) ||
	      (selector == 0xc7 && value == 0x18) ||
	      (selector == 0xc6 && value == 0x38))) return -EINVAL;
	return ux_curve_write_index(io, selector, value, r);
}

/* The activation transition can move the final threshold and return
 * it to stock. Both adjacent stock speed targets must first equal 5000. */
static inline int ux_transition_write(struct ux_io *io, unsigned int value,
				     struct ux_result *r)
{
	*r = (struct ux_result){ .phase = UX_IDLE };
	if (value != 110 && value != 80) return -EINVAL;
	return ux_curve_write_index(io, 0x4b, value, r);
}
#endif
