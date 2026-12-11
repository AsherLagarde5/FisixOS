//go:build windows

package main

import (
	"fmt"

	"golang.org/x/sys/windows"
)

// mapExec reserves and commits size bytes RWX at the fixed
// address addr. The .fse code is System V; on Windows the Go
// assembly stubs provide the System V entry points, so no
// MinGW/MSVC ABI shim is needed -- this is one of the reasons
// Flame-Go exists alongside C Flame.
func mapExec(addr, size int) (uintptr, error) {
	r, err := windows.VirtualAlloc(uintptr(addr), uintptr(size),
		windows.MEM_RESERVE|windows.MEM_COMMIT, windows.PAGE_EXECUTE_READWRITE)
	if r == 0 {
		return 0, fmt.Errorf("VirtualAlloc at %#x: %v", addr, err)
	}
	return r, nil
}

func unmapExec(addr uintptr, size int) {
	_ = windows.VirtualFree(addr, 0, windows.MEM_RELEASE)
}
