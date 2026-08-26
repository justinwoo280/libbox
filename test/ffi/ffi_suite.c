#define _GNU_SOURCE

/* Comprehensive FFI test suite for libsingbox (c-shared).
 *
 * Covers all exported singbox_* functions: configuration checks, service
 * lifecycle, command server/client streams (logs, status, groups, clash mode,
 * connections), proxy commands, system proxy status, error paths, threading
 * stress, data-plane traffic through a mixed inbound, and a soak phase with
 * RSS sampling.
 *
 * Exit code 0 = all checks passed.
 */
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>

#include "singbox.h"

#define INTERVAL_MS(value) ((long long) (value) * 1000000LL)

/* command constants mirrored from libbox/command.go */
enum {
	CMD_LOG = 0,
	CMD_STATUS = 1,
	CMD_SERVICE_RELOAD = 2,
	CMD_SERVICE_CLOSE = 3,
	CMD_CLOSE_CONNECTIONS = 4,
	CMD_GROUP = 5,
	CMD_SELECT_OUTBOUND = 6,
	CMD_URL_TEST = 7,
	CMD_GROUP_EXPAND = 8,
	CMD_CLASH_MODE = 9,
	CMD_SET_CLASH_MODE = 10,
	CMD_GET_SYSTEM_PROXY_STATUS = 11,
	CMD_SET_SYSTEM_PROXY_ENABLED = 12,
	CMD_CONNECTIONS = 13,
	CMD_CLOSE_CONNECTION = 14,
	CMD_GET_DEPRECATED_NOTES = 15,
};

static int g_checks = 0;
static int g_failures = 0;
static const char *g_section = "";

#define CHECK(cond, message) \
	do { \
		g_checks++; \
		if (!(cond)) { \
			g_failures++; \
			fprintf(stderr, "FAIL [%s] %s (%s:%d)\n", g_section, message, __FILE__, __LINE__); \
		} else { \
			printf("ok [%s] %s\n", g_section, message); \
		} \
	} while (0)

static void expect_ok(const char *operation, char *error) {
	g_checks++;
	if (error != NULL) {
		g_failures++;
		fprintf(stderr, "FAIL [%s] %s: %s\n", g_section, operation, error);
		singbox_free_string(error);
	} else {
		printf("ok [%s] %s\n", g_section, operation);
	}
}

static char *expect_error(const char *operation, char *error) {
	g_checks++;
	if (error == NULL) {
		g_failures++;
		fprintf(stderr, "FAIL [%s] %s: expected an error, got success\n", g_section, operation);
		return NULL;
	}
	if (error[0] == 0) {
		g_failures++;
		fprintf(stderr, "FAIL [%s] %s: returned an empty error\n", g_section, operation);
		return error;
	}
	printf("ok [%s] %s -> error: %.100s\n", g_section, operation, error);
	return error;
}

/* ------------------------------------------------------------------ */
/* recorded callback state                                            */
/* ------------------------------------------------------------------ */

typedef struct {
	pthread_mutex_t access;
	int connected;
	int disconnected;
	char disconnected_message[512];
	int clear_logs;
	int log_batches;
	int status_messages;
	int group_messages;
	int connection_messages;
	int modes_initialized;
	int mode_updates;
	char last_logs[16384];
	char last_status[4096];
	char last_groups[32768];
	char last_connections[65536];
	char clash_mode_list[2048];
	char clash_current_mode[256];
	char clash_new_mode[256];
} callback_state;

static callback_state g_state;

static void state_reset(void) {
	pthread_mutex_lock(&g_state.access);
	g_state.connected = 0;
	g_state.disconnected = 0;
	g_state.disconnected_message[0] = 0;
	g_state.clear_logs = 0;
	g_state.log_batches = 0;
	g_state.status_messages = 0;
	g_state.group_messages = 0;
	g_state.connection_messages = 0;
	g_state.modes_initialized = 0;
	g_state.mode_updates = 0;
	g_state.last_logs[0] = 0;
	g_state.last_status[0] = 0;
	g_state.last_groups[0] = 0;
	g_state.last_connections[0] = 0;
	g_state.clash_mode_list[0] = 0;
	g_state.clash_current_mode[0] = 0;
	g_state.clash_new_mode[0] = 0;
	pthread_mutex_unlock(&g_state.access);
}

static void copy_bounded(char *destination, size_t capacity, const char *source) {
	if (source == NULL) {
		destination[0] = 0;
		return;
	}
	strncpy(destination, source, capacity - 1);
	destination[capacity - 1] = 0;
}

static void on_connected(void *user_data) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.connected++;
	pthread_mutex_unlock(&g_state.access);
}

static void on_disconnected(void *user_data, const char *message) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.disconnected++;
	copy_bounded(g_state.disconnected_message, sizeof(g_state.disconnected_message), message);
	pthread_mutex_unlock(&g_state.access);
}

static void on_clear_logs(void *user_data) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.clear_logs++;
	pthread_mutex_unlock(&g_state.access);
}

static void on_write_logs(void *user_data, const char *messages_json) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.log_batches++;
	copy_bounded(g_state.last_logs, sizeof(g_state.last_logs), messages_json);
	pthread_mutex_unlock(&g_state.access);
}

static void on_write_status(void *user_data, const char *status_json) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.status_messages++;
	copy_bounded(g_state.last_status, sizeof(g_state.last_status), status_json);
	pthread_mutex_unlock(&g_state.access);
}

static void on_write_groups(void *user_data, const char *groups_json) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.group_messages++;
	copy_bounded(g_state.last_groups, sizeof(g_state.last_groups), groups_json);
	pthread_mutex_unlock(&g_state.access);
}

static void on_initialize_clash_mode(void *user_data, const char *mode_list_json, const char *current_mode) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.modes_initialized++;
	copy_bounded(g_state.clash_mode_list, sizeof(g_state.clash_mode_list), mode_list_json);
	copy_bounded(g_state.clash_current_mode, sizeof(g_state.clash_current_mode), current_mode);
	pthread_mutex_unlock(&g_state.access);
}

static void on_update_clash_mode(void *user_data, const char *new_mode) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.mode_updates++;
	copy_bounded(g_state.clash_new_mode, sizeof(g_state.clash_new_mode), new_mode);
	pthread_mutex_unlock(&g_state.access);
}

static void on_write_connections(void *user_data, const char *connections_json) {
	(void) user_data;
	pthread_mutex_lock(&g_state.access);
	g_state.connection_messages++;
	copy_bounded(g_state.last_connections, sizeof(g_state.last_connections), connections_json);
	pthread_mutex_unlock(&g_state.access);
}

/* server-side handler state */
static atomic_int g_reload_calls;
static atomic_int g_post_close_calls;
static atomic_int g_proxy_set_calls;
static atomic_int g_proxy_last_enabled;
static _Atomic(const char *) g_reload_error;
static _Atomic(const char *) g_proxy_error;

static char *on_service_reload(void *user_data) {
	(void) user_data;
	atomic_fetch_add(&g_reload_calls, 1);
	const char *reload_error = atomic_load(&g_reload_error);
	if (reload_error != NULL) {
		return strdup(reload_error);
	}
	return NULL;
}

static void on_post_service_close(void *user_data) {
	(void) user_data;
	atomic_fetch_add(&g_post_close_calls, 1);
}

