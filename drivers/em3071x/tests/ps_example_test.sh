#!/bin/sh
set -eu

source_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
source_file=$source_dir/em3071x_combined.c
test_dir=$(mktemp -d)
trap 'rm -f -- "$test_dir/test.c" "$test_dir/test"; rmdir -- "$test_dir"' EXIT

{
	cat <<'EOF'
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
#define U8_MAX UINT8_MAX
#define clamp_val(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define dev_err(dev, ...) ((void)(dev))

EOF
	sed -n '/^enum em3071x_register {/,/^};/p' "$source_file"
	sed -n '/^enum em3071x_ps_led_drive {/,/^};/p' "$source_file"
	grep -E '^#define EM3071X_(PS_ENABLE|PS_CONFIG_MASK|PS_LED_SHIFT|PS_OFFSET_SHIFT|PS_OFFSET_MAX|DEFAULT_)' "$source_file"
	cat <<'EOF'

struct device { bool overrides; };
struct i2c_client { struct device dev; };
struct em3071x_data {
	struct i2c_client *client;
	unsigned int poll_ms;
	u8 ps_threshold_low, ps_threshold_high, ps_offset, ps_power;
};
static u32 override_power;
static u8 control;
static u8 ps_raw;
static u8 registers[256];

static bool device_property_present(struct device *dev, const char *name)
{
	return dev->overrides && strcmp(name, "poll_delay_ms");
}

static int device_property_read_u32(struct device *dev, const char *name,
				    u32 *value)
{
	(void)dev;
	if (!strcmp(name, "ps_threshold_low"))
		*value = 10;
	else if (!strcmp(name, "ps_threshold_high"))
		*value = 20;
	else if (!strcmp(name, "ps_offset"))
		*value = 3;
	else if (!strcmp(name, "ps_power"))
		*value = override_power;
	else
		return -EINVAL;
	return 0;
}

static int em3071x_read_reg(struct i2c_client *client, u8 reg, u8 *value)
{
	(void)client;
	if (reg == EM3071X_REG_CONTROL)
		*value = control;
	else if (reg == EM3071X_REG_PS_DATA)
		*value = ps_raw;
	else
		return -EINVAL;
	return 0;
}

static int em3071x_write_reg(struct i2c_client *client, u8 reg, u8 value)
{
	(void)client;
	if (reg == EM3071X_REG_CONTROL)
		control = value;
	else
		registers[reg] = value;
	return 0;
}

EOF
	awk '
		/^static int em3071x_update_ps\(/ { copying = 1 }
		/^static int em3071x_configure_registers\(/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	awk '
		/^static int em3071x_configure_registers\(/ { copying = 1 }
		/^static int em3071x_read_als_value\(/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	awk '
		/^static int em3071x_read_ps_value\(/ { copying = 1 }
		/^static int em3071x_report_als_locked\(/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	awk '
		/^static int em3071x_read_dt_u32\(/ { copying = 1 }
		/^static void em3071x_stop\(/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	cat <<'EOF'
static int check(bool overrides, u8 low, u8 high,
		 u8 offset, u8 power, u8 expected_control)
{
	struct i2c_client client = { .dev = { .overrides = overrides } };
	struct em3071x_data data = { .client = &client };

	if (em3071x_read_config(&data) ||
	    data.ps_threshold_low != low || data.ps_threshold_high != high ||
	    data.ps_offset != offset || data.ps_power != power) {
		fprintf(stderr, "Incorrect configuration: overrides=%d\n", overrides);
		return 1;
	}
	memset(registers, 0xff, sizeof(registers));
	if (em3071x_configure_registers(&data) ||
	    registers[EM3071X_REG_PS_LOW] != low ||
	    registers[EM3071X_REG_PS_HIGH] != high ||
	    registers[EM3071X_REG_PS_OFFSET] != offset * 2) {
		fprintf(stderr, "Incorrect PS register writes: overrides=%d\n", overrides);
		return 1;
	}
	control = 0x06;
	if (em3071x_update_ps(&data, true) || control != expected_control ||
	    em3071x_update_ps(&data, false) ||
	    control != (expected_control & ~EM3071X_PS_ENABLE)) {
		fprintf(stderr, "Incorrect PS control: overrides=%d\n", overrides);
		return 1;
	}
	return 0;
}

int main(void)
{
	struct i2c_client client = { 0 };
	struct em3071x_data data = { .client = &client };
	static const struct { u8 raw; int expected; } cases[] = {
		{ 64, 255 }, { 65, 190 }, { 71, 184 }, { 72, 0 },
	};
	int value, raw, original, power;
	unsigned int i;

	if (check(false, 64, 72, 0, 5, 0xae))
		return 1;
	for (i = 0; i <= 7; i++) {
		override_power = i;
		if (check(true, 10, 20, 3, i, 0x86 | (i << 3)))
			return 1;
	}
	override_power = 8;
	client.dev.overrides = true;
	if (em3071x_read_config(&data) != -EINVAL) {
		fprintf(stderr, "Out-of-range LED field accepted\n");
		return 1;
	}
	client.dev.overrides = false;
	if (em3071x_read_config(&data))
		return 1;
	for (power = 0; power <= 7; power++) {
		data.ps_power = power;
		for (original = 0; original <= 255; original++) {
			control = original;
			if (em3071x_update_ps(&data, true) ||
			    control != ((original & 0x07) | 0x80 | (power << 3))) {
				fprintf(stderr, "PS enable changed control incorrectly\n");
				return 1;
			}
			control = original;
			if (em3071x_update_ps(&data, false) ||
			    control != (original & ~0x80)) {
				fprintf(stderr, "PS disable changed control incorrectly\n");
				return 1;
			}
		}
	}
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		ps_raw = cases[i].raw;
		if (em3071x_read_ps_value(&data, &value, &raw) ||
		    raw != cases[i].raw || value != cases[i].expected) {
			fprintf(stderr, "Incorrect default PS mapping at raw=%u\n",
				cases[i].raw);
			return 1;
		}
	}
	puts("Defaults, LED fields and device-tree override checks passed.");
	return 0;
}
EOF
} > "$test_dir/test.c"

cc -std=c11 -O2 -Wall -Wextra -Werror "$test_dir/test.c" -o "$test_dir/test"
"$test_dir/test"
