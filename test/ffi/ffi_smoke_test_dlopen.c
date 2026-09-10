#include <dlfcn.h>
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
			fprintf(stderr, "FAIL: %s\n", message); \
		} else { \
			printf("ok: %s\n", message); \
		} \
	} while (0)

int main(int argc, char **argv) {
	const char *library_path = argc > 1 ? argv[1] : "libsingbox-arm64-musl.so";
	void *library = dlopen(library_path, RTLD_NOW | RTLD_GLOBAL);
	if (library == NULL) {
		fprintf(stderr, "dlopen failed: %s\n", dlerror());
		return 1;
	}
	printf("ok: dlopen %s\n", library_path);

	char *(*version)(void) = dlsym(library, "singbox_version");
	char *(*setup)(char *, char *, char *, char *) = dlsym(library, "singbox_setup");
	char *(*check_config)(char *) = dlsym(library, "singbox_check_config");
	char *(*new_service)(char *, long long *) = dlsym(library, "singbox_new_service");
	char *(*service_start)(long long) = dlsym(library, "singbox_service_start");
	char *(*service_close)(long long) = dlsym(library, "singbox_service_close");
	void (*free_string)(char *) = dlsym(library, "singbox_free_string");
	CHECK(version && setup && check_config && new_service && service_start && service_close && free_string,
	      "all symbols resolved");

	char *version_value = version();
	CHECK(version_value != NULL && strlen(version_value) > 0, "singbox_version returns value");
	printf("version: %s\n", version_value);
	free_string(version_value);

	char workdir_template[] = "/tmp/singbox-ffi-musl-XXXXXX";
	char *workdir = mkdtemp(workdir_template);
	CHECK(workdir != NULL, "create working directory");

	char *setup_error = setup(workdir, workdir, workdir, "");
	CHECK(setup_error == NULL, "singbox_setup succeeds");
	free_string(setup_error);

	char *config =
		"{\"log\":{\"disabled\":false,\"level\":\"info\"},"
		"\"inbounds\":[{\"type\":\"mixed\",\"tag\":\"mixed-in\",\"listen\":\"127.0.0.1\",\"listen_port\":15301}],"
		"\"outbounds\":[{\"type\":\"direct\",\"tag\":\"direct-out\"}],"
		"\"experimental\":{\"clash_api\":{}}}";
	char *check_error = check_config(config);
	CHECK(check_error == NULL, "singbox_check_config succeeds");
	free_string(check_error);

	long long service_handle = 0;
	char *new_error = new_service(config, &service_handle);
	CHECK(new_error == NULL && service_handle != 0, "singbox_new_service succeeds");
	free_string(new_error);

	char *start_error = service_start(service_handle);
	CHECK(start_error == NULL, "singbox_service_start succeeds");
	free_string(start_error);

	sleep(1);

	char *close_error = service_close(service_handle);
	CHECK(close_error == NULL, "singbox_service_close succeeds");
	free_string(close_error);

	if (failures > 0) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	printf("all musl checks passed\n");
	return 0;
}