static void on_get_system_proxy_status(void *user_data, int *available, int *enabled) {
	(void) user_data;
	*available = 1;
	*enabled = 0;
}

static char *on_set_system_proxy_enabled(void *user_data, int enabled) {
	(void) user_data;
	atomic_fetch_add(&g_proxy_set_calls, 1);
	atomic_store(&g_proxy_last_enabled, enabled);
	const char *proxy_error = atomic_load(&g_proxy_error);
	if (proxy_error != NULL) {
		return strdup(proxy_error);
	}
	return NULL;
}

static SingboxCommandClientHandler make_client_handler(void) {
	SingboxCommandClientHandler handler = {
		.user_data = NULL,
		.connected = on_connected,
		.disconnected = on_disconnected,
		.clear_logs = on_clear_logs,
		.write_logs = on_write_logs,
		.write_status = on_write_status,
		.write_groups = on_write_groups,
		.initialize_clash_mode = on_initialize_clash_mode,
		.update_clash_mode = on_update_clash_mode,
		.write_connections = on_write_connections,
	};
	return handler;
}

static SingboxCommandServerHandler make_server_handler(void) {
	SingboxCommandServerHandler handler = {
		.user_data = NULL,
		.service_reload = on_service_reload,
		.post_service_close = on_post_service_close,
		.get_system_proxy_status = on_get_system_proxy_status,
		.set_system_proxy_enabled = on_set_system_proxy_enabled,
	};
	return handler;
}

#define PROBE_MAGIC UINT64_C(0x53494e47464f5846)

typedef struct {
	uint64_t magic;
	atomic_int bad_user_data;
	atomic_int connected;
	atomic_int disconnected;
	atomic_int statuses;
	atomic_int reloads;
	atomic_int proxy_gets;
	atomic_int proxy_sets;
} handler_probe;

static handler_probe *validate_probe(void *user_data) {
	handler_probe *probe = user_data;
	if (probe == NULL || probe->magic != PROBE_MAGIC) {
		if (probe != NULL) {
			atomic_fetch_add(&probe->bad_user_data, 1);
		}
		return NULL;
	}
	return probe;
}

static char *probe_service_reload(void *user_data) {
	handler_probe *probe = validate_probe(user_data);
	if (probe != NULL) {
		atomic_fetch_add(&probe->reloads, 1);
	}
	return NULL;
}

static void probe_get_system_proxy_status(void *user_data, int *available, int *enabled) {
	handler_probe *probe = validate_probe(user_data);
	if (probe != NULL) {
		atomic_fetch_add(&probe->proxy_gets, 1);
		*available = 1;
		*enabled = 1;
	}
}

static char *probe_set_system_proxy_enabled(void *user_data, int enabled) {
	handler_probe *probe = validate_probe(user_data);
	if (probe != NULL) {
		atomic_fetch_add(&probe->proxy_sets, enabled != 0 ? 1 : 1000);
	}
	return NULL;
}

static void probe_connected(void *user_data) {
	handler_probe *probe = validate_probe(user_data);
	if (probe != NULL) {
		atomic_fetch_add(&probe->connected, 1);
	}
}

static void probe_disconnected(void *user_data, const char *message) {
	handler_probe *probe = validate_probe(user_data);
	if (probe != NULL && message != NULL && message[0] != 0) {
		atomic_fetch_add(&probe->disconnected, 1);
	}
}

static void probe_write_status(void *user_data, const char *status_json) {
	handler_probe *probe = validate_probe(user_data);
	if (probe != NULL && status_json != NULL && status_json[0] == '{') {
		atomic_fetch_add(&probe->statuses, 1);
	}
}

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static int wait_for(int (*condition)(void), int timeout_ms) {
	for (int elapsed = 0; elapsed < timeout_ms; elapsed += 100) {
		if (condition()) {
			return 1;
		}
		usleep(100 * 1000);
	}
	return condition();
}

static int state_has_logs(void) {
	pthread_mutex_lock(&g_state.access);
	int value = g_state.log_batches > 0;
	pthread_mutex_unlock(&g_state.access);
	return value;
}

static int state_logs_cleared(void) {
	pthread_mutex_lock(&g_state.access);
	int value = g_state.clear_logs > 0;
	pthread_mutex_unlock(&g_state.access);
	return value;
}

static int state_has_status(void) {
	pthread_mutex_lock(&g_state.access);
	int value = g_state.status_messages > 0;
	pthread_mutex_unlock(&g_state.access);
	return value;
}

static int state_has_groups(void) {
	pthread_mutex_lock(&g_state.access);
	int value = g_state.group_messages > 0;
	pthread_mutex_unlock(&g_state.access);
	return value;
}

static int state_has_connections(void) {
	pthread_mutex_lock(&g_state.access);
	int value = g_state.connection_messages > 0;
	pthread_mutex_unlock(&g_state.access);
	return value;
}

static int state_modes_initialized(void) {
	pthread_mutex_lock(&g_state.access);
	int value = g_state.modes_initialized > 0;
	pthread_mutex_unlock(&g_state.access);
	return value;
}

static int state_connected(void) {
	pthread_mutex_lock(&g_state.access);
	int value = g_state.connected > 0;
	pthread_mutex_unlock(&g_state.access);
	return value;
}

static int state_connections_has_inbound(void) {
	pthread_mutex_lock(&g_state.access);
	int value = strstr(g_state.last_connections, "mixed-in") != NULL;
	pthread_mutex_unlock(&g_state.access);
	return value;
}

static long long start_service(const char *config) {
	long long handle = 0;
	char *error = singbox_new_service((char *) config, &handle);
	if (error != NULL) {
		fprintf(stderr, "new_service failed: %s\n", error);
		singbox_free_string(error);
		return 0;
	}
	error = singbox_service_start(handle);
	if (error != NULL) {
		fprintf(stderr, "service_start failed: %s\n", error);
		singbox_free_string(error);
		singbox_service_close(handle);
		return 0;
	}
	return handle;
}

static char *make_config(int port, const char *extra_outbounds) {
	static _Thread_local char buffer[8192];
	snprintf(buffer, sizeof(buffer),
		"{\"log\":{\"disabled\":false,\"level\":\"info\"},"
		"\"inbounds\":[{\"type\":\"mixed\",\"tag\":\"mixed-in\",\"listen\":\"127.0.0.1\",\"listen_port\":%d}],"
		"\"outbounds\":[{\"type\":\"direct\",\"tag\":\"direct-out\"}%s],"
		"\"experimental\":{\"clash_api\":{}}}",
		port, extra_outbounds ? extra_outbounds : "");
	return buffer;
}

static char *make_group_config(int port) {
	return make_config(port,
		",{\"type\":\"direct\",\"tag\":\"d1\"},"
		"{\"type\":\"direct\",\"tag\":\"d2\"},"
		"{\"type\":\"selector\",\"tag\":\"selector-group\",\"outbounds\":[\"d1\",\"d2\"]}");
}

/* minimal TCP server used as a data-plane target */
typedef struct {
	int port;
	int expected_requests;
	atomic_int ready;
	atomic_int served;
} echo_server;

