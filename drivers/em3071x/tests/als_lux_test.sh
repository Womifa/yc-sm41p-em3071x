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
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#define DIV_ROUND_CLOSEST(x, d) (((x) + (d) / 2) / (d))
#define sysfs_emit(buf, ...) sprintf(buf, __VA_ARGS__)

struct device { int raw, error; };
struct device_attribute;

static int em3071x_get_raw(struct device *dev, bool proximity, int *value)
{
	if (proximity)
		return -EINVAL;
	*value = dev->raw;
	return dev->error;
}

EOF
	grep -E '^#define EM3071X_ALS_COUNTS_PER_100LUX' "$source_file"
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
	char buf[32];
	unsigned int i;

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
	puts("ALS lux conversion checks passed.");
	return 0;
}
EOF
} > "$test_dir/test.c"

cc -std=c11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter \
	"$test_dir/test.c" -o "$test_dir/test"
"$test_dir/test"
