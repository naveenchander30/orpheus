/* Orpheus: use an Android tablet on a USB cable as a PipeWire output. */
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <pipewire/pipewire.h>

#include "adb.h"
#include "log.h"
#include "memory.h"
#include "session.h"

#ifndef PLAYER_PATH
#define PLAYER_PATH "/usr/local/share/orpheus/orpheus-player.jar"
#endif

#define MAX_DEVICES	16
#define RETRY_S		3

bool log_verbose;

struct app {
	struct pw_main_loop *main_loop;
	struct pw_loop *loop;
	struct pw_context *context;
	struct pw_core *core;
	struct spa_hook core_listener;

	struct spa_source *tracker;
	struct spa_source *retry;
	bool allow_network;
	int exit_code;

	struct session_config config;
	struct session *sessions[MAX_DEVICES];
	char waiting[MAX_DEVICES][128];		/* told to accept the prompt */
};

static bool usable(const struct app *app, const struct adb_device *d)
{
	return (d->usb || app->allow_network) && strcmp(d->state, "DEVICE") == 0;
}

static void explain_unauthorized(struct app *app, const struct adb_device *devices, int count)
{
	char before[MAX_DEVICES][128];
	int n = 0;

	memcpy(before, app->waiting, sizeof(before));
	memset(app->waiting, 0, sizeof(app->waiting));
	for (int i = 0; i < count; i++) {
		bool known = false;

		if (!devices[i].usb || strcmp(devices[i].state, "UNAUTHORIZED") != 0)
			continue;
		for (int j = 0; j < MAX_DEVICES; j++)
			known |= strcmp(before[j], devices[i].serial) == 0;
		if (!known)
			log_info("%s: unlock the screen and allow USB debugging for this computer",
					devices[i].serial);
		snprintf(app->waiting[n++], sizeof(app->waiting[0]), "%s", devices[i].serial);
	}
}

static void update_sessions(struct app *app, const struct adb_device *devices, int count)
{
	bool found[MAX_DEVICES] = { false };

	explain_unauthorized(app, devices, count);
	for (int i = 0; i < count; i++) {
		int slot = -1;

		if (!usable(app, &devices[i]))
			continue;
		for (int j = 0; j < MAX_DEVICES; j++) {
			if (app->sessions[j] == NULL) {
				if (slot < 0)
					slot = j;
			} else if (strcmp(session_serial(app->sessions[j]), devices[i].serial) == 0) {
				slot = j;
				break;
			}
		}
		if (slot < 0)
			continue;
		if (app->sessions[slot] == NULL)
			app->sessions[slot] = session_new(&app->config,
					devices[i].serial, devices[i].model);
		found[slot] = true;
	}
	for (int j = 0; j < MAX_DEVICES; j++)
		if (app->sessions[j] != NULL)
			session_set_present(app->sessions[j], found[j]);
}

static void track_later(struct app *app)
{
	struct timespec value = { .tv_sec = RETRY_S };

	pw_loop_update_timer(app->loop, app->retry, &value, NULL, false);
}

static void on_tracker(void *data, int fd, uint32_t mask)
{
	struct app *app = data;
	struct adb_device devices[MAX_DEVICES];
	char *list = mask & SPA_IO_IN ? adb_read_list(fd) : NULL;

	if (list != NULL) {
		update_sessions(app, devices, adb_parse_devices(list, devices, MAX_DEVICES));
		free(list);
		return;
	}
	/* The adb server was stopped or upgraded. */
	pw_loop_destroy_source(app->loop, app->tracker);
	app->tracker = NULL;
	update_sessions(app, NULL, 0);
	track_later(app);
}

static void track(struct app *app)
{
	int fd = adb_track_devices();

	if (fd < 0 && adb_start_server() == 0)
		fd = adb_track_devices();
	if (fd < 0) {
		log_error("cannot reach adb: %s", strerror(errno));
		track_later(app);
		return;
	}
	app->tracker = pw_loop_add_io(app->loop, fd, SPA_IO_IN | SPA_IO_HUP | SPA_IO_ERR,
			true, on_tracker, app);
}

static void on_retry(void *data, uint64_t expirations)
{
	track(data);
}

static void on_signal(void *data, int number)
{
	pw_main_loop_quit(((struct app *) data)->main_loop);
}

static void on_core_error(void *data, uint32_t id, int seq, int res, const char *message)
{
	struct app *app = data;

	/* PipeWire restarted. systemd starts us again with a fresh connection. */
	if (id == PW_ID_CORE && res == -EPIPE) {
		log_error("lost the connection to PipeWire");
		app->exit_code = 1;
		pw_main_loop_quit(app->main_loop);
	}
}

static const struct pw_core_events core_events = {
	PW_VERSION_CORE_EVENTS,
	.error = on_core_error,
};

