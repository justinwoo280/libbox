package main

/*
#include <stdlib.h>
*/
import "C"

import (
	"encoding/json"
	"errors"
	"sync"
	"sync/atomic"
	"unsafe"
)

//export singbox_free_string
func singbox_free_string(value *C.char) {
	if value != nil {
		C.free(unsafe.Pointer(value))
	}
}

func cString(value string) *C.char {
	return C.CString(value)
}

func cError(err error) *C.char {
	if err == nil {
		return nil
	}
	return C.CString(err.Error())
}

func jsonString(value any) *C.char {
	content, err := json.Marshal(value)
	if err != nil {
		return C.CString("{}")
	}
	return C.CString(string(content))
}

func catchPanic(callback func() error) (err error) {
	defer func() {
		if recovered := recover(); recovered != nil {
			err = errors.New(recoveredToString(recovered))
		}
	}()
	return callback()
}

func recoveredToString(value any) string {
	switch value := value.(type) {
	case error:
		return "panic: " + value.Error()
	case string:
		return "panic: " + value
	default:
		content, _ := json.Marshal(value)
		return "panic: " + string(content)
	}
}

type handleStore[T any] struct {
	access  sync.Mutex
	handles map[int64]T
}

var nextHandleID atomic.Int64

func newHandleStore[T any]() *handleStore[T] {
	return &handleStore[T]{
		handles: make(map[int64]T),
	}
}

func (s *handleStore[T]) add(value T) int64 {
	s.access.Lock()
	defer s.access.Unlock()
	id := nextHandleID.Add(1)
	s.handles[id] = value
	return id
}

func (s *handleStore[T]) get(id int64) (T, bool) {
	s.access.Lock()
	defer s.access.Unlock()
	value, loaded := s.handles[id]
	return value, loaded
}

func (s *handleStore[T]) remove(id int64) (T, bool) {
	s.access.Lock()
	defer s.access.Unlock()
	value, loaded := s.handles[id]
	if loaded {
		delete(s.handles, id)
	}
	return value, loaded
}