static void *echo_server_loop(void *argument) {
	echo_server *server = argument;
	int listener = socket(AF_INET, SOCK_STREAM, 0);
	if (listener < 0) {
		atomic_store(&server->ready, -1);
		return NULL;
	}
	int reuse = 1;
	setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
	struct sockaddr_in addr = {0};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = htons(server->port);
	if (bind(listener, (struct sockaddr *) &addr, sizeof(addr)) < 0 || listen(listener, 8) < 0) {
		close(listener);
		atomic_store(&server->ready, -1);
		return NULL;
	}
	atomic_store(&server->ready, 1);
	while (atomic_load(&server->served) < server->expected_requests) {
		int conn = accept(listener, NULL, NULL);
		if (conn < 0) {
			break;
		}
		char buffer[2048];
		recv(conn, buffer, sizeof(buffer) - 1, 0);
		const char *response = "HTTP/1.1 200 OK\r\nContent-Length: 12\r\nConnection: close\r\n\r\nFFI-PLANE-OK";
		send(conn, response, strlen(response), 0);
		close(conn);
		atomic_fetch_add(&server->served, 1);
	}
	close(listener);
	return NULL;
}

static long long rss_kb(void) {
	FILE *status = fopen("/proc/self/status", "r");
	if (status == NULL) {
		return -1;
	}
	char line[256];
	long long value = -1;
	while (fgets(line, sizeof(line), status)) {
		if (strncmp(line, "VmRSS:", 6) == 0) {
			value = atoll(line + 6);
			break;
		}
	}
	fclose(status);
	return value;
}

static int wait_for_port(int port, int timeout_ms) {
	for (int elapsed = 0; elapsed < timeout_ms; elapsed += 100) {
		int sock = socket(AF_INET, SOCK_STREAM, 0);
		if (sock < 0) {
			return 0;
		}
		struct sockaddr_in addr = {0};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		addr.sin_port = htons(port);
		int ok = connect(sock, (struct sockaddr *) &addr, sizeof(addr)) == 0;
		close(sock);
		if (ok) {
			return 1;
		}
		usleep(100 * 1000);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* test sections                                                      */
/* ------------------------------------------------------------------ */

static void test_meta(void) {
	g_section = "meta";
	char *version = singbox_version();
	CHECK(version != NULL && strlen(version) > 0, "singbox_version returns a value");
	if (version) {
		printf("  version: %s\n", version);
		singbox_free_string(version);
	}
}

static char g_workdir[256];

static void test_setup(void) {
	g_section = "setup";
	strcpy(g_workdir, "/tmp/singbox-ffi-suite-XXXXXX");
	CHECK(mkdtemp(g_workdir) != NULL, "create working directory");
	expect_ok("singbox_setup", singbox_setup(g_workdir, g_workdir, g_workdir, ""));
	expect_ok("singbox_setup (repeat)", singbox_setup(g_workdir, g_workdir, g_workdir, ""));
}

static void test_check_config(void) {
	g_section = "check_config";
	expect_ok("valid config", singbox_check_config(make_config(15401, NULL)));
	expect_ok("valid config with groups", singbox_check_config(make_group_config(15402)));
	char *error = expect_error("unknown inbound type",
		singbox_check_config("{\"inbounds\":[{\"type\":\"no-such-protocol\"}]}"));
	singbox_free_string(error);
	error = expect_error("unknown outbound type",
		singbox_check_config("{\"outbounds\":[{\"type\":\"no-such-out\"}]}"));
	singbox_free_string(error);
	error = expect_error("malformed json", singbox_check_config("{not json"));
	singbox_free_string(error);
	error = expect_error("empty config", singbox_check_config(""));
	singbox_free_string(error);
	error = expect_error("bad listen port",
		singbox_check_config("{\"inbounds\":[{\"type\":\"mixed\",\"listen\":\"127.0.0.1\",\"listen_port\":-5}]}"));
	singbox_free_string(error);
}

static void test_format_config(void) {
	g_section = "format_config";
	char *formatted = NULL;
	expect_ok("format valid config", singbox_format_config(make_config(15403, NULL), &formatted));
	CHECK(formatted != NULL && strstr(formatted, "mixed-in") != NULL, "formatted config keeps inbound tag");
	CHECK(formatted != NULL && strstr(formatted, "direct-out") != NULL, "formatted config keeps outbound tag");
	singbox_free_string(formatted);
	formatted = NULL;
	char *error = expect_error("format invalid config", singbox_format_config("{\"inbounds\":{}}", &formatted));
	singbox_free_string(error);
	CHECK(formatted == NULL, "out parameter untouched on error");
	error = expect_error("format with NULL out", singbox_format_config(make_config(15404, NULL), NULL));
	singbox_free_string(error);
}

static void test_service_lifecycle(void) {
	g_section = "service_lifecycle";
	long long handle = 0;
	expect_ok("new_service", singbox_new_service(make_config(15410, NULL), &handle));
	CHECK(handle != 0, "handle is non-zero");
	expect_ok("service_start", singbox_service_start(handle));
	usleep(200 * 1000);
	expect_ok("service_close", singbox_service_close(handle));
	char *error = expect_error("close again (handle consumed)", singbox_service_close(handle));
	singbox_free_string(error);
	error = expect_error("start invalid handle", singbox_service_start(987654));
	singbox_free_string(error);
	error = expect_error("new_service with NULL out", singbox_new_service(make_config(15411, NULL), NULL));
	singbox_free_string(error);
	error = expect_error("new_service invalid config", singbox_new_service("{\"inbounds\":{}}", &handle));
	singbox_free_string(error);
}

static void test_service_cycles(void) {
	g_section = "service_cycles";
	for (int round = 0; round < 5; round++) {
		long long handle = start_service(make_config(15420 + round, NULL));
		CHECK(handle != 0, "cycle service started");
		usleep(150 * 1000);
		expect_ok("cycle service closed", singbox_service_close(handle));
	}
}

static void test_concurrent_services(void) {
	g_section = "concurrent_services";
	long long first = start_service(make_config(15430, NULL));
	long long second = start_service(make_config(15431, NULL));
	CHECK(first != 0 && second != 0 && first != second, "two services running concurrently");
	expect_ok("close first", singbox_service_close(first));
	expect_ok("close second", singbox_service_close(second));
}

static long long g_server_handle = 0;

static int start_command_server(void) {
	SingboxCommandServerHandler handler = make_server_handler();
	char *error = singbox_new_command_server(128, &handler, &g_server_handle);
	if (error != NULL) {
		fprintf(stderr, "new_command_server failed: %s\n", error);
		singbox_free_string(error);
		return 0;
	}
	error = singbox_command_server_start(g_server_handle);
	if (error != NULL) {
		fprintf(stderr, "command_server_start failed: %s\n", error);
		singbox_free_string(error);
		return 0;
	}
	return 1;
}

static void test_command_log(void) {
	g_section = "command_log";
	state_reset();
	long long service = start_service(make_config(15440, NULL));
	CHECK(service != 0, "service started");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, service));
	SingboxCommandClientHandler handler = make_client_handler();
	long long client = 0;
	expect_ok("new_command_client(log)", singbox_new_command_client(&handler, CMD_LOG, INTERVAL_MS(200), &client));
	expect_ok("connect", singbox_command_client_connect(client));
	CHECK(wait_for(state_connected, 3000), "client connected");
	expect_ok("write_message", singbox_command_server_write_message(g_server_handle, "ffi-suite-log-marker"));
	CHECK(wait_for(state_has_logs, 5000), "log batch received");
	pthread_mutex_lock(&g_state.access);
	int found_marker = strstr(g_state.last_logs, "ffi-suite-log-marker") != NULL;
	pthread_mutex_unlock(&g_state.access);
	CHECK(found_marker, "log batch contains marker message");
	expect_ok("reset_log", singbox_command_server_reset_log(g_server_handle));
	expect_ok("disconnect", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	expect_ok("close service", singbox_service_close(service));
}

static void test_command_log_history(void) {
	g_section = "command_log_history";
	state_reset();
	SingboxCommandServerHandler server_handler = make_server_handler();
	long long server = 0;
	expect_ok("new bounded log server", singbox_new_command_server(2, &server_handler, &server));
	expect_ok("write evicted log", singbox_command_server_write_message(server, "ffi-evicted-log"));
	expect_ok("write retained log 1", singbox_command_server_write_message(server, "ffi-retained-log-1"));
	expect_ok("write retained log 2", singbox_command_server_write_message(server, "ffi-retained-log-2"));
	expect_ok("start bounded log server", singbox_command_server_start(server));
	SingboxCommandClientHandler client_handler = make_client_handler();
	long long client = 0;
	expect_ok("new log history client",
		singbox_new_command_client(&client_handler, CMD_LOG, INTERVAL_MS(50), &client));
	expect_ok("connect log history client", singbox_command_client_connect(client));
	CHECK(wait_for(state_has_logs, 3000), "saved log batch received");
	pthread_mutex_lock(&g_state.access);
	int retained = strstr(g_state.last_logs, "ffi-retained-log-1") != NULL &&
		strstr(g_state.last_logs, "ffi-retained-log-2") != NULL;
	int evicted = strstr(g_state.last_logs, "ffi-evicted-log") != NULL;
	pthread_mutex_unlock(&g_state.access);
	CHECK(retained && !evicted, "maxLines retains exactly the newest log records");
	expect_ok("reset bounded log", singbox_command_server_reset_log(server));
	CHECK(wait_for(state_logs_cleared, 3000), "reset_log reaches client clear callback");
	expect_ok("disconnect log history client", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close bounded log server", singbox_command_server_close(server));
}

static void test_command_status(void) {
	g_section = "command_status";
	state_reset();
	long long service = start_service(make_config(15441, NULL));
	CHECK(service != 0, "service started");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, service));
	SingboxCommandClientHandler handler = make_client_handler();
	long long client = 0;
	expect_ok("new_command_client(status)", singbox_new_command_client(&handler, CMD_STATUS, INTERVAL_MS(200), &client));
	expect_ok("connect", singbox_command_client_connect(client));
	CHECK(wait_for(state_has_status, 5000), "status message received");
	pthread_mutex_lock(&g_state.access);
	int has_memory = strstr(g_state.last_status, "Memory") != NULL;
	int has_uplink = strstr(g_state.last_status, "Uplink") != NULL;
	pthread_mutex_unlock(&g_state.access);
	CHECK(has_memory, "status json has Memory field");
	CHECK(has_uplink, "status json has Uplink field");
	usleep(700 * 1000);
	pthread_mutex_lock(&g_state.access);
	int status_messages = g_state.status_messages;
	pthread_mutex_unlock(&g_state.access);
	CHECK(status_messages >= 2 && status_messages <= 8, "200 ms status interval has bounded callback rate");
	expect_ok("disconnect", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	expect_ok("close service", singbox_service_close(service));
}

static void test_command_group(void) {
	g_section = "command_group";
	state_reset();
	long long service = start_service(make_group_config(15442));
	CHECK(service != 0, "service started with selector group");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, service));
	SingboxCommandClientHandler handler = make_client_handler();
	long long client = 0;
	expect_ok("new_command_client(group)", singbox_new_command_client(&handler, CMD_GROUP, INTERVAL_MS(200), &client));
	expect_ok("connect", singbox_command_client_connect(client));
	CHECK(wait_for(state_has_groups, 5000), "group message received");
	pthread_mutex_lock(&g_state.access);
	int has_selector = strstr(g_state.last_groups, "selector-group") != NULL;
	pthread_mutex_unlock(&g_state.access);
	CHECK(has_selector, "groups json contains selector group tag");
	expect_ok("disconnect", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	expect_ok("close service", singbox_service_close(service));
}

