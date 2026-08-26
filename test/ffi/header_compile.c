#include <stddef.h>

#include "singbox.h"

_Static_assert(sizeof(long long) == 8, "FFI handles require 64-bit long long");
_Static_assert(offsetof(SingboxCommandServerHandler, user_data) == 0, "server user_data must be first");
_Static_assert(offsetof(SingboxCommandClientHandler, user_data) == 0, "client user_data must be first");

int main(void) {
	SingboxCommandServerHandler server = {0};
	SingboxCommandClientHandler client = {0};
	long long handle = 0;
	return server.user_data != NULL || client.user_data != NULL || handle != 0;
}
