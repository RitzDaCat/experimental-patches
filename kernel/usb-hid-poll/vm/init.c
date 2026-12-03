// SPDX-License-Identifier: GPL-2.0
/*
 * PID 1 for the USB HID polling test VM (kernel/usb-hid-poll/vm/check_usb_hid_poll_vm.sh).
 * Waits until usbtest.intf= USB interfaces exist, opens every input device
 * so usbhid submits its interrupt URBs, then prints every endpoint's parsed
 * interval, each device's raw descriptors, the xHCI endpoint contexts and
 * the EHCI periodic schedule, and reboots.  QEMU runs with -no-reboot, so
 * the reboot ends the VM.
 */
#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <time.h>
#include <unistd.h>

#define BIND_WAIT_STEP_NS	100000000L	/* 100 ms per check */
#define BIND_WAIT_STEPS		300		/* give up after 30 s */
#define SYSLOG_ACTION_READ_ALL	3
#define SYSLOG_ACTION_SIZE_BUFFER 10

static void read_line(const char *path, char *buf, size_t size)
{
	FILE *f = fopen(path, "r");

	buf[0] = '\0';
	if (!f)
		return;
	if (fgets(buf, size, f))
		buf[strcspn(buf, "\n")] = '\0';
	fclose(f);
}

static void print_file(const char *tag, const char *path)
{
	char line[512];
	FILE *f = fopen(path, "r");

	if (!f)
		return;
	printf("%s %s\n", tag, path);
	while (fgets(line, sizeof(line), f))
		printf("%s   %s", tag, line);
	fclose(f);
}

static void print_hex(const char *tag, const char *name, const char *path)
{
	unsigned char buf[4096];
	FILE *f = fopen(path, "rb");
	size_t n, i;

	if (!f)
		return;
	n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	printf("%s %s", tag, name);
	for (i = 0; i < n; i++)
		printf(" %02x", buf[i]);
	printf("\n");
}

static size_t count_glob(const char *pattern)
{
	glob_t g;
	size_t n;

	if (glob(pattern, 0, NULL, &g))
		return 0;
	n = g.gl_pathc;
	globfree(&g);
	return n;
}

static void for_each_glob(const char *pattern, void (*fn)(const char *))
{
	glob_t g;
	size_t i;

	if (glob(pattern, 0, NULL, &g))
		return;
	for (i = 0; i < g.gl_pathc; i++)
		fn(g.gl_pathv[i]);
	globfree(&g);
}

/* path: /sys/bus/usb/devices/<dev>:<cfg>.<intf>/ep_XX */
static void print_endpoint(const char *path)
{
	char intf[256], dev[256], attr[320];
	char speed[32], class[8], product[96], type[32], binterval[8], interval[32];
	char *cut;

	snprintf(intf, sizeof(intf), "%s", path);
	*strrchr(intf, '/') = '\0';
	snprintf(dev, sizeof(dev), "%s", intf);
	cut = strrchr(dev, ':');
	*cut = '\0';

	snprintf(attr, sizeof(attr), "%s/speed", dev);
	read_line(attr, speed, sizeof(speed));
	snprintf(attr, sizeof(attr), "%s/product", dev);
	read_line(attr, product, sizeof(product));
	snprintf(attr, sizeof(attr), "%s/bInterfaceClass", intf);
	read_line(attr, class, sizeof(class));
	snprintf(attr, sizeof(attr), "%s/type", path);
	read_line(attr, type, sizeof(type));
	snprintf(attr, sizeof(attr), "%s/bInterval", path);
	read_line(attr, binterval, sizeof(binterval));
	snprintf(attr, sizeof(attr), "%s/interval", path);
	read_line(attr, interval, sizeof(interval));

	printf("EP %s speed=%s class=%s ep=%s type=%s bInterval=%s interval=%s product=%s\n",
	       strrchr(intf, '/') + 1, speed, class, strrchr(path, '_') + 1,
	       type, binterval, interval, product);
}

static void print_raw_descriptors(const char *dev)
{
	const char *name = strrchr(dev, '/') + 1;
	char path[320];

	if (strchr(name, ':') || !strncmp(name, "usb", 3))
		return;
	snprintf(path, sizeof(path), "%s/descriptors", dev);
	print_hex("RAW", name, path);
}

static void print_ctx(const char *path)
{
	char line[512];
	FILE *f = fopen(path, "r");

	if (!f)
		return;
	printf("CTX %s\n", path);
	while (fgets(line, sizeof(line), f))
		if (!strstr(line, "State disabled"))
			printf("CTX   %s", line);
	fclose(f);
}

static void open_input(const char *path)
{
	printf("OPEN %s fd=%d\n", path, open(path, O_RDONLY));
}

static void print_periodic(const char *path)
{
	print_file("PERIODIC", path);
}

static void print_kernel_log(void)
{
	int size = klogctl(SYSLOG_ACTION_SIZE_BUFFER, NULL, 0);
	char *log, *line;
	int n;

	if (size <= 0)
		return;
	log = malloc(size + 1);
	if (!log)
		return;
	n = klogctl(SYSLOG_ACTION_READ_ALL, log, size);
	if (n < 0)
		n = 0;
	log[n] = '\0';
	for (line = strtok(log, "\n"); line; line = strtok(NULL, "\n"))
		if (strstr(line, "nterval") || strstr(line, "usbhid") ||
		    strstr(line, "input:") || strstr(line, "andwidth"))
			printf("DMESG %s\n", line);
	free(log);
}

int main(void)
{
	const struct timespec step = { 0, BIND_WAIT_STEP_NS };
	char cmdline[1024], *arg;
	size_t want = 0, found = 0;
	int tries;

	mount("proc", "/proc", "proc", 0, NULL);
	mount("sys", "/sys", "sysfs", 0, NULL);
	mount("none", "/sys/kernel/debug", "debugfs", 0, NULL);
	mount("dev", "/dev", "devtmpfs", 0, NULL);

	read_line("/proc/cmdline", cmdline, sizeof(cmdline));
	arg = strstr(cmdline, "usbtest.intf=");
	if (arg)
		want = strtoul(arg + strlen("usbtest.intf="), NULL, 10);

	for (tries = 0; tries < BIND_WAIT_STEPS; tries++) {
		found = count_glob("/sys/bus/usb/devices/*:*");
		if (found >= want)
			break;
		nanosleep(&step, NULL);
	}
	printf("FOUND %zu of %zu interfaces after %d checks\n", found, want, tries);
	for_each_glob("/dev/input/event*", open_input);

	for_each_glob("/sys/bus/usb/devices/*:*/ep_*", print_endpoint);
	for_each_glob("/sys/bus/usb/devices/*", print_raw_descriptors);
	for_each_glob("/sys/kernel/debug/usb/xhci/*/devices/*/ep-context", print_ctx);
	for_each_glob("/sys/kernel/debug/usb/ehci/*/periodic", print_periodic);
	print_kernel_log();
	printf("DONE\n");
	fflush(stdout);
	sync();
	reboot(RB_AUTOBOOT);
	return 0;
}
