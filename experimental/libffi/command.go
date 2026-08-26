package main

/*
#include <stdlib.h>

typedef struct {
	void *user_data;
	char *(*service_reload)(void *user_data);
	void (*post_service_close)(void *user_data);
	void (*get_system_proxy_status)(void *user_data, int *available, int *enabled);
	char *(*set_system_proxy_enabled)(void *user_data, int enabled);
} SingboxCommandServerHandler;

static char *ffi_server_service_reload(SingboxCommandServerHandler *handler) {
	return handler->service_reload ? handler->service_reload(handler->user_data) : 0;
}

static void ffi_server_post_service_close(SingboxCommandServerHandler *handler) {
	if (handler->post_service_close) {
		handler->post_service_close(handler->user_data);
	}
}

static void ffi_server_get_system_proxy_status(SingboxCommandServerHandler *handler, int *available, int *enabled) {
	*available = 0;
	*enabled = 0;
	if (handler->get_system_proxy_status) {
		handler->get_system_proxy_status(handler->user_data, available, enabled);
	}
}

static char *ffi_server_set_system_proxy_enabled(SingboxCommandServerHandler *handler, int enabled) {
	return handler->set_system_proxy_enabled ? handler->set_system_proxy_enabled(handler->user_data, enabled) : 0;
}

typedef struct {
	void *user_data;
	void (*connected)(void *user_data);
	void (*disconnected)(void *user_data, const char *message);
	void (*clear_logs)(void *user_data);
	void (*write_logs)(void *user_data, const char *messages_json);
	void (*write_status)(void *user_data, const char *status_json);
	void (*write_groups)(void *user_data, const char *groups_json);
	void (*initialize_clash_mode)(void *user_data, const char *mode_list_json, const char *current_mode);
	void (*update_clash_mode)(void *user_data, const char *new_mode);
	void (*write_connections)(void *user_data, const char *connections_json);
} SingboxCommandClientHandler;

static void ffi_client_connected(SingboxCommandClientHandler *handler) {
	if (handler->connected) {
		handler->connected(handler->user_data);
	}
}

static void ffi_client_disconnected(SingboxCommandClientHandler *handler, const char *message) {
	if (handler->disconnected) {
		handler->disconnected(handler->user_data, message);
	}
}

static void ffi_client_clear_logs(SingboxCommandClientHandler *handler) {
	if (handler->clear_logs) {
		handler->clear_logs(handler->user_data);
	}
}

static void ffi_client_write_logs(SingboxCommandClientHandler *handler, const char *messages_json) {
	if (handler->write_logs) {
		handler->write_logs(handler->user_data, messages_json);
	}
}

static void ffi_client_write_status(SingboxCommandClientHandler *handler, const char *status_json) {
	if (handler->write_status) {
		handler->write_status(handler->user_data, status_json);
	}
}

static void ffi_client_write_groups(SingboxCommandClientHandler *handler, const char *groups_json) {
	if (handler->write_groups) {
		handler->write_groups(handler->user_data, groups_json);
	}
}

static void ffi_client_initialize_clash_mode(SingboxCommandClientHandler *handler, const char *mode_list_json, const char *current_mode) {
	if (handler->initialize_clash_mode) {
		handler->initialize_clash_mode(handler->user_data, mode_list_json, current_mode);
	}
}

static void ffi_client_update_clash_mode(SingboxCommandClientHandler *handler, const char *new_mode) {
	if (handler->update_clash_mode) {
		handler->update_clash_mode(handler->user_data, new_mode);
	}
}

static void ffi_client_write_connections(SingboxCommandClientHandler *handler, const char *connections_json) {
	if (handler->write_connections) {
		handler->write_connections(handler->user_data, connections_json);
	}
}

// Handler tables are copied onto the heap at construction time, so callers
// may pass stack, static or heap allocated structs. The library frees the
// copy when the handle is closed.

static SingboxCommandServerHandler *ffi_server_handler_dup(SingboxCommandServerHandler *source) {
	SingboxCommandServerHandler *copy = (SingboxCommandServerHandler *) malloc(sizeof(SingboxCommandServerHandler));
	if (copy != 0) {
		*copy = *source;
	}
	return copy;
}

static void ffi_server_handler_free(SingboxCommandServerHandler *handler) {
	free(handler);
}

static SingboxCommandClientHandler *ffi_client_handler_dup(SingboxCommandClientHandler *source) {
	SingboxCommandClientHandler *copy = (SingboxCommandClientHandler *) malloc(sizeof(SingboxCommandClientHandler));
	if (copy != 0) {
		*copy = *source;
	}
	return copy;
}

static void ffi_client_handler_free(SingboxCommandClientHandler *handler) {
	free(handler);
}
*/
import "C"