static int run(struct app *app)
{
	app->main_loop = pw_main_loop_new(NULL);
	app->loop = pw_main_loop_get_loop(app->main_loop);
	pw_loop_add_signal(app->loop, SIGINT, on_signal, app);
	pw_loop_add_signal(app->loop, SIGTERM, on_signal, app);
	app->retry = pw_loop_add_timer(app->loop, on_retry, app);

	app->context = pw_context_new(app->loop, NULL, 0);
	app->core = app->context ? pw_context_connect(app->context, NULL, 0) : NULL;
	if (app->core == NULL) {
		log_error("cannot connect to PipeWire: %s", strerror(errno));
		app->exit_code = 1;
	} else {
		pw_core_add_listener(app->core, &app->core_listener, &core_events, app);
		app->config.loop = app->loop;
		app->config.core = app->core;
		track(app);
		pw_main_loop_run(app->main_loop);
		for (int i = 0; i < MAX_DEVICES; i++)
			if (app->sessions[i] != NULL)
				session_destroy(app->sessions[i]);
		spa_hook_remove(&app->core_listener);
		pw_core_disconnect(app->core);
	}
	if (app->context != NULL)
		pw_context_destroy(app->context);
	pw_main_loop_destroy(app->main_loop);
	return app->exit_code;
}

static int show_status(void)
{
	struct adb_device devices[MAX_DEVICES];
	int count = adb_list_devices(devices, MAX_DEVICES), shown = 0;

	if (count < 0 && adb_start_server() == 0)
		count = adb_list_devices(devices, MAX_DEVICES);
	if (count < 0) {
		log_error("cannot reach adb: %s", strerror(errno));
		return 1;
	}
	for (int i = 0; i < count; i++) {
		const struct adb_device *d = &devices[i];
		const char *name = d->model[0] ? d->model : d->serial;

		if (!d->usb)
			continue;
		shown++;
		if (strcmp(d->state, "DEVICE") == 0)
			printf("%s: ready\n", name);
		else if (strcmp(d->state, "UNAUTHORIZED") == 0)
			printf("%s: unlock the screen and allow USB debugging for this computer\n", name);
		else
			printf("%s: not usable yet (%s)\n", name, d->state);
	}
	if (shown == 0)
		printf("No tablet found. Plug it in with a data cable and turn on USB debugging\n"
		       "(Settings, System, Developer options).\n");
	return 0;
}

static void usage(FILE *out)
{
	fprintf(out,
		"Usage: orpheus [options]          run in the foreground\n"
		"       orpheus status             show which tablets are connected\n"
		"\n"
		"  -l, --latency MS     start with this buffer on the tablet, 10 to 250\n"
		"                       (default 50, or what the tablet needed last time)\n"
		"      --keep-volume    leave the media volume of the tablet alone\n"
		"  -p, --player FILE    tablet player (default " PLAYER_PATH ")\n"
		"  -v, --verbose        log buffer and clock measurements\n"
		"      --allow-network  also use emulators and wireless debugging\n"
		"  -h, --help\n"
		"      --version\n");
}

int main(int argc, char *argv[])
{
	static const struct option options[] = {
		{ "latency", required_argument, NULL, 'l' },
		{ "player", required_argument, NULL, 'p' },
		{ "verbose", no_argument, NULL, 'v' },
		{ "allow-network", no_argument, NULL, 'n' },
		{ "keep-volume", no_argument, NULL, 'k' },
		{ "help", no_argument, NULL, 'h' },
		{ "version", no_argument, NULL, 'V' },
		{ 0 },
	};
	struct app app = {
		.config = { .player_path = PLAYER_PATH, .latency_ms = 50, .remember = true },
	};
	int c, res;

	while ((c = getopt_long(argc, argv, "l:p:vh", options, NULL)) != -1) {
		switch (c) {
		case 'l':
			app.config.latency_ms = atoi(optarg);
			if (app.config.latency_ms < ORPHEUS_MIN_BUFFER_MS ||
			    app.config.latency_ms > ORPHEUS_MAX_BUFFER_MS) {
				log_error("latency must be between %u and %u ms",
						ORPHEUS_MIN_BUFFER_MS, ORPHEUS_MAX_BUFFER_MS);
				return 2;
			}
			app.config.remember = false;
			break;
		case 'p':
			app.config.player_path = optarg;
			break;
		case 'v':
			log_verbose = true;
			break;
		case 'n':
			app.allow_network = true;
			break;
		case 'k':
			app.config.keep_volume = true;
			break;
		case 'h':
			usage(stdout);
			return 0;
		case 'V':
			printf("orpheus " VERSION "\n");
			return 0;
		default:
			usage(stderr);
			return 2;
		}
	}
	if (optind < argc) {
		if (strcmp(argv[optind], "status") == 0)
			return show_status();
		usage(stderr);
		return 2;
	}
	if (access(app.config.player_path, R_OK) < 0) {
		log_error("%s: %s", app.config.player_path, strerror(errno));
		return 1;
	}

	pw_init(&argc, &argv);
	res = run(&app);
	pw_deinit();
	return res;
}
