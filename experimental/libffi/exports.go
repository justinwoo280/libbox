package main

/*
#include <stdlib.h>
*/
import "C"

import (
	"errors"

	"github.com/sagernet/sing-box/experimental/libbox"
)

var (
	serviceStore = newHandleStore[*libbox.BoxService]()
	serverStore  = newHandleStore[*commandServerEntry]()
	clientStore  = newHandleStore[*commandClientEntry]()
)

//export singbox_version
func singbox_version() *C.char {
	return cString(libbox.Version())
}

//export singbox_setup
func singbox_setup(basePath *C.char, workingPath *C.char, tempPath *C.char, username *C.char) *C.char {
	return cError(catchPanic(func() error {
		if basePath == nil || workingPath == nil || tempPath == nil {
			return errors.New("singbox: nil path")
		}
		return libbox.Setup(&libbox.SetupOptions{
			BasePath:    C.GoString(basePath),
			WorkingPath: C.GoString(workingPath),
			TempPath:    C.GoString(tempPath),
			Username:    C.GoString(username),
		})
	}))
}

//export singbox_check_config
func singbox_check_config(configContent *C.char) *C.char {
	return cError(catchPanic(func() error {
		if configContent == nil {
			return errors.New("singbox: nil config")
		}
		return libbox.CheckConfig(C.GoString(configContent))
	}))
}

//export singbox_format_config
func singbox_format_config(configContent *C.char, outContent **C.char) *C.char {
	return cError(catchPanic(func() error {
		if configContent == nil || outContent == nil {
			return errors.New("singbox: nil argument")
		}
		result, err := libbox.FormatConfig(C.GoString(configContent))
		if err != nil {
			return err
		}
		*outContent = cString(result.Value)
		return nil
	}))
}

//export singbox_new_service
func singbox_new_service(configContent *C.char, outHandle *C.longlong) *C.char {
	return cError(catchPanic(func() error {
		if configContent == nil || outHandle == nil {
			return errors.New("singbox: nil argument")
		}
		newService, err := libbox.NewService(C.GoString(configContent), newHeadlessPlatform())
		if err != nil {
			return err
		}
		*outHandle = C.longlong(serviceStore.add(newService))
		return nil
	}))
}

//export singbox_service_start
func singbox_service_start(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		boxService, loaded := serviceStore.get(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid service handle")
		}
		return boxService.Start()
	}))
}

//export singbox_service_close
func singbox_service_close(handle C.longlong) *C.char {
	return cError(catchPanic(func() error {
		boxService, loaded := serviceStore.remove(int64(handle))
		if !loaded {
			return errors.New("singbox: invalid service handle")
		}
		return boxService.Close()
	}))
}
