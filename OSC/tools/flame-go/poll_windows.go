//go:build windows

package main

import (
	"golang.org/x/sys/windows"
)

// handlerPollKey: non-blocking key read on Windows. Returns the
// key code, or -1 if no key is waiting. Arrow/function key prefixes
// (0 or 224) are reported as Esc (27), matching C Flame.
func handlerPollKey(_, _, _, _, _, _ uintptr) uintptr {
	h, err := windows.GetStdHandle(windows.STD_INPUT_HANDLE)
	if err != nil {
		return ^uintptr(0)
	}
	sig, err := windows.WaitForSingleObject(h, 0)
	if err != nil || sig != windows.WAIT_OBJECT_0 {
		return ^uintptr(0)
	}
	var b [1]byte
	var n uint32
	if err := windows.ReadFile(h, b[:], &n, nil); err != nil || n == 0 {
		return ^uintptr(0)
	}
	if b[0] == 0 || b[0] == 224 {
		return 27
	}
	if b[0] == 10 {
		return 13
	}
	return uintptr(b[0])
}
