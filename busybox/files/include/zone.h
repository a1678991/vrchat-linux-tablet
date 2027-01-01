// The world tells the kernel how many minutes the visitor's clock is ahead of UTC. No file says so, and the shell
// has been running since before anybody came, so every program that prints a time asks here when it starts.
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>
static void visitors_zone(void) {
	struct timezone zone = {0, 0};
	char tz[24];
	int m;

	if (syscall(SYS_gettimeofday, 0, &zone) || !zone.tz_minuteswest)
		return;
	m = abs(zone.tz_minuteswest);
	sprintf(tz, "<%c%02d%02d>%c%d:%02d", zone.tz_minuteswest < 0 ? '+' : '-', m / 60, m % 60,
		zone.tz_minuteswest < 0 ? '-' : '+', m / 60, m % 60);
	setenv("TZ", tz, 0);
}
