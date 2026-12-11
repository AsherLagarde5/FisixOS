//go:build unix

package main

import (
	"os"

	"golang.org/x/sys/unix"
)

// handlerPollKey: non-blocking key read. Returns the key code, or
// -1 if no key is waiting. Same LF -> CR rule as read_key.
func handlerPollKey(_, _, _, _, _, _ uintptr) uintptr {
	fds := []unix.PollFd{{Fd: int32(os.Stdin.Fd()), Events: unix.POLLIN}}
	n, err := unix.Poll(fds, 0)
	if err != nil || n <= 0 || fds[0].Revents&unix.POLLIN == 0 {
		return ^uintptr(0)
	}
	return uintptr(int64(readKeyByte()))
}