import (
	"errors"
	"sync"
	"sync/atomic"
	"unsafe"

	"github.com/sagernet/sing-box/experimental/libbox"
)

type ffiCommandServerHandler struct {
	access   sync.Mutex
	active   int
	released bool
	wait     chan struct{}
	handler  *C.SingboxCommandServerHandler
	service  atomic.Int64
}

var _ libbox.CommandServerHandler = (*ffiCommandServerHandler)(nil)

func (h *ffiCommandServerHandler) guard(callback func()) {
	h.access.Lock()
	if h.released {
		h.access.Unlock()
		return
	}
	h.active++
	h.access.Unlock()
	defer h.finishCallback()
	callback()
}

func (h *ffiCommandServerHandler) finishCallback() {
	var handler *C.SingboxCommandServerHandler
	h.access.Lock()
	h.active--
	if h.released && h.active == 0 {
		handler = h.handler
		h.handler = nil
		if h.wait != nil {
			close(h.wait)
		}
	}
	h.access.Unlock()
	if handler != nil {
		C.ffi_server_handler_free(handler)
	}
}

func (h *ffiCommandServerHandler) release() {
	var handler *C.SingboxCommandServerHandler
	var wait chan struct{}
	h.access.Lock()
	if !h.released {
		h.released = true
		if h.active == 0 {
			handler = h.handler
			h.handler = nil
		} else {
			h.wait = make(chan struct{})
			wait = h.wait
		}
	}
	h.access.Unlock()
	if wait != nil {
		<-wait
		return
	}
	if handler != nil {
		C.ffi_server_handler_free(handler)
	}
}

type commandServerEntry struct {
	server  *libbox.CommandServer
	handler *ffiCommandServerHandler
}

type commandClientEntry struct {
	client  *libbox.CommandClient
	handler *ffiCommandClientHandler
}

func (h *ffiCommandServerHandler) ServiceReload() error {
	var result error
	h.guard(func() {
		cErr := C.ffi_server_service_reload(h.handler)
		if cErr == nil {
			return
		}
		defer C.free(unsafe.Pointer(cErr))
		result = errors.New(C.GoString(cErr))
	})
	return result
}

func (h *ffiCommandServerHandler) PostServiceClose() {
	h.guard(func() {
		if serviceHandle := h.service.Swap(0); serviceHandle != 0 {
			serviceStore.remove(serviceHandle)
		}
		C.ffi_server_post_service_close(h.handler)
	})
}

func (h *ffiCommandServerHandler) GetSystemProxyStatus() *libbox.SystemProxyStatus {
	status := &libbox.SystemProxyStatus{}
	h.guard(func() {
		var available, enabled C.int
		C.ffi_server_get_system_proxy_status(h.handler, &available, &enabled)
		status.Available = available != 0
		status.Enabled = enabled != 0
	})
	return status
}

func (h *ffiCommandServerHandler) SetSystemProxyEnabled(isEnabled bool) error {
	var result error
	h.guard(func() {
		var enabled C.int
		if isEnabled {
			enabled = 1
		}
		cErr := C.ffi_server_set_system_proxy_enabled(h.handler, enabled)
		if cErr == nil {
			return
		}
		defer C.free(unsafe.Pointer(cErr))
		result = errors.New(C.GoString(cErr))
	})
	return result
}

//export singbox_new_command_server
func singbox_new_command_server(maxLines C.int, handler *C.SingboxCommandServerHandler, outHandle *C.longlong) *C.char {
	return cError(catchPanic(func() error {
		if handler == nil || outHandle == nil {
			return errors.New("singbox: nil argument")
		}
		if maxLines < 0 {
			return errors.New("singbox: max lines must not be negative")
		}
		handlerCopy := C.ffi_server_handler_dup(handler)
		if handlerCopy == nil {
			return errors.New("singbox: out of memory")
		}
		wrapper := &ffiCommandServerHandler{handler: handlerCopy}
		server := libbox.NewCommandServer(wrapper, int32(maxLines))
		*outHandle = C.longlong(serverStore.add(&commandServerEntry{server: server, handler: wrapper}))
		return nil
	}))
}

