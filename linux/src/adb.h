/* Small client for the local adb server. */
#ifndef ORPHEUS_ADB_H
#define ORPHEUS_ADB_H

#include <stdbool.h>
#include <stddef.h>

struct adb_device {
	char serial[128];
	char state[32];		/* "DEVICE" when usable */
	char model[64];
	bool usb;		/* reached over a cable, not over the network */
};

/* Parse the payload of a device list. Returns the number of devices. */
int adb_parse_devices(const char *list, struct adb_device *out, int max);

/* Socket that delivers the device list now and on every change. */
int adb_track_devices(void);
/* Read one list from that socket. Returns a string to free, or NULL. */
char *adb_read_list(int fd);

int adb_list_devices(struct adb_device *out, int max);

/* Connect to a service on a device, such as "exec:command". */
int adb_open(const char *serial, const char *service);

/* Copy a file to the device. */
int adb_push(const char *serial, const char *local, const char *remote);

/* Start the server if it is not running. */
int adb_start_server(void);

#endif
