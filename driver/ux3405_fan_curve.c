// SPDX-License-Identifier: GPL-2.0-only
/* Automatic performance curve with a renewable lease and stock restoration. */
#include <linux/acpi.h>
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/slab.h>
#include <linux/suspend.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include "ec_curve_protocol.h"
#include "ec_curve_config.h"

#define AML_MUTEX "\\_SB.PC00.LPCB.EC0.MU4T"
#define FANL_METHOD "\\_SB.ATKD.FANL"
#define LEASE_SECONDS 180
static struct ux_curve configured = {
	.temperatures = {UX_STOCK_TEMPERATURES}, .rpm = {UX_DEFAULT_RPMS},
};
static unsigned int temperature_count = UX_POINTS, rpm_count = UX_POINTS;
module_param_array_named(temperatures, configured.temperatures, uint, &temperature_count, 0444);
module_param_array_named(rpm, configured.rpm, uint, &rpm_count, 0444);
MODULE_PARM_DESC(temperatures, "12 increasing firmware-sensor thresholds, 30..80 C");
MODULE_PARM_DESC(rpm, "12 nondecreasing targets, 1750..6200 RPM; final target >=5000");
static DEFINE_MUTEX(state_lock);
static bool opened, active, attempted, restored, superseded;
static bool transition_requested, transition_pending, transition_used;
static int last_error;
static int transport_error, failed_selector = -1, failed_phase = -1, failed_status = -1;
static unsigned int rpm, peak_rpm, sensor, step, pwm, target;
static unsigned int observations, step_changes, previous_step;
static unsigned long deadline;
static unsigned long transition_deadline;
static const char *phase = "ready";
static const char *refusal_reason = "none";
static int mismatch_selector = -1;
static unsigned int mismatch_expected, mismatch_actual, mismatch_sensor, mismatch_step;
static const char *mismatch_phase = "none";
static bool snapshot_valid;
static unsigned int snapshot_context[4], snapshot_thresholds[12];
static unsigned int snapshot_hysteresis[12], snapshot_targets[24];
static void tick(struct work_struct *work);
static DECLARE_DELAYED_WORK(lease_work, tick);

/* Hash-checked .309 firmware defaults, independently matched by performance.json. */
static const unsigned char stock_thresholds[24] = {
	UX_STOCK_TEMPERATURES,
	1,3,4,4,4,4,4,4,3,3,3,4,
};
static const unsigned short stock_targets[24] = {
	UX_STOCK_RPMS,
	2200,2500,2800,3100,3600,4100,4700,5000,5100,5200,5300,5400,
};

static unsigned char port_in(void *ctx, unsigned short port) { return inb(port); }
static void port_out(void *ctx, unsigned short port, unsigned char value) { outb(value, port); }
static unsigned long long now_us(void *ctx) { return ktime_to_us(ktime_get()); }
static void poll_pause(void *ctx) { usleep_range(50, 100); }
static struct ux_io io = { NULL, port_in, port_out, now_us, poll_pause };

/* Keep the first mismatch intact while restoration reads overwrite live state. */
static int expect_value(unsigned int selector, unsigned int actual, unsigned int expected)
{
	if (actual == expected) return 0;
	if (mismatch_selector < 0) {
		mismatch_selector = selector;
		mismatch_actual = actual;
		mismatch_expected = expected;
		mismatch_sensor = sensor;
		mismatch_step = step;
		mismatch_phase = phase;
	}
	return -ESTALE;
}

static int get_byte(unsigned int selector, unsigned int *value)
{
	struct ux_result r;
	int err;
	err = ux_read_index(&io, selector, &r);
	if (err) {
		if (!transport_error) {
			transport_error = err;
			failed_selector = selector;
			failed_phase = r.phase;
			failed_status = r.status;
		}
		pr_err("ux3405_fan_curve: read %02x phase %u status %02x error %d\n",
		       selector, r.phase, r.status, err);
		return err;
	}
	*value = r.value;
	return 0;
}
static int get_word(unsigned int selector, unsigned int *value)
{
	unsigned int lo, hi;
	int err = get_byte(selector, &lo);
	if (!err) err = get_byte(selector + 1, &hi);
	if (!err) *value = lo | hi << 8;
	return err;
}
static int write_transition_threshold(unsigned int value)
{
	struct ux_result r;
	unsigned int actual;
	int err;
	err = ux_transition_write(&io, value, &r);
	if (!err) err = get_byte(0x4b, &actual);
	if (!err && actual != value) err = -EIO;
	return err;
}