static void test_command_clash_mode(void) {
	g_section = "command_clash_mode";
	state_reset();
	long long service = start_service(make_config(15443, NULL));
	CHECK(service != 0, "service started");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, service));
	SingboxCommandClientHandler handler = make_client_handler();
	long long client = 0;
	expect_ok("new_command_client(clash_mode)", singbox_new_command_client(&handler, CMD_CLASH_MODE, INTERVAL_MS(200), &client));
	expect_ok("connect", singbox_command_client_connect(client));
	wait_for(state_modes_initialized, 5000);
	pthread_mutex_lock(&g_state.access);
	printf("  clash modes: %s (current: %s) initialized=%d disconnected=%d\n",
		g_state.clash_mode_list, g_state.clash_current_mode,
		g_state.modes_initialized, g_state.disconnected);
	int clash_ok = g_state.modes_initialized > 0 || g_state.disconnected > 0;
	pthread_mutex_unlock(&g_state.access);
	CHECK(clash_ok, "clash mode stream initialized or cleanly rejected (no modes configured)");
	expect_ok("disconnect", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	expect_ok("close service", singbox_service_close(service));

	/* phase 2: config with clash_mode rules produces a real mode list */
	g_section = "command_clash_mode_list";
	state_reset();
	const char *mode_config =
		"{\"log\":{\"disabled\":true},"
		"\"inbounds\":[{\"type\":\"mixed\",\"tag\":\"mixed-in\",\"listen\":\"127.0.0.1\",\"listen_port\":15444}],"
		"\"outbounds\":[{\"type\":\"direct\",\"tag\":\"direct-out\"}],"
		"\"route\":{\"rules\":[{\"clash_mode\":\"Global\",\"outbound\":\"direct-out\"}]},"
		"\"experimental\":{\"clash_api\":{}}}";
	long long mode_service = start_service(mode_config);
	CHECK(mode_service != 0, "service with clash_mode rule started");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, mode_service));
	SingboxCommandClientHandler mode_handler = make_client_handler();
	long long mode_client = 0;
	expect_ok("new_command_client(clash_mode)", singbox_new_command_client(&mode_handler, CMD_CLASH_MODE, INTERVAL_MS(200), &mode_client));
	expect_ok("connect", singbox_command_client_connect(mode_client));
	CHECK(wait_for(state_modes_initialized, 5000), "initialize_clash_mode called");
	pthread_mutex_lock(&g_state.access);
	printf("  clash modes: %s (current: %s)\n", g_state.clash_mode_list, g_state.clash_current_mode);
	int has_global = strstr(g_state.clash_mode_list, "Global") != NULL;
	pthread_mutex_unlock(&g_state.access);
	CHECK(has_global, "mode list contains Global");
	expect_ok("disconnect", singbox_command_client_disconnect(mode_client));
	singbox_command_client_free(mode_client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	expect_ok("close service", singbox_service_close(mode_service));
}

