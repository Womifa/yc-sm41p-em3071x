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

EOF
	grep '^#define EM3071X_REG_' "$source_file"
	grep '^#define EM3071X_PS_OFFSET_SHIFT' "$source_file"
	grep '^static bool datasheet_init' "$source_file"
	cat <<'EOF'

struct i2c_client { int unused; };
struct em3071x_data {
	struct i2c_client *client;
	uint8_t ps_threshold_low;
	uint8_t ps_threshold_high;
	uint8_t ps_offset;
};

struct write {
	uint8_t reg;
	uint8_t value;
};

static struct write writes[16];
static int count;
static int fail_at;

static int em3071x_write_reg(struct i2c_client *client, uint8_t reg,
			     uint8_t value)
{
	(void)client;
	if (count >= (int)(sizeof(writes) / sizeof(writes[0])))
		return -EOVERFLOW;
	writes[count++] = (struct write){ reg, value };
	return count == fail_at ? -EIO : 0;
}

EOF
	awk '
		/^static int em3071x_configure_registers\(/ { copying = 1 }
		/^static int em3071x_read_als_index\(/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	cat <<'EOF'
static int check(bool profile, int failure, const struct write *expected,
		 int expected_count)
{
	struct i2c_client client = { 0 };
	struct em3071x_data data = {
		.client = &client,
		.ps_threshold_low = 0x40,
		.ps_threshold_high = 0x48,
		.ps_offset = 0,
	};
	int ret, limit, i;

	datasheet_init = profile;
	count = 0;
	fail_at = failure;
	ret = em3071x_configure_registers(&data);
	limit = failure ? failure : expected_count;
	if (ret != (failure ? -EIO : 0) || count != limit) {
		fprintf(stderr, "profile=%d failure=%d ret=%d writes=%d\n",
			profile, failure, ret, count);
		return 1;
	}
	for (i = 0; i < limit; i++) {
		if (writes[i].reg != expected[i].reg ||
		    writes[i].value != expected[i].value) {
			fprintf(stderr, "profile=%d failure=%d write=%d got=%02x:%02x\n",
				profile, failure, i, writes[i].reg, writes[i].value);
			return 1;
		}
	}
	return 0;
}

int main(void)
{
	static const struct write legacy[] = {
		{ 0x03, 0x40 }, { 0x04, 0x48 }, { 0x0f, 0x00 },
		{ 0x05, 0x00 }, { 0x06, 0xf0 }, { 0x07, 0xff },
	};
	static const struct write datasheet[] = {
		{ 0x01, 0x00 }, { 0x02, 0x00 }, { 0x0e, 0x00 },
		{ 0x03, 0x40 }, { 0x04, 0x48 }, { 0x0f, 0x00 },
		{ 0x05, 0x00 }, { 0x06, 0xf0 }, { 0x07, 0xff },
	};
	int i;

	if (!datasheet_init) {
		fprintf(stderr, "Datasheet initialization is not enabled by default\n");
		return 1;
	}
	if (check(false, 0, legacy, 6) || check(true, 0, datasheet, 9))
		return 1;
	for (i = 1; i <= 6; i++)
		if (check(false, i, legacy, 6))
			return 1;
	for (i = 1; i <= 9; i++)
		if (check(true, i, datasheet, 9))
			return 1;
	puts("Both initialization sequences and all write-failure paths passed.");
	return 0;
}
EOF
} > "$test_dir/test.c"

cc -std=c11 -O2 -Wall -Wextra -Werror "$test_dir/test.c" -o "$test_dir/test"
"$test_dir/test"
