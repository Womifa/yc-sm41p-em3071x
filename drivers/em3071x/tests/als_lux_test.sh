#!/bin/sh
set -eu

source_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
source_file=$source_dir/em3071x_combined.c
test_dir=$(mktemp -d)
trap 'rm -f -- "$test_dir/test.c" "$test_dir/test"; rmdir -- "$test_dir"' EXIT

{
	sed -n '/^enum em3071x_register {/,/^};/p' "$source_file"
	grep '^#define EM3071X_ALS_COUNTS_PER_100LUX' "$source_file"
	cat <<'EOF'
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

typedef unsigned char u8;
#define DIV_ROUND_CLOSEST(x, d) (((x) + (d) / 2) / (d))
#define sysfs_emit(buf, ...) sprintf(buf, __VA_ARGS__)

struct kobject { int unused; };
struct device { struct kobject kobj; int raw, error; };
struct device_attribute;
struct i2c_client { struct device dev; };
struct em3071x_data {
	struct i2c_client *client;
	int last_als_raw;
	bool als_last_valid;
};
static u8 als_low, als_high, fail_reg;
static int raw_notifications, lux_notifications, unexpected_notifications;

static void sysfs_notify(struct kobject *kobj, const char *dir, const char *attr)
{
	(void)kobj;
	if (dir)
		unexpected_notifications++;
	else if (!strcmp(attr, "als_raw"))
		raw_notifications++;
	else if (!strcmp(attr, "als_lux"))
		lux_notifications++;
	else
		unexpected_notifications++;
}

static int em3071x_read_reg(struct i2c_client *client, u8 reg, u8 *value)
{
	(void)client;
	if (reg == fail_reg)
		return -EIO;
	if (reg == EM3071X_REG_ALS_DATA_LOW)
		*value = als_low;
	else if (reg == EM3071X_REG_ALS_DATA_HIGH)
		*value = als_high;
	else
		return -EINVAL;
	return 0;
}

static int em3071x_get_raw(struct device *dev, bool proximity, int *value)
{
	if (proximity)
		return -EINVAL;
	*value = dev->raw;
	return dev->error;
}

EOF
	awk '
		/^static int em3071x_read_als_value\(/ { copying = 1 }
		/^static int em3071x_read_ps_value\(/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	awk '
		/^static int em3071x_report_als_locked\(/ { copying = 1 }
		/^static int em3071x_report_ps_locked\(/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	awk '
		/^static ssize_t als_lux_show\(/ { copying = 1 }
		/^static DEVICE_ATTR_RO\(als_lux\);/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	cat <<'EOF'

int main(void)
{
	static const struct { int raw; const char *expected; } cases[] = {
		{ 0, "0.00\n" }, { 1, "0.40\n" }, { 247, "100.00\n" },
		{ 4095, "1657.89\n" },
	};
	struct device dev = { 0 };
	struct i2c_client client = { 0 };
	struct em3071x_data data = { .client = &client };
	char buf[32];
	int raw;
	unsigned int i;

	als_low = 0;
	als_high = 0xf0;
	if (em3071x_read_als_value(&data, &raw) || raw != 0)
		return 1;
	als_low = 0xff;
	als_high = 0xff;
	if (em3071x_read_als_value(&data, &raw) || raw != 4095)
		return 1;
	als_low = 0xbc;
	als_high = 0xfa;
	if (em3071x_read_als_value(&data, &raw) || raw != 0xabc)
		return 1;
	fail_reg = EM3071X_REG_ALS_DATA_LOW;
	if (em3071x_read_als_value(&data, &raw) != -EIO)
		return 1;
	fail_reg = EM3071X_REG_ALS_DATA_HIGH;
	if (em3071x_read_als_value(&data, &raw) != -EIO)
		return 1;
	if (em3071x_report_als_locked(&data) != -EIO ||
	    data.als_last_valid || raw_notifications || lux_notifications)
		return 1;
	fail_reg = 0;
	if (em3071x_report_als_locked(&data) || !data.als_last_valid ||
	    data.last_als_raw != 0xabc || raw_notifications != 1 ||
	    lux_notifications != 1 || unexpected_notifications)
		return 1;
	if (em3071x_report_als_locked(&data) || raw_notifications != 2 ||
	    lux_notifications != 2 || unexpected_notifications)
		return 1;
	fail_reg = EM3071X_REG_ALS_DATA_LOW;
	if (em3071x_report_als_locked(&data) != -EIO ||
	    data.last_als_raw != 0xabc || raw_notifications != 2 ||
	    lux_notifications != 2 || unexpected_notifications)
		return 1;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		dev.raw = cases[i].raw;
		if (als_lux_show(&dev, NULL, buf) < 0 ||
		    strcmp(buf, cases[i].expected)) {
			fprintf(stderr, "Incorrect lux value at raw=%d\n",
				cases[i].raw);
			return 1;
		}
	}
	dev.error = -ENODATA;
	if (als_lux_show(&dev, NULL, buf) != -ENODATA)
		return 1;
	puts("ALS raw extraction, notifications and lux conversion checks passed.");
	return 0;
}
EOF
} > "$test_dir/test.c"

cc -std=c11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter \
	"$test_dir/test.c" -o "$test_dir/test"
"$test_dir/test"