static int http_proxy_fetch(int proxy_port, int target_port) {
	int sock = socket(AF_INET, SOCK_STREAM, 0);
	if (sock < 0) {
		return 0;
	}
	struct sockaddr_in addr = {0};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = htons(proxy_port);
	if (connect(sock, (struct sockaddr *) &addr, sizeof(addr)) < 0) {
		close(sock);
		return 0;
	}
	char request[512];
	int length = snprintf(request, sizeof(request),
		"GET http://127.0.0.1:%d/data HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nConnection: close\r\n\r\n",
		target_port, target_port);
	send(sock, request, length, 0);
	char response[4096];
	int total = 0;
	for (;;) {
		int n = recv(sock, response + total, sizeof(response) - 1 - total, 0);
		if (n <= 0) {
			break;
		}
		total += n;
		if (total >= (int) sizeof(response) - 1) {
			break;
		}
	}
	close(sock);
	response[total > 0 ? total : 0] = 0;
	return strstr(response, "FFI-PLANE-OK") != NULL;
}

static int socks5_fetch(int proxy_port, int target_port) {
	int sock = socket(AF_INET, SOCK_STREAM, 0);
	if (sock < 0) {
		return 0;
	}
	struct sockaddr_in addr = {0};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = htons(proxy_port);
	if (connect(sock, (struct sockaddr *) &addr, sizeof(addr)) < 0) {
		close(sock);
		return 0;
	}
	unsigned char greeting[3] = {0x05, 0x01, 0x00};
	send(sock, greeting, 3, 0);
	unsigned char reply[2];
	if (recv(sock, reply, 2, MSG_WAITALL) != 2 || reply[0] != 0x05 || reply[1] != 0x00) {
		close(sock);
		return 0;
	}
	unsigned char connect_request[10] = {0x05, 0x01, 0x00, 0x01, 127, 0, 0, 1, 0, 0};
	connect_request[8] = (target_port >> 8) & 0xff;
	connect_request[9] = target_port & 0xff;
	send(sock, connect_request, 10, 0);
	unsigned char connect_reply[10];
	if (recv(sock, connect_reply, 10, MSG_WAITALL) != 10 || connect_reply[1] != 0x00) {
		close(sock);
		return 0;
	}
	const char *request = "GET /data HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
	send(sock, request, strlen(request), 0);
	char response[4096];
	int total = 0;
	for (;;) {
		int n = recv(sock, response + total, sizeof(response) - 1 - total, 0);
		if (n <= 0) {
			break;
		}
		total += n;
		if (total >= (int) sizeof(response) - 1) {
			break;
		}
	}
	close(sock);
	response[total > 0 ? total : 0] = 0;
	return strstr(response, "FFI-PLANE-OK") != NULL;
}

static void test_data_plane(void) {
	g_section = "data_plane";
	echo_server server = {.port = 15450, .expected_requests = 2};
	pthread_t server_thread;
	int thread_created = pthread_create(&server_thread, NULL, echo_server_loop, &server) == 0;
	CHECK(thread_created, "create local target server thread");
	if (!thread_created) {
		return;
	}
	for (int waited = 0; waited < 100 && atomic_load(&server.ready) == 0; waited++) {
		usleep(50 * 1000);
	}
	CHECK(atomic_load(&server.ready) == 1, "local target server ready");
	long long service = start_service(make_config(15451, NULL));
	CHECK(service != 0, "proxy service started");
	CHECK(wait_for_port(15451, 8000), "proxy inbound listening");
	int http_ok = 0;
	for (int attempt = 0; attempt < 3 && !http_ok; attempt++) {
		http_ok = http_proxy_fetch(15451, 15450);
		if (!http_ok) {
			usleep(300 * 1000);
		}
	}
	CHECK(http_ok, "HTTP proxy request through mixed inbound");
	int socks_ok = 0;
	for (int attempt = 0; attempt < 3 && !socks_ok; attempt++) {
		socks_ok = socks5_fetch(15451, 15450);
		if (!socks_ok) {
			usleep(300 * 1000);
		}
	}
	CHECK(socks_ok, "SOCKS5 CONNECT through mixed inbound");
	CHECK(atomic_load(&server.served) >= 2, "target server served both requests");
	expect_ok("close service", singbox_service_close(service));
	pthread_cancel(server_thread);
	pthread_join(server_thread, NULL);
}

static void test_command_connections(void) {
	g_section = "command_connections";
	state_reset();
	echo_server server = {.port = 15460, .expected_requests = 1};
	pthread_t server_thread;
	int thread_created = pthread_create(&server_thread, NULL, echo_server_loop, &server) == 0;
	CHECK(thread_created, "create connections target server thread");
	if (!thread_created) {
		return;
	}
	for (int waited = 0; waited < 100 && atomic_load(&server.ready) == 0; waited++) {
		usleep(50 * 1000);
	}
	long long service = start_service(make_config(15461, NULL));
	CHECK(service != 0, "proxy service started");
	CHECK(wait_for_port(15461, 8000), "proxy inbound listening");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, service));
	SingboxCommandClientHandler handler = make_client_handler();
	long long client = 0;
	expect_ok("new_command_client(connections)", singbox_new_command_client(&handler, CMD_CONNECTIONS, INTERVAL_MS(200), &client));
	expect_ok("connect", singbox_command_client_connect(client));
	CHECK(wait_for(state_connected, 3000), "client connected");
	int traffic_ok = 0;
	for (int attempt = 0; attempt < 3 && !traffic_ok; attempt++) {
		traffic_ok = http_proxy_fetch(15461, 15460);
		if (!traffic_ok) {
			usleep(300 * 1000);
		}
	}
	CHECK(traffic_ok, "traffic generated through proxy");
	CHECK(wait_for(state_has_connections, 5000), "connections message received");
	CHECK(wait_for(state_connections_has_inbound, 5000), "connections json references mixed inbound");
	expect_ok("disconnect", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	expect_ok("close service", singbox_service_close(service));
	pthread_cancel(server_thread);
	pthread_join(server_thread, NULL);
}

static void test_command_power(void) {
	g_section = "command_power";
	atomic_store(&g_reload_calls, 0);
	atomic_store(&g_post_close_calls, 0);
	atomic_store(&g_reload_error, NULL);
	long long service = start_service(make_config(15470, NULL));
	CHECK(service != 0, "service started");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, service));
	SingboxCommandClientHandler handler = make_client_handler();
	long long client = 0;
	expect_ok("new_command_client(log)", singbox_new_command_client(&handler, CMD_LOG, INTERVAL_MS(200), &client));
	expect_ok("connect", singbox_command_client_connect(client));
	CHECK(wait_for(state_connected, 3000), "client connected");
	expect_ok("client service_reload", singbox_command_client_service_reload(client));
	CHECK(atomic_load(&g_reload_calls) == 1, "server reload callback invoked");
	atomic_store(&g_reload_error, "reload rejected by ffi test");
	char *error = expect_error("client service_reload with injected error",
		singbox_command_client_service_reload(client));
	singbox_free_string(error);
	CHECK(atomic_load(&g_reload_calls) == 2, "reload callback invoked again");
	atomic_store(&g_reload_error, NULL);
	expect_ok("client service_close", singbox_command_client_service_close(client));
	CHECK(atomic_load(&g_post_close_calls) >= 1, "post_service_close callback invoked");
	expect_ok("disconnect", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	error = expect_error("remote close consumes service handle", singbox_service_close(service));
	singbox_free_string(error);
}

