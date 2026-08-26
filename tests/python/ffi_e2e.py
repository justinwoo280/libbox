#!/usr/bin/env python3
import argparse
import ctypes
import json
import os
import socket
import tempfile
import threading
import time


SERVER_RELOAD = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)
SERVER_POST_CLOSE = ctypes.CFUNCTYPE(None, ctypes.c_void_p)
SERVER_GET_PROXY = ctypes.CFUNCTYPE(
    None, ctypes.c_void_p, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int)
)
SERVER_SET_PROXY = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int)

CLIENT_CONNECTED = ctypes.CFUNCTYPE(None, ctypes.c_void_p)
CLIENT_DISCONNECTED = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p)
CLIENT_CLEAR_LOGS = ctypes.CFUNCTYPE(None, ctypes.c_void_p)
CLIENT_WRITE_LOGS = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p)
CLIENT_WRITE_STATUS = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p)
CLIENT_WRITE_GROUPS = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p)
CLIENT_INITIALIZE_MODE = ctypes.CFUNCTYPE(
    None, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p
)
CLIENT_UPDATE_MODE = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p)
CLIENT_WRITE_CONNECTIONS = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p)


class CommandServerHandler(ctypes.Structure):
    _fields_ = [
        ("user_data", ctypes.c_void_p),
        ("service_reload", SERVER_RELOAD),
        ("post_service_close", SERVER_POST_CLOSE),
        ("get_system_proxy_status", SERVER_GET_PROXY),
        ("set_system_proxy_enabled", SERVER_SET_PROXY),
    ]


class CommandClientHandler(ctypes.Structure):
    _fields_ = [
        ("user_data", ctypes.c_void_p),
        ("connected", CLIENT_CONNECTED),
        ("disconnected", CLIENT_DISCONNECTED),
        ("clear_logs", CLIENT_CLEAR_LOGS),
        ("write_logs", CLIENT_WRITE_LOGS),
        ("write_status", CLIENT_WRITE_STATUS),
        ("write_groups", CLIENT_WRITE_GROUPS),
        ("initialize_clash_mode", CLIENT_INITIALIZE_MODE),
        ("update_clash_mode", CLIENT_UPDATE_MODE),
        ("write_connections", CLIENT_WRITE_CONNECTIONS),
    ]


def free_port():
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


def configure_library(lib):
    pointer = ctypes.c_void_p
    handle = ctypes.c_longlong

    lib.singbox_free_string.argtypes = [pointer]
    lib.singbox_free_string.restype = None
    lib.singbox_version.argtypes = []
    lib.singbox_version.restype = pointer
    lib.singbox_setup.argtypes = [
        ctypes.c_char_p,
        ctypes.c_char_p,
        ctypes.c_char_p,
        ctypes.c_char_p,
    ]
    lib.singbox_setup.restype = pointer
    lib.singbox_new_service.argtypes = [ctypes.c_char_p, ctypes.POINTER(handle)]
    lib.singbox_new_service.restype = pointer
    lib.singbox_service_start.argtypes = [handle]
    lib.singbox_service_start.restype = pointer
    lib.singbox_service_close.argtypes = [handle]
    lib.singbox_service_close.restype = pointer
    lib.singbox_new_command_server.argtypes = [
        ctypes.c_int,
        ctypes.POINTER(CommandServerHandler),
        ctypes.POINTER(handle),
    ]
    lib.singbox_new_command_server.restype = pointer
    lib.singbox_command_server_start.argtypes = [handle]
    lib.singbox_command_server_start.restype = pointer
    lib.singbox_command_server_set_service.argtypes = [handle, handle]
    lib.singbox_command_server_set_service.restype = pointer
    lib.singbox_command_server_write_message.argtypes = [handle, ctypes.c_char_p]
    lib.singbox_command_server_write_message.restype = pointer
    lib.singbox_command_server_close.argtypes = [handle]
    lib.singbox_command_server_close.restype = pointer
    lib.singbox_new_command_client.argtypes = [
        ctypes.POINTER(CommandClientHandler),
        ctypes.c_int,
        ctypes.c_longlong,
        ctypes.POINTER(handle),
    ]
    lib.singbox_new_command_client.restype = pointer
    lib.singbox_command_client_connect.argtypes = [handle]
    lib.singbox_command_client_connect.restype = pointer
    lib.singbox_command_client_disconnect.argtypes = [handle]
    lib.singbox_command_client_disconnect.restype = pointer
    lib.singbox_command_client_free.argtypes = [handle]
    lib.singbox_command_client_free.restype = None


def take_string(lib, pointer):
    if not pointer:
        return None
    value = ctypes.string_at(pointer).decode("utf-8", "replace")
    lib.singbox_free_string(pointer)
    return value


def expect_ok(lib, operation, pointer):
    message = take_string(lib, pointer)
    if message is not None:
        raise RuntimeError(f"{operation}: {message}")


def http_via_mixed_proxy(port):
    request = (
        b"GET http://example.com/ HTTP/1.1\r\n"
        b"Host: example.com\r\n"
        b"Connection: close\r\n\r\n"
    )
    last_error = None
    for _ in range(3):
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=15) as sock:
                sock.sendall(request)
                chunks = []
                while sum(map(len, chunks)) < 65536:
                    chunk = sock.recv(8192)
                    if not chunk:
                        break
                    chunks.append(chunk)
            response = b"".join(chunks)
            first_line = response.split(b"\r\n", 1)[0]
            fields = first_line.split()
            if len(fields) < 2 or not fields[0].startswith(b"HTTP/"):
                raise RuntimeError(f"invalid proxy response: {first_line!r}")
            status = int(fields[1])
            if not 200 <= status < 400:
                raise RuntimeError(f"external request returned HTTP {status}")
            return status, len(response), first_line.decode("ascii", "replace")
        except (OSError, RuntimeError) as error:
            last_error = error
            time.sleep(1)
    raise RuntimeError(f"external proxy request failed: {last_error}")


