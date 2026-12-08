/* Run offline: make test */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "ec_curve_protocol.h"

struct fake {
	unsigned int writes, data_reads, status_reads, stalls;
	unsigned char sent[5], value;
	unsigned short ports[5];
	unsigned long long time;
	unsigned int budget_us, slow_us;
	int slow_after;
	int stuck_after, pending_after, absent_after, response_never, write_mode;
};

static unsigned char fake_in(void *context, unsigned short port)
{
	struct fake *f = context;
	if (port == UX_DATA_PORT) { f->data_reads++; return f->value; }
	assert(port == UX_STATUS_PORT);
	f->status_reads++;
	if ((int)f->writes == f->slow_after && f->time < f->slow_us) return UX_IBF;
	if ((int)f->writes == f->absent_after) return 0xff;
	if ((int)f->writes == f->pending_after) return UX_OBF;
	if ((int)f->writes == f->stuck_after) return UX_IBF;
	if (f->writes == 4 && !f->response_never && !f->write_mode) return UX_OBF;
	return 0;
}
static void fake_out(void *context, unsigned short port, unsigned char value)
{
	struct fake *f = context;
	assert(f->writes < 5);
	f->ports[f->writes] = port;
	f->sent[f->writes++] = value;
}
static unsigned long long fake_now(void *context) { return ((struct fake *)context)->time; }
static void fake_pause(void *context)
{
	struct fake *f = context;
	f->time += 10;
	f->stalls++;
	assert(f->stalls <= f->budget_us / 10);
}
static struct fake fresh(void)
{
	return (struct fake){ .stuck_after = -1, .pending_after = -1,
		.absent_after = -1, .slow_after = -1,
		.budget_us = UX_DEADLINE_US, .value = 0xd6 };
}
static int run_latency(struct fake *f, struct ux_result *r)
{
	struct ux_io io = { f, fake_in, fake_out, fake_now, fake_pause };
	f->budget_us = UX_DIAGNOSTIC_US;
	return ux_read_latency(&io, r);
}
static int run(struct fake *f, unsigned int selector, struct ux_result *r)
{
	struct ux_io io = { f, fake_in, fake_out, fake_now, fake_pause };
	return ux_read_index(&io, selector, r);
}
static int run_original_budget(struct fake *f, unsigned int selector, struct ux_result *r)
{
	struct ux_io io = { f, fake_in, fake_out, fake_now, fake_pause };
	return ux_read_index_budget(&io, selector, r, UX_ORIGINAL_DEADLINE_US);
}
static int run_write(struct fake *f, unsigned int selector, unsigned int value, struct ux_result *r)
{
	struct ux_io io = { f, fake_in, fake_out, fake_now, fake_pause };
	f->write_mode = 1;
	return ux_custom_write(&io, selector, value, r);
}
static int run_transition(struct fake *f, unsigned int value, struct ux_result *r)
{
	struct ux_io io = { f, fake_in, fake_out, fake_now, fake_pause };
	f->write_mode = 1;
	return ux_transition_write(&io, value, r);
}
int main(void)
{
	struct ux_result r;
	struct fake f;
	unsigned int selector, v;
	int n;
	/* Reproduce the rejected 77 state and its expected next falling sample.
	 * Bounds follow actual step-11 hysteresis, not the last rising threshold. */
	assert(ux_transition_sample_allowed(77));
	assert(ux_transition_sample_allowed(76));
	for (v = 0; v <= 0xffff; v++)
		assert(!!ux_transition_sample_allowed(v) == (v > 75 - 3 && v < 110 - 4));
	/* Every possible response byte, including an opcode echo, needs readiness. */
	for (v = 0; v < 256; v++) {
		f = fresh(); f.value = v;
		assert(run(&f, 0xb0, &r) == 0);
		assert(r.phase == UX_DONE && r.value == v && f.data_reads == 1);
		assert(f.writes == 4);
		assert(!memcmp(f.sent, (unsigned char[]){0xff, 0xcc, 0, 0xb0}, 4));
		assert(f.ports[0] == UX_STATUS_PORT && f.ports[1] == UX_STATUS_PORT);
		assert(f.ports[2] == UX_DATA_PORT && f.ports[3] == UX_DATA_PORT);
	}
	/* Stuck input at every boundary: no data reads or extra request bytes. */
	for (n = 0; n <= 4; n++) {
		f = fresh(); f.stuck_after = n;
		assert(run(&f, 0xb0, &r) == -ETIMEDOUT);
		assert(f.writes == (unsigned int)n && f.data_reads == 0);
		assert(f.time == UX_DEADLINE_US);
	}
	for (n = 0; n < 4; n++) {
		f = fresh(); f.pending_after = n;
		assert(run(&f, 0xb0, &r) == -EBUSY);
		assert(f.writes == (unsigned int)n && f.data_reads == 0);
	}
	for (n = 0; n <= 4; n++) {
		f = fresh(); f.absent_after = n;
		assert(run(&f, 0xb0, &r) == -ENODEV);
		assert(f.writes == (unsigned int)n && f.data_reads == 0);
	}
	f = fresh(); f.response_never = 1;
	assert(run(&f, 0xb0, &r) == -ETIMEDOUT);
	assert(f.data_reads == 0 && f.writes == 4);
	/* No unallowlisted selector can produce any port access. */
	for (selector = 0; selector <= 0xffff; selector++) {
		f = fresh();
		if (ux_selector_allowed(selector)) assert(run(&f, selector, &r) == 0);
		else {
			assert(run(&f, selector, &r) == -EINVAL);
			assert(f.writes == 0 && f.status_reads == 0 && f.data_reads == 0);
		}
	}
	f = fresh(); assert(run(&f, 0x100b0, &r) == -EINVAL);
	assert(f.writes == 0 && f.status_reads == 0);
	for (n = 0; n <= 5; n++) {
		f = fresh(); f.slow_after = n; f.slow_us = 8000;
		assert(run_write(&f, 0xc7, 0x18, &r) == 0);
		assert(f.time == 8000 && f.writes == 5 && !f.data_reads);
		assert(!memcmp(f.sent, (unsigned char[]){0xff, 0xcd, 0, 0xc7, 0x18}, 5));
		f = fresh(); f.stuck_after = n;
		assert(run_write(&f, 0xc7, 0x18, &r) == -ETIMEDOUT);
		assert(f.writes == (unsigned int)n && !f.data_reads);
		f = fresh(); f.pending_after = n;
		assert(run_write(&f, 0xc7, 0x18, &r) == -EBUSY);
		assert(f.writes == (unsigned int)n && !f.data_reads);
	}
	/* A late response must complete the SAME request, with no byte replay.
	 * Reproduce the old 5 ms failure at every boundary as a control. */
	for (n = 0; n <= 4; n++) {
		f = fresh(); f.slow_after = n; f.slow_us = 8000;
		assert(run_original_budget(&f, 0xb0, &r) == -ETIMEDOUT);
		assert(!f.data_reads && f.writes == (unsigned int)n);
		f = fresh(); f.slow_after = n; f.slow_us = 8000;
		assert(run(&f, 0xb0, &r) == 0);
		assert(f.time == 8000 && f.writes == 4 && f.data_reads == 1);
		f = fresh(); f.slow_after = n; f.slow_us = 8000;
		assert(run_latency(&f, &r) == 0);
		assert(f.time == 8000 && f.writes == 4 && f.data_reads == 1);
		assert(!memcmp(f.sent, (unsigned char[]){0xff, 0xcc, 0, 0xb0}, 4));
	}
	for (n = 0; n <= 4; n++) {
		f = fresh(); f.stuck_after = n;
		assert(run_latency(&f, &r) == -ETIMEDOUT);
		assert(f.time == UX_DIAGNOSTIC_US && !f.data_reads && f.writes == (unsigned int)n);
		f = fresh(); f.pending_after = n;
		if (n < 4) {
			assert(run_latency(&f, &r) == -EBUSY);
			assert(!f.data_reads && f.writes == (unsigned int)n);
		}
	}
	f = fresh(); f.response_never = 1;
	assert(run_latency(&f, &r) == -ETIMEDOUT);
	assert(!f.data_reads && f.writes == 4 && f.time == UX_DIAGNOSTIC_US);
	for (v = 0; v <= 0xffff; v++) {
		f = fresh();
		if (v == 80 || v == 110) {
			assert(run_transition(&f, v, &r) == 0);
			assert(f.writes == 5 && !f.data_reads && r.phase == UX_DONE);
			assert(!memcmp(f.sent, (unsigned char[]){0xff, 0xcd, 0, 0x4b, v}, 5));
		} else {
			assert(run_transition(&f, v, &r) == -EINVAL);
			assert(!f.writes && !f.status_reads && !f.data_reads);
		}
	}
	for (n = 0; n <= 5; n++) {
		f = fresh(); f.stuck_after = n;
		assert(run_transition(&f, 110, &r) == -ETIMEDOUT);
		assert(f.writes == (unsigned int)n && !f.data_reads);
		f = fresh(); f.pending_after = n;
		assert(run_transition(&f, 80, &r) == -EBUSY);
		assert(f.writes == (unsigned int)n && !f.data_reads);
	}
	/* Exhaust the production write allowlist, including rejection with no I/O. */
	for (v = 0; v < 65536; v++) {
		unsigned int selector = v >> 8, value = v & 255;
		int admitted = (selector == 0xc3 && value == 0x15) ||
			(selector == 0xc2 && value == 0x7c) ||
			(selector == 0xc5 && value == 0x17) ||
			(selector == 0xc4 && value == 0x70) ||
			(selector == 0xc7 && value == 0x18) ||
			(selector == 0xc6 && value == 0x38);
		struct ux_io custom_io;
		f = fresh();
		f.write_mode = 1;
		custom_io = (struct ux_io){&f, fake_in, fake_out, fake_now, fake_pause};
		assert(ux_custom_write(&custom_io, selector, value, &r) == (admitted ? 0 : -EINVAL));
		assert(f.writes == (admitted ? 5u : 0u));
		if (!admitted) assert(!f.status_reads);
	}
	puts("PASS: all response bytes, read/write busy/stale/timeout faults, 65536 read selectors and 65536 write pairs; no hardware accessed");
	return 0;
}