static int check_context(void);
static int check_table(bool stock, bool diagnose);
/* MU4T held. The planner constrains addresses and orders intermediate writes. */
static int apply_curve(void)
{
	struct ux_curve_op ops[UX_PLAN_MAX];
	struct ux_result r;
	unsigned int actual;
	int i, count, err = 0;
	count = ux_curve_plan(&configured, transition_pending, ops);
	if (count < 0) return count;
	attempted = true;
	for (i = 0; !err && i < count; i++) {
		err = check_context();
		if (!err) err = ux_curve_write_index(&io, ops[i].selector, ops[i].value, &r);
		if (!err) err = get_byte(ops[i].selector, &actual);
		if (!err) err = expect_value(ops[i].selector, actual, ops[i].value);
		if (!err && ops[i].word_selector) {
			err = get_word(ops[i].word_selector, &actual);
			if (!err) err = expect_value(ops[i].word_selector, actual, ops[i].word_value);
		}
	}
	if (!err) err = check_table(false, true);
	return err;
}
static int aml_lock(void)
{
	return ACPI_SUCCESS(acpi_acquire_mutex(NULL, AML_MUTEX, 1000)) ? 0 : -EBUSY;
}
static void aml_unlock(void) { acpi_release_mutex(NULL, AML_MUTEX); }

/* Must be called with state_lock held, and without holding MU4T. */
static int reload_performance(void)
{
	union acpi_object argument = { .integer = { .type = ACPI_TYPE_INTEGER, .value = 2 } };
	struct acpi_object_list arguments = { .count = 1, .pointer = &argument };
	unsigned long completion_deadline;
	int err;
	acpi_status status = acpi_evaluate_object(NULL, FANL_METHOD, &arguments, NULL);
	if (ACPI_FAILURE(status)) return -EIO;
	/* Any point can now differ. Wait for the complete stock table, without
	 * recording expected asynchronous mismatches as historical failures.
	 * A transport/context error ends the wait; no transaction is replayed. */
	completion_deadline = jiffies + 3 * HZ;
	do {
		msleep(50);
		err = aml_lock();
		if (err) return err;
		err = check_table(true, false);
		aml_unlock();
		if (!err) return 0;
		if (err != -EAGAIN) return err;
	} while (time_before(jiffies, completion_deadline));
	/* Capture the final actual mismatch, not a transient during profile reload. */
	err = aml_lock();
	if (err) return err;
	err = check_table(true, true);
	aml_unlock();
	return err;
}

static int check_context(void)
{
	unsigned int value;
	int err = get_byte(0x14, &value);
	if (!err) err = expect_value(0x14, value, 4);
	if (!err) err = get_byte(0x30, &value);
	if (!err) err = expect_value(0x30, value, 0x85);
	if (!err) err = get_byte(0x31, &value);
	if (!err) err = expect_value(0x31, value, 0x80);
	if (!err) err = get_byte(0x2f, &value);
	if (!err) err = expect_value(0x2f, value, 2);
	return err;
}