//export singbox_command_server_start
func singbox_command_server_start(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := serverStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command server handle")
		}
		return entry.server.Start()
	}))
}

//export singbox_command_server_set_service
func singbox_command_server_set_service(handle C.longlong, serviceHandle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := serverStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command server handle")
		}
		var boxService *libbox.BoxService
		if int64(serviceHandle) != 0 {
			var serviceLoaded bool
			boxService, serviceLoaded = serviceStore.get(int64(serviceHandle))
			if !serviceLoaded {
				return errors.New("singbox: invalid service handle")
			}
		}
		entry.server.SetService(boxService)
		entry.handler.service.Store(int64(serviceHandle))
		return nil
	}))
}

//export singbox_command_server_write_message
func singbox_command_server_write_message(handle C.longlong, message *C.char) *C.char {
	return cError(catchPanic(func() error {
		if message == nil {
			return errors.New("singbox: nil message")
		}
		entry, loaded := serverStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command server handle")
		}
		entry.server.WriteMessage(C.GoString(message))
		return nil
	}))
}

//export singbox_command_server_reset_log
func singbox_command_server_reset_log(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := serverStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command server handle")
		}
		entry.server.ResetLog()
		return nil
	}))
}

//export singbox_command_server_close
func singbox_command_server_close(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := serverStore.remove(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command server handle")
		}
		err := entry.server.Close()
		entry.handler.release()
		return err
	}))
}

type ffiCommandClientHandler struct {
	access   sync.Mutex
	active   int
	released bool
	wait     chan struct{}
	handler  *C.SingboxCommandClientHandler
}

var _ libbox.CommandClientHandler = (*ffiCommandClientHandler)(nil)

func (h *ffiCommandClientHandler) guard(callback func()) {
	h.access.Lock()
	if h.released {
		h.access.Unlock()
		return
	}
	h.active++
	h.access.Unlock()
	defer h.finishCallback()
	callback()
}

func (h *ffiCommandClientHandler) finishCallback() {
	var handler *C.SingboxCommandClientHandler
	h.access.Lock()
	h.active--
	if h.released && h.active == 0 {
		handler = h.handler
		h.handler = nil
		if h.wait != nil {
			close(h.wait)
		}
	}
	h.access.Unlock()
	if handler != nil {
		C.ffi_client_handler_free(handler)
	}
}

func (h *ffiCommandClientHandler) release() {
	var handler *C.SingboxCommandClientHandler
	var wait chan struct{}
	h.access.Lock()
	if !h.released {
		h.released = true
		if h.active == 0 {
			handler = h.handler
			h.handler = nil
		} else {
			h.wait = make(chan struct{})
			wait = h.wait
		}
	}
	h.access.Unlock()
	if wait != nil {
		<-wait
		return
	}
	if handler != nil {
		C.ffi_client_handler_free(handler)
	}
}

func (h *ffiCommandClientHandler) Connected() {
	h.guard(func() {
		C.ffi_client_connected(h.handler)
	})
}

func (h *ffiCommandClientHandler) Disconnected(message string) {
	cMessage := C.CString(message)
	defer C.free(unsafe.Pointer(cMessage))
	h.guard(func() {
		C.ffi_client_disconnected(h.handler, cMessage)
	})
}

func (h *ffiCommandClientHandler) ClearLogs() {
	h.guard(func() {
		C.ffi_client_clear_logs(h.handler)
	})
}

func (h *ffiCommandClientHandler) WriteLogs(messageList libbox.StringIterator) {
	var messages []string
	for messageList.HasNext() {
		messages = append(messages, messageList.Next())
	}
	cMessages := jsonString(messages)
	defer C.free(unsafe.Pointer(cMessages))
	h.guard(func() {
		C.ffi_client_write_logs(h.handler, cMessages)
	})
}

func (h *ffiCommandClientHandler) WriteStatus(message *libbox.StatusMessage) {
	cStatus := jsonString(message)
	defer C.free(unsafe.Pointer(cStatus))
	h.guard(func() {
		C.ffi_client_write_status(h.handler, cStatus)
	})
}

func (h *ffiCommandClientHandler) WriteGroups(message libbox.OutboundGroupIterator) {
	var groups []*libbox.OutboundGroup
	for message.HasNext() {
		groups = append(groups, message.Next())
	}
	cGroups := jsonString(groups)
	defer C.free(unsafe.Pointer(cGroups))
	h.guard(func() {
		C.ffi_client_write_groups(h.handler, cGroups)
	})
}

