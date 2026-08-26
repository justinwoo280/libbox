#include <cstddef>
#include <type_traits>

#include "singbox.h"

static_assert(sizeof(long long) == 8, "FFI handles require 64-bit long long");
static_assert(std::is_standard_layout<SingboxCommandServerHandler>::value, "server handler must use C layout");
static_assert(std::is_standard_layout<SingboxCommandClientHandler>::value, "client handler must use C layout");

int main() {
	SingboxCommandServerHandler server{};
	SingboxCommandClientHandler client{};
	return server.user_data != nullptr || client.user_data != nullptr;
}
