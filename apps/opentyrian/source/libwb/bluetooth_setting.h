// SPDX-License-Identifier: MIT
/*
 * bluetooth_setting.h — Settings > Connection > Bluetooth: the setting
 * "bluetooth" in /etc/badge/settings (docs/SETTINGS.md), on unless "off".
 * While it is off nothing on the badge uses Bluetooth: the menu shows no
 * beacon, sysui offers no broadcast output, and the sandbox gives no app a
 * Bluetooth socket. For c1urun, sysui and the menu; no stdio.
 */
#ifndef BLUETOOTH_SETTING_H
#define BLUETOOTH_SETTING_H

#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#ifndef BLUETOOTH_SETTINGS
#define BLUETOOTH_SETTINGS	"/etc/badge/settings"
#endif

/* The line "bluetooth <TAB> flags <TAB> label <TAB> off" (settings.h) */
static int bluetooth_off(void)
{
	char b[4096];
	int fd = open(BLUETOOTH_SETTINGS, O_RDONLY | O_CLOEXEC), n;

	if (fd < 0)
		return 0;
	n = (int)read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return 0;
	b[n] = 0;
	for (char *l = b; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0) {
		char *e = strchr(l, '\n'), *v;

		if (strncmp(l, "bluetooth\t", 10))
			continue;
		if (e)
			*e = 0;
		v = strrchr(l, '\t');
		return v && !strcmp(v + 1, "off");
	}
	return 0;
}

#endif