func (h *ffiCommandClientHandler) InitializeClashMode(modeList libbox.StringIterator, currentMode string) {
	var modes []string
	for modeList.HasNext() {
		modes = append(modes, modeList.Next())
	}
	cModes := jsonString(modes)
	defer C.free(unsafe.Pointer(cModes))
	cCurrentMode := C.CString(currentMode)
	defer C.free(unsafe.Pointer(cCurrentMode))
	h.guard(func() {
		C.ffi_client_initialize_clash_mode(h.handler, cModes, cCurrentMode)
	})
}

func (h *ffiCommandClientHandler) UpdateClashMode(newMode string) {
	cNewMode := C.CString(newMode)
	defer C.free(unsafe.Pointer(cNewMode))
	h.guard(func() {
		C.ffi_client_update_clash_mode(h.handler, cNewMode)
	})
}

func (h *ffiCommandClientHandler) WriteConnections(message *libbox.Connections) {
	// The server only fills the raw input list; select the full set so the
	// serialized payload is not empty (the mobile client filters itself).
	message.FilterState(libbox.ConnectionStateAll)
	var connections []*libbox.Connection
	iterator := message.Iterator()
	for iterator.HasNext() {
		connections = append(connections, iterator.Next())
	}
	cConnections := jsonString(connections)
	defer C.free(unsafe.Pointer(cConnections))
	h.guard(func() {
		C.ffi_client_write_connections(h.handler, cConnections)
	})
}

//export singbox_new_command_client
func singbox_new_command_client(handler *C.SingboxCommandClientHandler, command C.int, statusInterval C.longlong, outHandle *C.longlong) *C.char {
	return cError(catchPanic(func() error {
		if handler == nil || outHandle == nil {
			return errors.New("singbox: nil argument")
		}
		if command < C.int(libbox.CommandLog) || command > C.int(libbox.CommandGetDeprecatedNotes) {
			return errors.New("singbox: invalid command")
		}
		switch int32(command) {
		case libbox.CommandLog, libbox.CommandStatus, libbox.CommandGroup, libbox.CommandConnections:
			if statusInterval <= 0 {
				return errors.New("singbox: status interval must be positive")
			}
		}
		handlerCopy := C.ffi_client_handler_dup(handler)
		if handlerCopy == nil {
			return errors.New("singbox: out of memory")
		}
		wrapper := &ffiCommandClientHandler{handler: handlerCopy}
		client := libbox.NewCommandClient(wrapper, &libbox.CommandClientOptions{
			Command:        int32(command),
			StatusInterval: int64(statusInterval),
		})
		*outHandle = C.longlong(clientStore.add(&commandClientEntry{client: client, handler: wrapper}))
		return nil
	}))
}

//export singbox_command_client_connect
func singbox_command_client_connect(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := clientStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command client handle")
		}
		return entry.client.Connect()
	}))
}

//export singbox_command_client_disconnect
func singbox_command_client_disconnect(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := clientStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command client handle")
		}
		return entry.client.Disconnect()
	}))
}

//export singbox_command_client_service_reload
func singbox_command_client_service_reload(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := clientStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command client handle")
		}
		return entry.client.ServiceReload()
	}))
}

//export singbox_command_client_service_close
func singbox_command_client_service_close(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := clientStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command client handle")
		}
		return entry.client.ServiceClose()
	}))
}

//export singbox_command_client_get_system_proxy_status
func singbox_command_client_get_system_proxy_status(handle C.longlong, outJSON **C.char) *C.char {
	return cError(catchPanic(func() error {
		if outJSON == nil {
			return errors.New("singbox: nil out parameter")
		}
		entry, loaded := clientStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command client handle")
		}
		status, err := entry.client.GetSystemProxyStatus()
		if err != nil {
			return err
		}
		*outJSON = jsonString(status)
		return nil
	}))
}

//export singbox_command_client_set_system_proxy_enabled
func singbox_command_client_set_system_proxy_enabled(handle C.longlong, enabled C.int) *C.char {
	return cError(catchPanic(func() error {
		entry, loaded := clientStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid command client handle")
		}
		return entry.client.SetSystemProxyEnabled(enabled != 0)
	}))
}

//export singbox_command_client_free
func singbox_command_client_free(handle C.longlong) {
	if entry, loaded := clientStore.remove(int64(handle)); loaded {
		_ = entry.client.Disconnect()
		entry.handler.release()
	}
}
