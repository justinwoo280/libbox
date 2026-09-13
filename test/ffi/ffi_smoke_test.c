#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "singbox.h"

static int failures = 0;

#define CHECK(cond, message) \
	do { \
		if (!(cond)) { \
			failures++; \
			fprintf(stderr, "FAIL: %s (%s:%d)\n", message, __FILE__, __LINE__); \
		} else { \
			printf("ok: %s\n", message); \
		} \
	} while (0)

static void report_error(const char *operation, char *error) {
	if (error != NULL) {
		failures++;
		fprintf(stderr, "FAIL: %s: %s\n", operation, error);
		singbox_free_string(error);
	} else {
		printf("ok: %s\n", operation);
	}
}

static void on_connected(void *user_data) {
	(*(int *) user_data)++;
	printf("callback: connected\n");
}

static void on_disconnected(void *user_data, const char *message) {
	printf("callback: disconnected: %s\n", message);
}

static void on_write_logs(void *user_data, const char *messages_json) {
	printf("callback: logs: %.200s\n", messages_json);
}

static void on_write_status(void *user_data, const char *status_json) {
	printf("callback: status: %.200s\n", status_json);
}

int main(void) {
	char *version = singbox_version();
	CHECK(version != NULL && strlen(version) > 0, "singbox_version returns value");
	printf("version: %s\n", version);
	singbox_free_string(version);

	char workdir_template[] = "/tmp/singbox-ffi-test-XXXXXX";
	char *workdir = mkdtemp(workdir_template);
	CHECK(workdir != NULL, "create working directory");

	report_error("singbox_setup", singbox_setup(workdir, workdir, workdir, ""));

	char *valid_config =
		"{\"log\":{\"disabled\":false,\"level\":\"info\"},"
		"\"inbounds\":[{\"type\":\"mixed\",\"tag\":\"mixed-in\",\"listen\":\"127.0.0.1\",\"listen_port\":15300}],"
		"\"outbounds\":[{\"type\":\"direct\",\"tag\":\"direct-out\"}],"
		"\"experimental\":{\"clash_api\":{}}}";
	char *invalid_config = "{\"inbounds\":[{\"type\":\"unknown-protocol\"}]}";

	report_error("singbox_check_config (valid)", singbox_check_config(valid_config));

	char *check_error = singbox_check_config(invalid_config);
	CHECK(check_error != NULL, "singbox_check_config rejects invalid config");
	if (check_error != NULL) {
		printf("expected error: %.120s\n", check_error);
		singbox_free_string(check_error);
	}

	char *formatted = NULL;
	report_error("singbox_format_config", singbox_format_config(valid_config, &formatted));
	CHECK(formatted != NULL && strstr(formatted, "mixed-in") != NULL, "formatted config contains inbound tag");
	singbox_free_string(formatted);

	long long service_handle = 0;
	report_error("singbox_new_service", singbox_new_service(valid_config, &service_handle));
	CHECK(service_handle != 0, "service handle returned");

	int connected_count = 0;
	SingboxCommandClientHandler client_handler = {
		.user_data = &connected_count,
		.connected = on_connected,
		.disconnected = on_disconnected,
		.write_logs = on_write_logs,
		.write_status = on_write_status,
	};

	long long server_handle = 0;
	char *null_handler_error = singbox_new_command_server(100, NULL, &server_handle);
	CHECK(null_handler_error != NULL && server_handle == 0, "command server rejects NULL handler");
	singbox_free_string(null_handler_error);

	SingboxCommandServerHandler server_handler = {0};
	report_error("singbox_new_command_server", singbox_new_command_server(100, &server_handler, &server_handle));
	report_error("singbox_command_server_set_service", singbox_command_server_set_service(server_handle, service_handle));
	report_error("singbox_command_server_start", singbox_command_server_start(server_handle));
	report_error("singbox_command_server_write_message", singbox_command_server_write_message(server_handle, "hello from ffi test"));

	report_error("singbox_service_start", singbox_service_start(service_handle));

	long long client_handle = 0;
	/* CommandLog = 0, status interval 100ms */
	report_error("singbox_new_command_client", singbox_new_command_client(&client_handler, 0, 100, &client_handle));
	report_error("singbox_command_client_connect", singbox_command_client_connect(client_handle));
	sleep(2);
	CHECK(connected_count > 0, "command client received connected callback");

	report_error("singbox_command_client_disconnect", singbox_command_client_disconnect(client_handle));
	singbox_command_client_free(client_handle);

	report_error("singbox_command_server_close", singbox_command_server_close(server_handle));
	report_error("singbox_service_close", singbox_service_close(service_handle));

	char *invalid_handle_error = singbox_service_start(9999);
	CHECK(invalid_handle_error != NULL, "invalid handle returns error");
	singbox_free_string(invalid_handle_error);

	if (failures > 0) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	printf("all checks passed\n");
	return 0;
}