static void test_system_proxy(void) {
	g_section = "system_proxy";
	atomic_store(&g_proxy_set_calls, 0);
	atomic_store(&g_proxy_last_enabled, -1);
	atomic_store(&g_proxy_error, NULL);
	long long service = start_service(make_config(15471, NULL));
	CHECK(service != 0, "service started");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, service));
	SingboxCommandClientHandler handler = make_client_handler();
	long long client = 0;
	expect_ok("new_command_client(log)", singbox_new_command_client(&handler, CMD_LOG, INTERVAL_MS(200), &client));
	expect_ok("connect", singbox_command_client_connect(client));
	char *status_json = NULL;
	expect_ok("get_system_proxy_status", singbox_command_client_get_system_proxy_status(client, &status_json));
	CHECK(status_json != NULL && strstr(status_json, "Available") != NULL, "status json has Available field");
	if (status_json) {
		printf("  system proxy status: %s\n", status_json);
		singbox_free_string(status_json);
	}
	expect_ok("set_system_proxy_enabled", singbox_command_client_set_system_proxy_enabled(client, 1));
	CHECK(atomic_load(&g_proxy_set_calls) == 1, "server set_system_proxy callback invoked");
	CHECK(atomic_load(&g_proxy_last_enabled) == 1, "system proxy enabled value preserved");
	atomic_store(&g_proxy_error, "proxy rejected by ffi test");
	char *error = expect_error("set_system_proxy_enabled callback error",
		singbox_command_client_set_system_proxy_enabled(client, 0));
	singbox_free_string(error);
	CHECK(atomic_load(&g_proxy_last_enabled) == 0, "system proxy disabled value preserved");
	expect_ok("disconnect", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	expect_ok("close service", singbox_service_close(service));
}

static void test_error_paths(void) {
	g_section = "error_paths";
	char *error = NULL;
	char *const pointer_sentinel = (char *) (uintptr_t) 1;
	char *output = pointer_sentinel;
	long long handle = INT64_MIN;

	error = expect_error("setup NULL base path", singbox_setup(NULL, g_workdir, g_workdir, ""));
	singbox_free_string(error);
	error = expect_error("format_config NULL config", singbox_format_config(NULL, &output));
	singbox_free_string(error);
	CHECK(output == pointer_sentinel, "format output untouched for NULL config");
	error = expect_error("format_config malformed config", singbox_format_config("{", &output));
	singbox_free_string(error);
	CHECK(output == pointer_sentinel, "format output untouched for malformed config");
	error = expect_error("new_service NULL config", singbox_new_service(NULL, &handle));
	singbox_free_string(error);
	CHECK(handle == INT64_MIN, "service handle untouched for NULL config");
	error = expect_error("new_service malformed config", singbox_new_service("{", &handle));
	singbox_free_string(error);
	CHECK(handle == INT64_MIN, "service handle untouched for malformed config");

	error = expect_error("new_command_server NULL handler", singbox_new_command_server(10, NULL, &handle));
	singbox_free_string(error);
	CHECK(handle == INT64_MIN, "server handle untouched for NULL handler");
	SingboxCommandServerHandler server_handler = make_server_handler();
	error = expect_error("new_command_server NULL out", singbox_new_command_server(10, &server_handler, NULL));
	singbox_free_string(error);
	error = expect_error("new_command_server negative max lines", singbox_new_command_server(-1, &server_handler, &handle));
	singbox_free_string(error);
	CHECK(handle == INT64_MIN, "server handle untouched for invalid max lines");
	error = expect_error("new_command_server NULL out after validation", singbox_new_command_server(10, &server_handler, NULL));
	singbox_free_string(error);
	SingboxCommandClientHandler client_handler = make_client_handler();
	error = expect_error("new_command_client NULL handler",
		singbox_new_command_client(NULL, CMD_LOG, INTERVAL_MS(100), &handle));
	singbox_free_string(error);
	CHECK(handle == INT64_MIN, "client handle untouched for NULL handler");
	error = expect_error("new_command_client invalid command",
		singbox_new_command_client(&client_handler, -1, INTERVAL_MS(100), &handle));
	singbox_free_string(error);
	CHECK(handle == INT64_MIN, "client handle untouched for invalid command");
	error = expect_error("new_command_client command above range",
		singbox_new_command_client(&client_handler, CMD_GET_DEPRECATED_NOTES + 1, INTERVAL_MS(100), &handle));
	singbox_free_string(error);
	error = expect_error("new_command_client NULL out",
		singbox_new_command_client(&client_handler, CMD_LOG, INTERVAL_MS(100), NULL));
	singbox_free_string(error);
	error = expect_error("new status client zero interval",
		singbox_new_command_client(&client_handler, CMD_STATUS, 0, &handle));
	singbox_free_string(error);
	error = expect_error("new connections client negative interval",
		singbox_new_command_client(&client_handler, CMD_CONNECTIONS, -1, &handle));
	singbox_free_string(error);
	CHECK(handle == INT64_MIN, "client handle untouched for invalid intervals");

	const long long invalid = INT64_MAX;
	error = expect_error("service_start invalid handle", singbox_service_start(invalid));
	singbox_free_string(error);
	error = expect_error("service_close invalid handle", singbox_service_close(invalid));
	singbox_free_string(error);
	error = expect_error("server_start invalid handle", singbox_command_server_start(invalid));
	singbox_free_string(error);
	error = expect_error("server_set_service invalid handle", singbox_command_server_set_service(invalid, 0));
	singbox_free_string(error);
	error = expect_error("server_write_message invalid handle", singbox_command_server_write_message(invalid, "x"));
	singbox_free_string(error);
	error = expect_error("server_reset_log invalid handle", singbox_command_server_reset_log(invalid));
	singbox_free_string(error);
	error = expect_error("server_close invalid handle", singbox_command_server_close(invalid));
	singbox_free_string(error);
	error = expect_error("client_connect invalid handle", singbox_command_client_connect(invalid));
	singbox_free_string(error);
	error = expect_error("client_disconnect invalid handle", singbox_command_client_disconnect(invalid));
	singbox_free_string(error);
	error = expect_error("client_service_reload invalid handle", singbox_command_client_service_reload(invalid));
	singbox_free_string(error);
	error = expect_error("client_service_close invalid handle", singbox_command_client_service_close(invalid));
	singbox_free_string(error);
	error = expect_error("client_get_proxy_status invalid handle",
		singbox_command_client_get_system_proxy_status(invalid, &output));
	singbox_free_string(error);
	CHECK(output == pointer_sentinel, "proxy status output untouched on error");
	error = expect_error("client_get_proxy_status NULL out",
		singbox_command_client_get_system_proxy_status(invalid, NULL));
	singbox_free_string(error);
	error = expect_error("client_set_proxy invalid handle",
		singbox_command_client_set_system_proxy_enabled(invalid, 1));
	singbox_free_string(error);
	error = expect_error("check_config NULL", singbox_check_config(NULL));
	singbox_free_string(error);

	handle = 0;
	expect_ok("new server for argument checks", singbox_new_command_server(0, &server_handler, &handle));
	error = expect_error("set_service invalid service handle", singbox_command_server_set_service(handle, invalid));
	singbox_free_string(error);
	error = expect_error("write_message NULL", singbox_command_server_write_message(handle, NULL));
	singbox_free_string(error);
	expect_ok("close unstarted server", singbox_command_server_close(handle));

	singbox_free_string(NULL);
	singbox_command_client_free(invalid);
	singbox_command_client_free(0);
	CHECK(1, "NULL string and unknown client handles free safely");
}