static int check_table(bool stock, bool diagnose)
{
	unsigned int value, expected, i;
	int err = check_context();
	for (i = 0; !err && i < ARRAY_SIZE(stock_thresholds); i++) {
		expected = !stock && i < UX_POINTS ? configured.temperatures[i] : stock_thresholds[i];
		err = get_byte(0x40 + i, &value);
		if (!err && value != expected)
			err = diagnose ? expect_value(0x40 + i, value, expected) : -EAGAIN;
	}
	for (i = 0; !err && i < ARRAY_SIZE(stock_targets); i++) {
		expected = !stock && i < UX_POINTS ? configured.rpm[i] : stock_targets[i];
		err = get_word(0xb0 + i * 2, &value);
		if (!err && value != expected)
			err = diagnose ? expect_value(0xb0 + i * 2, value, expected) : -EAGAIN;
	}
	if (!err) err = check_context();
	return err;
}
static int check_stock(void) { return check_table(true, true); }

static int sample(void)
{
	int err = get_word(0x35, &rpm);
	if (!err) err = get_byte(0x33, &sensor);
	if (!err) err = get_byte(0x32, &step);
	if (!err) err = get_byte(0x34, &pwm);
	if (!err) err = get_word(0xc6, &target);
	if (!err) {
		if (observations && step != previous_step) step_changes++;
		previous_step = step;
		observations++;
		peak_rpm = max(peak_rpm, rpm);
	}
	return err;
}

/* Read-only snapshot for collecting profile baselines; never starts a curve. */
static int capture_profile(void)
{
	static const unsigned int context_selectors[] = {0x14, 0x30, 0x31, 0x2f};
	unsigned int before[ARRAY_SIZE(context_selectors)], after, i;
	int err = 0;
	snapshot_valid = false;
	if (attempted || active) return -EBUSY;
	err = aml_lock();
	if (err) return err;
	for (i = 0; !err && i < ARRAY_SIZE(context_selectors); i++)
		err = get_byte(context_selectors[i], &before[i]);
	for (i = 0; !err && i < ARRAY_SIZE(snapshot_thresholds); i++)
		err = get_byte(0x40 + i, &snapshot_thresholds[i]);
	for (i = 0; !err && i < ARRAY_SIZE(snapshot_hysteresis); i++)
		err = get_byte(0x4c + i, &snapshot_hysteresis[i]);
	for (i = 0; !err && i < ARRAY_SIZE(snapshot_targets); i++)
		err = get_word(0xb0 + i * 2, &snapshot_targets[i]);
	if (!err) err = sample();
	for (i = 0; !err && i < ARRAY_SIZE(context_selectors); i++) {
		err = get_byte(context_selectors[i], &after);
		if (!err && before[i] != after) err = -EAGAIN;
	}
	aml_unlock();
	if (!err) {
		memcpy(snapshot_context, before, sizeof(snapshot_context));
		snapshot_valid = true;
	}
	return err;
}

/* Return-to-stock is an explicit firmware profile reload, not partial-byte writes. */
static int restore(void)
{
	unsigned int policy;
	int err;
	active = false;
	if (!attempted) return 0;
	if (restored || superseded) return 0;
	phase = "restoring";
	err = aml_lock();
	if (!err) {
		err = get_byte(0x14, &policy);
		aml_unlock();
		if (!err && policy != 4) {
			/* A user profile change supersedes the lease. Do not force performance. */
			superseded = true;
			phase = "profile_changed";
			return 0;
		}
	}
	if (!err) err = reload_performance();
	if (!err) err = aml_lock();
	if (!err) {
		err = check_stock();
		if (!err) err = sample();
		aml_unlock();
	}
	if (!err) {
		restored = true;
		transition_pending = false;
		phase = "restored";
		pr_info("ux3405_fan_curve: stock performance thresholds and both exposed target rows verified\n");
	} else {
		last_error = err;
		phase = "restore_failed";
		pr_err("ux3405_fan_curve: restoration not verified (%d); select another normal profile then performance\n", err);
	}
	return err;
}

static int check_start_step(unsigned int *current_step)
{
	int err = get_byte(0x32, current_step);
	if (!err) step = *current_step;
	if (!err && (*current_step > 12 || (*current_step == 12 && !transition_requested))) {
		pr_info("ux3405_fan_curve: refusing start at fan step %u; need a step below 12 for a real transition\n",
			*current_step);
		err = -EAGAIN;
	}
	return err;
}