def run(loader_name, library_path):
    lib = ctypes.CDLL(library_path, mode=ctypes.RTLD_GLOBAL)
    configure_library(lib)

    connected = threading.Event()
    log_received = threading.Event()
    disconnect_message = []
    marker = "python-ffi-real-egress"

    @SERVER_RELOAD
    def service_reload(_user_data):
        return None

    @SERVER_POST_CLOSE
    def post_service_close(_user_data):
        return None

    @SERVER_GET_PROXY
    def get_system_proxy(_user_data, available, enabled):
        available[0] = 0
        enabled[0] = 0

    @SERVER_SET_PROXY
    def set_system_proxy(_user_data, _enabled):
        return None

    @CLIENT_CONNECTED
    def on_connected(_user_data):
        connected.set()

    @CLIENT_DISCONNECTED
    def on_disconnected(_user_data, message):
        disconnect_message.append(message.decode("utf-8", "replace") if message else "")

    @CLIENT_CLEAR_LOGS
    def on_clear_logs(_user_data):
        return None

    @CLIENT_WRITE_LOGS
    def on_logs(_user_data, messages):
        if messages and marker in messages.decode("utf-8", "replace"):
            log_received.set()

    @CLIENT_WRITE_STATUS
    def on_status(_user_data, _status):
        return None

    @CLIENT_WRITE_GROUPS
    def on_groups(_user_data, _groups):
        return None

    @CLIENT_INITIALIZE_MODE
    def on_initialize_mode(_user_data, _modes, _current):
        return None

    @CLIENT_UPDATE_MODE
    def on_update_mode(_user_data, _mode):
        return None

    @CLIENT_WRITE_CONNECTIONS
    def on_connections(_user_data, _connections):
        return None

    server_handler = CommandServerHandler(
        None,
        service_reload,
        post_service_close,
        get_system_proxy,
        set_system_proxy,
    )
    client_handler = CommandClientHandler(
        None,
        on_connected,
        on_disconnected,
        on_clear_logs,
        on_logs,
        on_status,
        on_groups,
        on_initialize_mode,
        on_update_mode,
        on_connections,
    )

    version_pointer = lib.singbox_version()
    version = take_string(lib, version_pointer)
    if not version:
        raise RuntimeError("singbox_version returned no value")

    service_handle = ctypes.c_longlong()
    server_handle = ctypes.c_longlong()
    client_handle = ctypes.c_longlong()
    service_open = False
    server_open = False
    client_open = False

    with tempfile.TemporaryDirectory(prefix="singbox-python-ffi-") as workdir:
        path = workdir.encode()
        expect_ok(lib, "setup", lib.singbox_setup(path, path, path, b""))
        port = free_port()
        config = json.dumps(
            {
                "log": {"disabled": False, "level": "info"},
                "inbounds": [
                    {
                        "type": "mixed",
                        "tag": "python-mixed-in",
                        "listen": "127.0.0.1",
                        "listen_port": port,
                    }
                ],
                "outbounds": [{"type": "direct", "tag": "direct-out"}],
                "experimental": {"clash_api": {}},
            },
            separators=(",", ":"),
        ).encode()

        try:
            expect_ok(
                lib,
                "new_service",
                lib.singbox_new_service(config, ctypes.byref(service_handle)),
            )
            service_open = True
            expect_ok(lib, "service_start", lib.singbox_service_start(service_handle))

            expect_ok(
                lib,
                "new_command_server",
                lib.singbox_new_command_server(
                    128, ctypes.byref(server_handler), ctypes.byref(server_handle)
                ),
            )
            server_open = True
            expect_ok(
                lib,
                "server_set_service",
                lib.singbox_command_server_set_service(server_handle, service_handle),
            )
            expect_ok(lib, "server_start", lib.singbox_command_server_start(server_handle))

            expect_ok(
                lib,
                "new_command_client",
                lib.singbox_new_command_client(
                    ctypes.byref(client_handler),
                    0,
                    50_000_000,
                    ctypes.byref(client_handle),
                ),
            )
            client_open = True
            expect_ok(lib, "client_connect", lib.singbox_command_client_connect(client_handle))
            if not connected.wait(5):
                raise RuntimeError("command client did not report connected")

            expect_ok(
                lib,
                "server_write_message",
                lib.singbox_command_server_write_message(server_handle, marker.encode()),
            )
            if not log_received.wait(5):
                raise RuntimeError("command client did not receive the server log marker")

            status, response_bytes, status_line = http_via_mixed_proxy(port)
            print(
                json.dumps(
                    {
                        "loader": loader_name,
                        "version": version,
                        "command_connected": connected.is_set(),
                        "log_callback": log_received.is_set(),
                        "external_host": "example.com:80",
                        "http_status": status,
                        "status_line": status_line,
                        "response_bytes": response_bytes,
                    },
                    sort_keys=True,
                )
            )
        finally:
            if client_open:
                error = lib.singbox_command_client_disconnect(client_handle)
                if error:
                    take_string(lib, error)
                lib.singbox_command_client_free(client_handle)
            if server_open:
                error = lib.singbox_command_server_close(server_handle)
                if error:
                    take_string(lib, error)
            if service_open:
                error = lib.singbox_service_close(service_handle)
                if error:
                    take_string(lib, error)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--loader", required=True)
    args = parser.parse_args()
    library_path = os.environ.get("SINGBOX_LIB")
    if not library_path:
        raise SystemExit("SINGBOX_LIB is required")
    run(args.loader, library_path)


if __name__ == "__main__":
    main()
