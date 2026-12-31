// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define LIGHT_GET _IOR('l', 1, int *)
#define LIGHT_ENABLE _IOW('l', 2, int *)
#define LIGHT_RATE _IOW('l', 3, short)
#define PS_GET _IOR('p', 1, int *)
#define PS_ENABLE _IOW('p', 2, int *)

static int set_enabled(int fd, unsigned long request, int value)
{
	if (ioctl(fd, request, &value) < 0) {
		perror("enable ioctl");
		return -1;
	}
	return 0;
}

static int expect_enabled(int fd, unsigned long request, int expected)
{
	int value = -1;

	if (ioctl(fd, request, &value) < 0) {
		perror("get-enabled ioctl");
		return -1;
	}
	if (value != expected) {
		fprintf(stderr, "expected enabled=%d, got %d\n", expected, value);
		return -1;
	}
	return 0;
}

static int expect_disconnected(int fd, unsigned long request, void *value,
			       const char *name)
{
	int result;

	errno = 0;
	result = ioctl(fd, request, value);
	if (result != -1 || errno != ENODEV) {
		fprintf(stderr, "%s after unbind: result=%d errno=%d, expected ENODEV\n",
			name, result, errno);
		return -1;
	}
	return 0;
}

static int expect_raw(const char *path, int available, long maximum)
{
	char buffer[32], *end;
	long value;
	ssize_t count;
	int fd, saved_errno;

	fd = open(path, O_RDONLY);
	if (fd < 0) {
		perror(path);
		return -1;
	}
	errno = 0;
	count = read(fd, buffer, sizeof(buffer) - 1);
	saved_errno = errno;
	close(fd);
	if (!available) {
		if (count == -1 && saved_errno == ENODATA)
			return 0;
		fprintf(stderr, "%s: expected ENODATA, got count=%zd errno=%d\n",
			path, count, saved_errno);
		return -1;
	}
	if (count <= 0) {
		fprintf(stderr, "%s: read failed, count=%zd errno=%d\n",
			path, count, saved_errno);
		return -1;
	}
	buffer[count] = '\0';
	errno = 0;
	value = strtol(buffer, &end, 10);
	if (errno || end == buffer || strcmp(end, "\n") != 0 ||
	    value < 0 || value > maximum) {
		fprintf(stderr, "%s: invalid raw value %s\n", path, buffer);
		return -1;
	}
	printf("%s: %ld\n", path, value);
	return 0;
}

int main(int argc, char **argv)
{
	const char *unbind_path =
		"/sys/bus/i2c/drivers/em3071x_combined/unbind";
	const char *client_path =
		"/sys/bus/i2c/drivers/em3071x_combined/3-0024";
	const char *als_raw = "/sys/bus/i2c/devices/3-0024/als_raw";
	const char *ps_raw = "/sys/bus/i2c/devices/3-0024/ps_raw";
	const char client[] = "3-0024";
	int light = -1, ps = -1, unbind = -1;
	int value = 0, unbound = 0, result = 1;
	short delay = 100;
	ssize_t written;

	if (argc != 2 || strcmp(argv[1], "--unbind-3-0024") != 0) {
		fprintf(stderr, "This test unbinds the live combined driver.\n"
			"Use --unbind-3-0024 only with a separate rollback ready.\n");
		return 2;
	}
	if (access(client_path, F_OK) < 0) {
		perror("combined driver is not bound to 3-0024");
		return 1;
	}

	light = open("/dev/lightsensor", O_RDONLY);
	if (light < 0) {
		perror("open lightsensor");
		goto out;
	}
	ps = open("/dev/psensor", O_RDONLY);
	if (ps < 0) {
		perror("open psensor");
		goto out;
	}

	if (set_enabled(light, LIGHT_ENABLE, 0) ||
	    set_enabled(ps, PS_ENABLE, 0) ||
	    expect_raw(als_raw, 0, 4095) ||
	    expect_raw(ps_raw, 0, 255) ||
	    set_enabled(light, LIGHT_ENABLE, 1) ||
	    expect_enabled(light, LIGHT_GET, 1) ||
	    expect_enabled(ps, PS_GET, 0) ||
	    expect_raw(als_raw, 1, 4095) ||
	    set_enabled(ps, PS_ENABLE, 1) ||
	    expect_raw(ps_raw, 1, 255) ||
	    set_enabled(light, LIGHT_ENABLE, 0) ||
	    expect_enabled(light, LIGHT_GET, 0) ||
	    expect_enabled(ps, PS_GET, 1) ||
	    expect_raw(als_raw, 0, 4095) ||
	    expect_raw(ps_raw, 1, 255) ||
	    set_enabled(light, LIGHT_ENABLE, 1))
		goto out;

	unbind = open(unbind_path, O_WRONLY);
	if (unbind < 0) {
		perror("open unbind");
		goto out;
	}
	written = write(unbind, client, sizeof(client) - 1);
	if (written != (ssize_t)(sizeof(client) - 1)) {
		if (written < 0)
			perror("unbind");
		else
			fprintf(stderr, "short unbind write: %zd\n", written);
		goto out;
	}
	unbound = 1;

	if (expect_disconnected(light, LIGHT_GET, &value, "LIGHT_GET") ||
	    expect_disconnected(light, LIGHT_ENABLE, &value, "LIGHT_ENABLE") ||
	    expect_disconnected(light, LIGHT_RATE, &delay, "LIGHT_RATE") ||
	    expect_disconnected(ps, PS_GET, &value, "PS_GET") ||
	    expect_disconnected(ps, PS_ENABLE, &value, "PS_ENABLE"))
		goto out;

	puts("Raw values, independent activation and open-handle unbind checks passed.");
	result = 0;
out:
	if (unbind >= 0)
		close(unbind);
	if (!unbound) {
		if (light >= 0 && set_enabled(light, LIGHT_ENABLE, 0))
			result = 1;
		if (ps >= 0 && set_enabled(ps, PS_ENABLE, 0))
			result = 1;
	}
	if (ps >= 0)
		close(ps);
	if (light >= 0)
		close(light);
	return result;
}