static int start(bool transition)
{
	unsigned int initial_step;
	int err;
	if (!active && (restored || superseded) && !last_error) {
		attempted = restored = superseded = false;
		transition_pending = transition_used = false;
		observations = step_changes = peak_rpm = 0;
	}
	if (attempted) return -EALREADY;
	transition_requested = transition;
	phase = "checking";
	err = aml_lock();
	if (!err) {
		/* The actual step is the useful readiness signal; an absolute
		 * temperature cutoff does not account for this machine's idle heat. */
		if (!err) err = check_start_step(&initial_step);
		/* Avoid the multi-register stock scan when the top step already
		 * prevents automatic target activation. */
		if (!err) err = check_stock();
		aml_unlock();
	}
	if (err) { phase = "precondition_failed"; return err; }
	/* The runner already selected performance and the full stock baseline
	 * matched. Do not queue another table reload immediately before patching. */
	err = aml_lock();
	if (!err) {
		err = check_context();
		if (!err) err = check_start_step(&initial_step);
		if (!err && initial_step == 12) {
			/* Capture the original step before the threshold can change it. */
			err = sample();
			/* Use falling hysteresis, not the final rising threshold.
			 * Step 12 at sensor 77 is a valid stock state. */
			if (!err && (step != 12 || !ux_transition_sample_allowed(sensor))) {
				refusal_reason = step != 12 ? "step_changed_during_precheck" : "transition_sensor_out_of_range";
				phase = "precondition_failed";
				err = -EAGAIN;
			}
			if (!err) {
				attempted = true;
				transition_used = transition_pending = true;
				err = write_transition_threshold(110);
				transition_deadline = jiffies + 20 * HZ;
			}
		} else if (!err) {
			attempted = true;
			err = apply_curve();
		}
		if (!err) err = sample();
		aml_unlock();
	}
	if (err) {
		last_error = err;
		if (attempted) restore();
		return err;
	}
	active = true;
	deadline = jiffies + LEASE_SECONDS * HZ;
	phase = transition_pending ? "waiting_for_step_11" : "active";
	schedule_delayed_work(&lease_work, msecs_to_jiffies(500));
	return 0;
}

static void tick(struct work_struct *work)
{
	int err;
	unsigned int threshold;
	unsigned int policy;
	mutex_lock(&state_lock);
	if (!active) goto out;
	if (time_after_eq(jiffies, deadline)) { restore(); goto out; }
	err = aml_lock();
	if (!err) {
		err = get_byte(0x14, &policy);
		if (!err && policy != 4) {
			active = false;
			superseded = true;
			phase = "profile_changed";
			aml_unlock();
			goto out;
		}
		if (!err) err = check_context();
		if (!err) err = sample();
		if (!err && transition_pending) {
			err = get_byte(0x4b, &threshold);
			if (!err) err = expect_value(0x4b, threshold, 110);
			if (!err) err = expect_value(0xc6, target, 5000);
			if (!err && time_after_eq(jiffies, transition_deadline)) err = -ETIMEDOUT;
			if (!err && (!ux_transition_sample_allowed(sensor) || step < 11 || step > 12)) err = -EAGAIN;
			if (!err && step == 11) {
				err = apply_curve();
				if (!err) {
					transition_pending = false;
					phase = "active";
				}
			}
		} else if (!err) {
			err = expect_value(0xc6, target, configured.rpm[UX_POINTS - 1]);
			/* Periodic full verification detects any point or firmware reload,
			 * without scanning all 72 table bytes twice each second. */
			if (!err && observations % 10 == 0) err = check_table(false, true);
		}
		aml_unlock();
	}
	if (err) { last_error = err; restore(); goto out; }
	schedule_delayed_work(&lease_work, msecs_to_jiffies(500));
out:
	mutex_unlock(&state_lock);
}

