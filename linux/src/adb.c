#include "adb.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define REPLY_TIMEOUT_S		10

static int server_port(void)
{
	const char *env = getenv("ANDROID_ADB_SERVER_PORT");
	int port = env ? atoi(env) : 0;

	return port > 0 && port < 65536 ? port : 5037;
}

static int read_full(int fd, void *data, size_t size)
{
	uint8_t *p = data;

	while (size > 0) {
		ssize_t n = recv(fd, p, size, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			if (n == 0)
				errno = ECONNRESET;
			return -1;
		}
		p += n;
		size -= n;
	}
	return 0;
}

static int write_full(int fd, const void *data, size_t size)
{
	const uint8_t *p = data;

	while (size > 0) {
		ssize_t n = send(fd, p, size, MSG_NOSIGNAL);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		p += n;
		size -= n;
	}
	return 0;
}

static void set_receive_timeout(int fd, int seconds)
{
	struct timeval tv = { .tv_sec = seconds };

	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}

static int connect_server(void)
{
	struct sockaddr_in addr = {
		.sin_family = AF_INET,
		.sin_port = htons(server_port()),
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK),
	};
	int one = 1, fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);

	if (fd < 0)
		return -1;
	if (connect(fd, (struct sockaddr *) &addr, sizeof(addr)) < 0) {
		int err = errno;
		close(fd);
		errno = err;
		return -1;
	}
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	set_receive_timeout(fd, REPLY_TIMEOUT_S);
	return fd;
}

/* Length prefixed string: four hex digits, then the bytes. */
static char *read_string(int fd)
{
	char hex[5] = { 0 }, *end, *text;
	unsigned long length;

	if (read_full(fd, hex, 4) < 0)
		return NULL;
	length = strtoul(hex, &end, 16);
	if (end != hex + 4) {
		errno = EPROTO;
		return NULL;
	}
	if ((text = malloc(length + 1)) == NULL)
		return NULL;
	if (read_full(fd, text, length) < 0) {
		free(text);
		return NULL;
	}
	text[length] = '\0';
	return text;
}

static int request(int fd, const char *text)
{
	char prefix[5], status[4];

	snprintf(prefix, sizeof(prefix), "%04x", (unsigned int) strlen(text) & 0xffff);
	if (write_full(fd, prefix, 4) < 0 || write_full(fd, text, strlen(text)) < 0 ||
	    read_full(fd, status, 4) < 0)
		return -1;
	if (memcmp(status, "OKAY", 4) == 0)
		return 0;
	/* FAIL is followed by a reason. The caller only needs to know that it
	 * did not work, since most failures are "not listening yet". */
	free(read_string(fd));
	errno = ECONNREFUSED;
	return -1;
}

static int open_request(const char *text)
{
	int fd = connect_server();

	if (fd >= 0 && request(fd, text) < 0) {
		int err = errno;
		close(fd);
		errno = err;
		return -1;
	}
	return fd;
}

static int run(char *const argv[])
{
	posix_spawn_file_actions_t actions;
	int status, res;
	pid_t pid;

	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	res = posix_spawnp(&pid, argv[0], &actions, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&actions);
	if (res != 0) {
		errno = res;
		return -1;
	}
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			return -1;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		return 0;
	errno = EIO;
	return -1;
}

int adb_start_server(void)
{
	char *argv[] = { "adb", "start-server", NULL };

	return run(argv);
}

/* Value of a `name: value` or `name: "value"` line, or NULL. */
static bool field(const char *line, const char *name, char *out, size_t size)
{
	size_t length = strlen(name);

	line += strspn(line, " \t");
	if (strncmp(line, name, length) != 0 || line[length] != ':')
		return false;
	line += length + 1;
	line += strspn(line, " \"");
	snprintf(out, size, "%.*s", (int) strcspn(line, "\"\r\n"), line);
	return true;
}

/* `serial state usb:3-4 product:x model:y`, as older versions of adb list it.
 * Only devices on a cable have the usb part. */
static void parse_line(char *line, struct adb_device *d)
{
	char *save, *word = strtok_r(line, " \t", &save);

	memset(d, 0, sizeof(*d));
	snprintf(d->serial, sizeof(d->serial), "%s", word ? word : "");
	word = strtok_r(NULL, " \t", &save);
	snprintf(d->state, sizeof(d->state), "%s", word ? word : "");
	for (char *c = d->state; *c; c++)
		*c = toupper((unsigned char) *c);
	while ((word = strtok_r(NULL, " \t", &save)) != NULL) {
		if (strncmp(word, "usb:", 4) == 0)
			d->usb = true;
		else if (strncmp(word, "model:", 6) == 0)
			snprintf(d->model, sizeof(d->model), "%s", word + 6);
	}
}

int adb_parse_devices(const char *list, struct adb_device *out, int max)
{
	struct adb_device *d = NULL;
	int count = 0;

	/* Text form of adb's Devices message: one `device { ... }` per device
	 * with one field per line. */
	while (*list) {
		size_t length = strcspn(list, "\n");
		char line[512], type[32];

		snprintf(line, sizeof(line), "%.*s", (int) length, list);
		list += length + (list[length] == '\n');

		if (strncmp(line, "device {", 8) == 0) {
			if (count == max)
				break;
			d = &out[count++];
			memset(d, 0, sizeof(*d));
		} else if (line[0] == '}') {
			d = NULL;
		} else if (d != NULL) {
			field(line, "serial", d->serial, sizeof(d->serial));
			field(line, "state", d->state, sizeof(d->state));
			field(line, "model", d->model, sizeof(d->model));
			/* Wireless debugging and emulators are SOCKET. */
			if (field(line, "connection_type", type, sizeof(type)))
				d->usb = strcmp(type, "USB") == 0;
		} else if (line[0] != '\0') {
			if (count == max)
				break;
			parse_line(line, &out[count++]);
		}
	}
	for (int i = 0; i < count; i++)
		for (char *c = out[i].model; *c; c++)
			if (*c == '_')
				*c = ' ';
	return count;
}

int adb_track_devices(void)
{
	int fd = open_request("host:track-devices-proto-text");

	/* Before version 35, for example in Debian 13. */
	if (fd < 0)
		fd = open_request("host:track-devices-l");
	/* From here on the socket is quiet until something is plugged in. */
	if (fd >= 0)
		set_receive_timeout(fd, 0);
	return fd;
}

char *adb_read_list(int fd)
{
	return read_string(fd);
}

int adb_list_devices(struct adb_device *out, int max)
{
	/* The first message of the tracking service is the current list. */
	int fd = adb_track_devices(), count;
	char *list;

	if (fd < 0)
		return -1;
	set_receive_timeout(fd, REPLY_TIMEOUT_S);
	list = read_string(fd);
	close(fd);
	if (list == NULL)
		return -1;
	count = adb_parse_devices(list, out, max);
	free(list);
	return count;
}

int adb_push(const char *serial, const char *local, const char *remote)
{
	char *argv[] = { "adb", "-s", (char *) serial, "push",
			(char *) local, (char *) remote, NULL };

	return run(argv);
}

int adb_open(const char *serial, const char *service)
{
	char transport[192];
	int fd = connect_server();

	if (fd < 0)
		return -1;
	snprintf(transport, sizeof(transport), "host:transport:%s", serial);
	if (request(fd, transport) < 0 || request(fd, service) < 0) {
		int err = errno;
		close(fd);
		errno = err;
		return -1;
	}
	return fd;
}
