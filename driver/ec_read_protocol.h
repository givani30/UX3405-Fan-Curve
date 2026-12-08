/* SPDX-License-Identifier: GPL-2.0-only */
/* Fixed read requests only. Shared with the fault-injection tests. */
#ifndef UX3405_EC_READ_PROTOCOL_H
#define UX3405_EC_READ_PROTOCOL_H

#define UX_DATA_PORT 0x257
#define UX_STATUS_PORT 0x258
#define UX_IBF 2
#define UX_OBF 1
#define UX_ORIGINAL_DEADLINE_US 5000
#define UX_DEADLINE_US 500000
#define UX_DIAGNOSTIC_US 500000

enum ux_phase { UX_IDLE, UX_RESET, UX_COMMAND, UX_HIGH, UX_LOW, UX_RESPONSE, UX_DONE };
struct ux_io {
	void *context;
	unsigned char (*in)(void *, unsigned short);
	void (*out)(void *, unsigned short, unsigned char);
	unsigned long long (*now_us)(void *);
	void (*pause)(void *);
};
struct ux_result {
	enum ux_phase phase;
	unsigned char status;
	unsigned char value;
};

static inline int ux_selector_allowed(unsigned int s)
{
	if ((s >= 0x40 && s <= 0x57) || (s >= 0xb0 && s <= 0xdf))
		return 1;
	switch (s) {
	case 0: case 1: case 2: case 3: case 4: case 5:
	case 0x10: case 0x14: case 0x15: case 0x16: case 0x1a: case 0x1b:
	case 0x1d: case 0x2d: case 0x2f:
	case 0x30: case 0x31: case 0x32: case 0x33:
	case 0x34: case 0x35: case 0x36:
		return 1;
	default:
		return 0;
	}
}

/* An unexpected pending output is an error, never drained speculatively. */
static inline int ux_wait(struct ux_io *io, struct ux_result *r,
			 unsigned long long deadline, int response)
{
	for (;;) {
		if (io->now_us(io->context) >= deadline)
			return -ETIMEDOUT;
		r->status = io->in(io->context, UX_STATUS_PORT);
		if (r->status == 0xff)
			return -ENODEV;
		if (!response && (r->status & UX_OBF))
			return -EBUSY;
		if (!(r->status & UX_IBF) && (!response || (r->status & UX_OBF)))
			return 0;
		io->pause(io->context);
	}
}

/* Kernel callers use sleepable polling and must leave IRQs enabled. */
static inline int ux_read_index_budget(struct ux_io *io, unsigned int selector,
			       struct ux_result *r, unsigned int budget_us)
{
	unsigned long long deadline;
	int err;
	*r = (struct ux_result){ .phase = UX_IDLE };
	if (!ux_selector_allowed(selector))
		return -EINVAL;
	deadline = io->now_us(io->context) + budget_us;
	err = ux_wait(io, r, deadline, 0);
	if (err)
		return err;
	r->phase = UX_RESET;
	io->out(io->context, UX_STATUS_PORT, 0xff);
	err = ux_wait(io, r, deadline, 0);
	if (err)
		return err;
	r->phase = UX_COMMAND;
	io->out(io->context, UX_STATUS_PORT, 0xcc);
	err = ux_wait(io, r, deadline, 0);
	if (err)
		return err;
	r->phase = UX_HIGH;
	io->out(io->context, UX_DATA_PORT, 0);
	err = ux_wait(io, r, deadline, 0);
	if (err)
		return err;
	r->phase = UX_LOW;
	io->out(io->context, UX_DATA_PORT, (unsigned char)selector);
	r->phase = UX_RESPONSE;
	err = ux_wait(io, r, deadline, 1);
	if (err)
		return err;
	/* The only data read is dominated by the same transaction's ready check. */
	r->value = io->in(io->context, UX_DATA_PORT);
	r->phase = UX_DONE;
	return 0;
}

static inline int ux_read_index(struct ux_io *io, unsigned int selector,
			       struct ux_result *r)
{
	return ux_read_index_budget(io, selector, r, UX_DEADLINE_US);
}

static inline int ux_read_latency(struct ux_io *io, struct ux_result *r)
{
	/* Fixed read: no user-selected address, scan, replay, or drain. */
	return ux_read_index_budget(io, 0xb0, r, UX_DIAGNOSTIC_US);
}
#endif