struct status_file { char buffer[3072]; size_t length; };
static int curve_open(struct inode *inode, struct file *file)
{
	struct status_file *f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f) return -ENOMEM;
	mutex_lock(&state_lock);
	if (opened) { mutex_unlock(&state_lock); kfree(f); return -EBUSY; }
	opened = true;
	file->private_data = f;
	mutex_unlock(&state_lock);
	return 0;
}
static ssize_t curve_read(struct file *file, char __user *buffer, size_t size, loff_t *position)
{
	struct status_file *f = file->private_data;
	if (!*position) {
		mutex_lock(&state_lock);
		f->length = scnprintf(f->buffer, sizeof(f->buffer),
			"{\"phase\":\"%s\",\"active\":%s,\"restored\":%s,\"superseded\":%s,"
			"\"attempted\":%s,\"transport_error\":%d,"
			"\"transition_requested\":%s,\"transition_used\":%s,\"transition_pending\":%s,"
			"\"refusal_reason\":\"%s\",\"transition_sensor_min\":%u,\"transition_sensor_max\":%u,"
			"\"check_failure\":{\"selector\":%d,\"expected\":%u,\"actual\":%u,"
			"\"phase\":\"%s\",\"sensor\":%u,\"step\":%u},"
			"\"failed_selector\":%d,\"failed_phase\":%d,\"failed_status\":%d,"
			"\"error\":%d,\"seconds_left\":%lu,\"speed\":%u,\"peak_speed\":%u,"
			"\"sensor\":%u,\"step\":%u,\"pwm\":%u,\"table_target\":%u,"
			"\"observations\":%u,\"step_changes\":%u,",
			phase, active ? "true" : "false", restored ? "true" : "false",
			superseded ? "true" : "false", attempted ? "true" : "false",
			transport_error, transition_requested ? "true" : "false",
			transition_used ? "true" : "false", transition_pending ? "true" : "false",
			refusal_reason, UX_TRANSITION_SENSOR_MIN, UX_TRANSITION_SENSOR_MAX,
			mismatch_selector, mismatch_expected, mismatch_actual, mismatch_phase, mismatch_sensor, mismatch_step,
			failed_selector, failed_phase, failed_status, last_error,
			active && time_before(jiffies, deadline) ? (deadline - jiffies) / HZ : 0,
			rpm, peak_rpm, sensor, step, pwm, target, observations, step_changes);
		if (snapshot_valid) {
			unsigned int i;
			f->length += scnprintf(f->buffer + f->length, sizeof(f->buffer) - f->length,
				"\"profile_snapshot\":true,\"context\":[%u,%u,%u,%u],\"thresholds\":[",
				snapshot_context[0], snapshot_context[1], snapshot_context[2], snapshot_context[3]);
			for (i = 0; i < ARRAY_SIZE(snapshot_thresholds); i++)
				f->length += scnprintf(f->buffer + f->length, sizeof(f->buffer) - f->length,
					"%s%u", i ? "," : "", snapshot_thresholds[i]);
			f->length += scnprintf(f->buffer + f->length, sizeof(f->buffer) - f->length,
				"],\"hysteresis\":[");
			for (i = 0; i < ARRAY_SIZE(snapshot_hysteresis); i++)
				f->length += scnprintf(f->buffer + f->length, sizeof(f->buffer) - f->length,
					"%s%u", i ? "," : "", snapshot_hysteresis[i]);
			f->length += scnprintf(f->buffer + f->length, sizeof(f->buffer) - f->length,
				"],\"targets\":[");
			for (i = 0; i < ARRAY_SIZE(snapshot_targets); i++)
				f->length += scnprintf(f->buffer + f->length, sizeof(f->buffer) - f->length,
					"%s%u", i ? "," : "", snapshot_targets[i]);
			f->length += scnprintf(f->buffer + f->length, sizeof(f->buffer) - f->length,
				"]}\n");
		} else {
			f->length += scnprintf(f->buffer + f->length, sizeof(f->buffer) - f->length,
				"\"profile_snapshot\":false}\n");
		}
		mutex_unlock(&state_lock);
	}
	return simple_read_from_buffer(buffer, size, position, f->buffer, f->length);
}
static ssize_t curve_write(struct file *file, const char __user *buffer, size_t size, loff_t *position)
{
	char command[6] = {0};
	int err;
	if (size != 5 || copy_from_user(command, buffer, size)) return -EINVAL;
	mutex_lock(&state_lock);
	if (!memcmp(command, "start", 5)) err = start(false);
	else if (!memcmp(command, "shift", 5)) err = start(true);
	else if (!memcmp(command, "stop!", 5)) err = restore();
	else if (!memcmp(command, "renew", 5)) {
		/* Suspend/profile completion can race a userspace heartbeat. */
		err = (active || ((restored || superseded) && !last_error)) ? 0 : -EINVAL;
		if (active && !err) deadline = jiffies + LEASE_SECONDS * HZ;
	}
	else if (!memcmp(command, "probe", 5)) err = capture_profile();
	else err = -EINVAL;
	if (err) last_error = err;
	mutex_unlock(&state_lock);
	return err ? err : size;
}
static int curve_release(struct inode *inode, struct file *file)
{
	cancel_delayed_work_sync(&lease_work);
	mutex_lock(&state_lock);
	if (attempted && !restored && !superseded) restore();
	opened = false;
	mutex_unlock(&state_lock);
	kfree(file->private_data);
	return 0;
}
static const struct file_operations curve_fops = {
	.owner = THIS_MODULE, .open = curve_open, .read = curve_read,
	.write = curve_write, .release = curve_release, .llseek = default_llseek,
};
static struct miscdevice curve_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "ux3405-fan-curve",
	.fops = &curve_fops, .mode = 0600,
};
static int pm_event(struct notifier_block *nb, unsigned long event, void *unused)
{
	int err = 0;
	if (event != PM_SUSPEND_PREPARE && event != PM_HIBERNATION_PREPARE) return NOTIFY_DONE;
	cancel_delayed_work_sync(&lease_work);
	mutex_lock(&state_lock);
	if (attempted && !restored && !superseded) err = restore();
	mutex_unlock(&state_lock);
	return err ? NOTIFY_BAD : NOTIFY_OK;
}
static struct notifier_block pm_notifier = { .notifier_call = pm_event };
static int __init curve_init(void)
{
	const char *product = dmi_get_system_info(DMI_PRODUCT_NAME);
	const char *bios = dmi_get_system_info(DMI_BIOS_VERSION);
	acpi_handle handle;
	int err;
	if (temperature_count != UX_POINTS || rpm_count != UX_POINTS || !ux_curve_valid(&configured))
		return -EINVAL;
	if (!product || strcmp(product, "ASUS Zenbook 14 UX3405MA_UX3405MA") ||
	    !bios || strcmp(bios, "UX3405MA.309")) return -ENODEV;
	if (ACPI_FAILURE(acpi_get_handle(NULL, AML_MUTEX, &handle)) ||
	    ACPI_FAILURE(acpi_get_handle(NULL, FANL_METHOD, &handle))) return -ENODEV;
	if (!request_region(UX_DATA_PORT, 2, "ux3405_fan_curve")) return -EBUSY;
	err = register_pm_notifier(&pm_notifier);
	if (err) goto region;
	err = misc_register(&curve_device);
	if (err) { unregister_pm_notifier(&pm_notifier); goto region; }
	pr_info("ux3405_fan_curve: ready; EC reads require explicit probe or curve command\n");
	return 0;
region:
	release_region(UX_DATA_PORT, 2);
	return err;
}
static void __exit curve_exit(void)
{
	misc_deregister(&curve_device);
	unregister_pm_notifier(&pm_notifier);
	cancel_delayed_work_sync(&lease_work);
	mutex_lock(&state_lock);
	if (attempted && !restored && !superseded) restore();
	mutex_unlock(&state_lock);
	release_region(UX_DATA_PORT, 2);
}
module_init(curve_init);
module_exit(curve_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("UX3405MA.309 configurable performance curve with renewable restoration lease");
MODULE_VERSION("0.3.0");
