//go:build linux

package main

import (
	"fmt"
	"syscall"
	"unsafe"

	"golang.org/x/sys/unix"
)

// mapExec maps size bytes RWX at the fixed address addr.
// Tries MAP_FIXED_NOREPLACE first (fails if anything is already
// there), then MAP_FIXED, mirroring C Flame.
func mapExec(addr, size int) (uintptr, error) {
	prot := unix.PROT_READ | unix.PROT_WRITE | unix.PROT_EXEC
	flags := unix.MAP_PRIVATE | unix.MAP_ANONYMOUS | unix.MAP_FIXED_NOREPLACE
	r, _, errno := syscall.Syscall6(syscall.SYS_MMAP, uintptr(addr), uintptr(size),
		uintptr(prot), uintptr(flags), ^uintptr(0), 0)
	if int64(r) == -1 || errno != 0 {
		flags = unix.MAP_PRIVATE | unix.MAP_ANONYMOUS | unix.MAP_FIXED
		r, _, errno = syscall.Syscall6(syscall.SYS_MMAP, uintptr(addr), uintptr(size),
			uintptr(prot), uintptr(flags), ^uintptr(0), 0)
		if int64(r) == -1 || errno != 0 {
			return 0, fmt.Errorf("mmap at %#x: %v", addr, errno)
		}
	}
	return r, nil
}

func unmapExec(addr uintptr, size int) {
	_ = unix.Munmap(unsafe.Slice((*byte)(unsafe.Pointer(addr)), size))
}