static void test_handler_contracts(void) {
	g_section = "handler_contracts";
	handler_probe server_probe = {.magic = PROBE_MAGIC};
	SingboxCommandServerHandler server_handler = {
		.user_data = &server_probe,
		.service_reload = probe_service_reload,
		.get_system_proxy_status = probe_get_system_proxy_status,
		.set_system_proxy_enabled = probe_set_system_proxy_enabled,
	};
	long long server = 0;
	expect_ok("new server with probe handler", singbox_new_command_server(16, &server_handler, &server));
	memset(&server_handler, 0, sizeof(server_handler));
	expect_ok("start server after source handler mutation", singbox_command_server_start(server));

	handler_probe client_probe = {.magic = PROBE_MAGIC};
	SingboxCommandClientHandler client_handler = {
		.user_data = &client_probe,
		.connected = probe_connected,
	};
	long long client = 0;
	expect_ok("new client with probe handler",
		singbox_new_command_client(&client_handler, CMD_LOG, INTERVAL_MS(50), &client));
	memset(&client_handler, 0, sizeof(client_handler));
	expect_ok("connect after source handler mutation", singbox_command_client_connect(client));
	for (int elapsed = 0; elapsed < 2000 && atomic_load(&client_probe.connected) == 0; elapsed += 20) {
		usleep(20 * 1000);
	}
	CHECK(atomic_load(&client_probe.connected) == 1, "copied client handler receives user_data");
	expect_ok("reload through copied server handler", singbox_command_client_service_reload(client));
	CHECK(atomic_load(&server_probe.reloads) == 1, "copied server reload callback receives user_data");
	char *status_json = NULL;
	expect_ok("proxy status through copied handler",
		singbox_command_client_get_system_proxy_status(client, &status_json));
	CHECK(status_json != NULL && strstr(status_json, "\"Available\":true") != NULL &&
		strstr(status_json, "\"Enabled\":true") != NULL,
		"copied proxy callback returns both booleans");
	singbox_free_string(status_json);
	expect_ok("proxy set through copied handler", singbox_command_client_set_system_proxy_enabled(client, 1));
	CHECK(atomic_load(&server_probe.proxy_gets) == 1 && atomic_load(&server_probe.proxy_sets) == 1,
		"copied proxy callbacks receive user_data and value");
	CHECK(atomic_load(&server_probe.bad_user_data) == 0 && atomic_load(&client_probe.bad_user_data) == 0,
		"all callbacks preserve exact user_data pointers");
	expect_ok("disconnect probe client", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close probe server", singbox_command_server_close(server));
}

static void test_null_callback_tables(void) {
	g_section = "null_callback_tables";
	SingboxCommandServerHandler server_handler = {0};
	long long server = 0;
	expect_ok("new zero-callback server", singbox_new_command_server(0, &server_handler, &server));
	expect_ok("start zero-callback server", singbox_command_server_start(server));
	SingboxCommandClientHandler client_handler = {0};
	long long client = 0;
	expect_ok("new zero-callback client",
		singbox_new_command_client(&client_handler, CMD_LOG, INTERVAL_MS(50), &client));
	expect_ok("connect zero-callback client", singbox_command_client_connect(client));
	expect_ok("write with zero callbacks", singbox_command_server_write_message(server, "ignored"));
	expect_ok("missing reload callback is a no-op", singbox_command_client_service_reload(client));
	char *status_json = NULL;
	expect_ok("missing proxy callback returns unavailable",
		singbox_command_client_get_system_proxy_status(client, &status_json));
	CHECK(status_json != NULL && strstr(status_json, "\"Available\":false") != NULL,
		"zero callback proxy status has deterministic default");
	singbox_free_string(status_json);
	expect_ok("missing proxy setter is a no-op", singbox_command_client_set_system_proxy_enabled(client, 1));
	char *error = expect_error("service close without attached service",
		singbox_command_client_service_close(client));
	singbox_free_string(error);
	expect_ok("disconnect zero-callback client", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close zero-callback server", singbox_command_server_close(server));
}

static void test_free_connected_client(void) {
	g_section = "free_connected_client";
	SingboxCommandServerHandler server_handler = {0};
	long long server = 0;
	expect_ok("new server", singbox_new_command_server(0, &server_handler, &server));
	expect_ok("start server", singbox_command_server_start(server));
	handler_probe probe = {.magic = PROBE_MAGIC};
	SingboxCommandClientHandler client_handler = {
		.user_data = &probe,
		.connected = probe_connected,
		.write_status = probe_write_status,
	};
	long long client = 0;
	expect_ok("new live status client",
		singbox_new_command_client(&client_handler, CMD_STATUS, INTERVAL_MS(50), &client));
	expect_ok("connect live status client", singbox_command_client_connect(client));
	for (int elapsed = 0; elapsed < 3000 && atomic_load(&probe.statuses) < 2; elapsed += 20) {
		usleep(20 * 1000);
	}
	CHECK(atomic_load(&probe.statuses) >= 2, "live client receives status callbacks");
	singbox_command_client_free(client);
	int callbacks_after_free = atomic_load(&probe.statuses);
	usleep(250 * 1000);
	CHECK(atomic_load(&probe.statuses) == callbacks_after_free, "free disconnects and quiesces callbacks");
	char *error = expect_error("freed client handle is invalid", singbox_command_client_disconnect(client));
	singbox_free_string(error);
	expect_ok("close server", singbox_command_server_close(server));
}

static void test_close_server_with_client(void) {
	g_section = "close_server_with_client";
	SingboxCommandServerHandler server_handler = {0};
	long long server = 0;
	expect_ok("new server", singbox_new_command_server(0, &server_handler, &server));
	expect_ok("start server", singbox_command_server_start(server));
	handler_probe probe = {.magic = PROBE_MAGIC};
	SingboxCommandClientHandler client_handler = {
		.user_data = &probe,
		.connected = probe_connected,
		.disconnected = probe_disconnected,
		.write_status = probe_write_status,
	};
	long long client = 0;
	expect_ok("new status client",
		singbox_new_command_client(&client_handler, CMD_STATUS, INTERVAL_MS(50), &client));
	expect_ok("connect status client", singbox_command_client_connect(client));
	for (int elapsed = 0; elapsed < 3000 && atomic_load(&probe.statuses) < 2; elapsed += 20) {
		usleep(20 * 1000);
	}
	CHECK(atomic_load(&probe.statuses) >= 2, "status stream active before server close");
	expect_ok("close server with active stream", singbox_command_server_close(server));
	for (int elapsed = 0; elapsed < 3000 && atomic_load(&probe.disconnected) == 0; elapsed += 20) {
		usleep(20 * 1000);
	}
	CHECK(atomic_load(&probe.disconnected) == 1, "server close disconnects active client");
	int callbacks_after_close = atomic_load(&probe.statuses);
	usleep(200 * 1000);
	CHECK(atomic_load(&probe.statuses) == callbacks_after_close, "server close stops stream callbacks");
	singbox_command_client_free(client);
}

static void test_handle_types(void) {
	g_section = "handle_types";
	long long service = 0;
	expect_ok("new unstarted service", singbox_new_service(make_config(15475, NULL), &service));
	SingboxCommandServerHandler server_handler = {0};
	long long server = 0;
	expect_ok("new unstarted server", singbox_new_command_server(0, &server_handler, &server));
	SingboxCommandClientHandler client_handler = {0};
	long long client = 0;
	expect_ok("new unconnected client",
		singbox_new_command_client(&client_handler, CMD_LOG, INTERVAL_MS(50), &client));
	CHECK(service != server && service != client && server != client, "opaque handles are globally unique");
	char *error = expect_error("service handle rejected by server API", singbox_command_server_reset_log(service));
	singbox_free_string(error);
	error = expect_error("server handle rejected by client API", singbox_command_client_disconnect(server));
	singbox_free_string(error);
	error = expect_error("client handle rejected by service API", singbox_service_start(client));
	singbox_free_string(error);
	expect_ok("close unstarted service", singbox_service_close(service));
	expect_ok("close unstarted server", singbox_command_server_close(server));
	singbox_command_client_free(client);
}

typedef struct {
	atomic_int *start;
	long long handle;
	char *error;
} close_race_call;

static void *service_close_worker(void *argument) {
	close_race_call *call = argument;
	while (atomic_load(call->start) == 0) {
		sched_yield();
	}
	call->error = singbox_service_close(call->handle);
	return NULL;
}

static void test_concurrent_close(void) {
	g_section = "concurrent_close";
	long long service = start_service(make_config(15476, NULL));
	CHECK(service != 0, "service started");
	atomic_int start = 0;
	close_race_call calls[2] = {
		{.start = &start, .handle = service},
		{.start = &start, .handle = service},
	};
	pthread_t threads[2];
	int first_created = pthread_create(&threads[0], NULL, service_close_worker, &calls[0]) == 0;
	int second_created = pthread_create(&threads[1], NULL, service_close_worker, &calls[1]) == 0;
	CHECK(first_created && second_created, "create simultaneous close workers");
	atomic_store(&start, 1);
	if (first_created) {
		pthread_join(threads[0], NULL);
	}
	if (second_created) {
		pthread_join(threads[1], NULL);
	}
	if (!first_created && !second_created) {
		calls[0].error = singbox_service_close(service);
	}
	int success_count = (calls[0].error == NULL) + (calls[1].error == NULL);
	if (first_created && second_created) {
		CHECK(success_count == 1, "exactly one simultaneous close consumes the handle");
	}
	for (int index = 0; index < 2; index++) {
		if (calls[index].error != NULL) {
			CHECK(calls[index].error[0] != 0, "losing close returns a non-empty error");
			singbox_free_string(calls[index].error);
		}
	}
}

static void *check_config_worker(void *argument) {
	(void) argument;
	for (int iteration = 0; iteration < 100; iteration++) {
		char *error = singbox_check_config(make_config(15480 + (iteration % 4), NULL));
		if (error != NULL) {
			singbox_free_string(error);
			return (void *) 1;
		}
		char *formatted = NULL;
		error = singbox_format_config(make_config(15480 + (iteration % 4), NULL), &formatted);
		if (error != NULL || formatted == NULL) {
			singbox_free_string(error);
			return (void *) 1;
		}
		singbox_free_string(formatted);
	}
	return NULL;
}

static void test_thread_stress(void) {
	g_section = "thread_stress";
	pthread_t threads[8];
	int created = 0;
	for (int index = 0; index < 8; index++) {
		if (pthread_create(&threads[index], NULL, check_config_worker, NULL) != 0) {
			break;
		}
		created++;
	}
	CHECK(created == 8, "create 8 config workers");
	int failed = 0;
	for (int index = 0; index < created; index++) {
		void *result = NULL;
		pthread_join(threads[index], &result);
		if (result != NULL) {
			failed = 1;
		}
	}
	CHECK(!failed, "8 threads x 100 check/format iterations");
}

static void test_soak(void) {
	g_section = "soak";
	const char *seconds_env = getenv("FFI_SOAK_SECONDS");
	int seconds = seconds_env ? atoi(seconds_env) : 10;
	if (seconds <= 0) {
		seconds = 10;
	}
	long long service = start_service(make_config(15490, NULL));
	CHECK(service != 0, "soak service started");
	CHECK(start_command_server(), "command server started");
	expect_ok("set_service", singbox_command_server_set_service(g_server_handle, service));
	SingboxCommandClientHandler handler = make_client_handler();
	long long client = 0;
	expect_ok("new_command_client(status)", singbox_new_command_client(&handler, CMD_STATUS, INTERVAL_MS(500), &client));
	expect_ok("connect", singbox_command_client_connect(client));
	long long rss_before = rss_kb();
	long long iterations = 0;
	int operation_failed = 0;
	for (int elapsed = 0; elapsed < seconds; elapsed++) {
		for (int burst = 0; burst < 50; burst++) {
			char *error = singbox_check_config(make_config(15491, NULL));
			if (error != NULL) {
				operation_failed = 1;
				singbox_free_string(error);
			}
			char *version = singbox_version();
			if (version == NULL || version[0] == 0) {
				operation_failed = 1;
			}
			singbox_free_string(version);
			iterations++;
		}
		sleep(1);
	}
	long long rss_after = rss_kb();
	printf("  soak: %lld iterations in %ds, RSS %lld kB -> %lld kB\n",
		iterations, seconds, rss_before, rss_after);
	CHECK(rss_before > 0 && rss_after > 0, "RSS sampled");
	CHECK(!operation_failed, "all soak operations succeeded");
	CHECK(rss_after - rss_before < 100 * 1024, "RSS growth below 100 MB during soak");
	pthread_mutex_lock(&g_state.access);
	int received_status = g_state.status_messages > 0;
	pthread_mutex_unlock(&g_state.access);
	CHECK(received_status, "status stream alive during soak");
	expect_ok("disconnect", singbox_command_client_disconnect(client));
	singbox_command_client_free(client);
	expect_ok("close server", singbox_command_server_close(g_server_handle));
	expect_ok("close service", singbox_service_close(service));
}

int main(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	pthread_mutex_init(&g_state.access, NULL);
	test_meta();
	test_setup();
	test_check_config();
	test_format_config();
	test_service_lifecycle();
	test_service_cycles();
	test_concurrent_services();
	test_command_log();
	test_command_log_history();
	test_command_status();
	test_command_group();
	test_command_clash_mode();
	test_data_plane();
	test_command_connections();
	test_command_power();
	test_system_proxy();
	test_error_paths();
	test_handler_contracts();
	test_null_callback_tables();
	test_free_connected_client();
	test_close_server_with_client();
	test_handle_types();
	test_concurrent_close();
	test_thread_stress();
	test_soak();
	printf("\n%d checks, %d failures\n", g_checks, g_failures);
	if (g_failures > 0) {
		return 1;
	}
	printf("ALL SUITE CHECKS PASSED\n");
	return 0;
}
