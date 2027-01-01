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

struct em3071x_data {
	int control_lock, lock, als_work, ps_work;
	bool suspended, als_enabled, ps_enabled;
};
struct device { struct em3071x_data *data; };
static int fail_ps, fail_als, als_notifications, als_reads, ps_reads, scheduled;

#define dev_get_drvdata(dev) ((dev)->data)
#define mutex_lock(lock) ((void)(lock))
#define mutex_unlock(lock) ((void)(lock))
#define dev_err(dev, ...) ((void)(dev))

static int em3071x_update_als(struct em3071x_data *data, bool enabled)
{
	(void)data;
	(void)enabled;
	return 0;
}

static int em3071x_update_ps(struct em3071x_data *data, bool enabled)
{
	(void)data;
	(void)enabled;
	return 0;
}

static int em3071x_report_als_locked(struct em3071x_data *data)
{
	(void)data;
	als_reads++;
	if (fail_als)
		return -EIO;
	als_notifications++;
	return 0;
}

static int em3071x_report_ps_locked(struct em3071x_data *data)
{
	(void)data;
	ps_reads++;
	return fail_ps ? -EIO : 0;
}

static void schedule_delayed_work(int *work, int delay)
{
	(void)work;
	(void)delay;
	scheduled++;
}

EOF
	awk '
		/^static int em3071x_resume\(/ { copying = 1 }
		/^static const struct dev_pm_ops/ && copying { found_end = 1; exit }
		copying { print }
		END { if (!copying || !found_end) exit 1 }
	' "$source_file"
	cat <<'EOF'
int main(void)
{
	struct em3071x_data data = {
		.suspended = true, .als_enabled = true, .ps_enabled = true,
	};
	struct device dev = { .data = &data };

	fail_ps = 1;
	if (em3071x_resume(&dev) != -EIO || !data.suspended ||
	    als_reads || als_notifications || ps_reads != 1 || scheduled) {
		fprintf(stderr, "PS failure must not publish ALS\n");
		return 1;
	}

	fail_ps = 0;
	fail_als = 1;
	ps_reads = 0;
	if (em3071x_resume(&dev) != -EIO || !data.suspended ||
	    als_reads != 1 || als_notifications || ps_reads != 1 || scheduled) {
		fprintf(stderr, "ALS failure must not publish or schedule\n");
		return 1;
	}

	fail_als = 0;
	als_reads = ps_reads = 0;
	if (em3071x_resume(&dev) || data.suspended || als_reads != 1 ||
	    als_notifications != 1 || ps_reads != 1 || scheduled != 2) {
		fprintf(stderr, "Successful resume must publish ALS and schedule both\n");
		return 1;
	}

	data.suspended = true;
	data.ps_enabled = false;
	als_reads = ps_reads = als_notifications = scheduled = 0;
	if (em3071x_resume(&dev) || data.suspended || als_reads != 1 ||
	    als_notifications != 1 || ps_reads || scheduled != 1) {
		fprintf(stderr, "ALS-only resume must publish and schedule ALS\n");
		return 1;
	}
	puts("Resume notification and failure checks passed.");
	return 0;
}
EOF
} > "$test_dir/test.c"

cc -std=c11 -O2 -Wall -Wextra -Werror "$test_dir/test.c" -o "$test_dir/test"
"$test_dir/test"
