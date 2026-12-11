// Package main: Flame-Go API handlers.
//
// Every handler has the same shape so the assembly stubs are
// identical: func(a0, a1, a2, a3, a4, a5 uintptr) uintptr.
// Unused args are ignored. Return values follow boot/fse.h:
// 0/-1 for success/failure, counts where the API says so.
//
// The .fse code passes pointers into the mapped guest region
// (0x300000...). Handlers read/write them with unsafe; strings
// are NUL-terminated with a 64 KiB cap so a bad pointer cannot
// run away through host memory.
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"
	"unsafe"
)

// apiState is the single live run. One .fse runs at a time, so
// package-level state is fine and keeps the handlers' signatures
// uniform for the assembly stubs.
type apiState struct {
	root string // sandbox root, absolute
	in   *os.File
	out  *os.File
}

var api = &apiState{in: os.Stdin, out: os.Stdout}

func cstring(ptr uintptr) string {
	if ptr == 0 {
		return ""
	}
	// Cap at 64 KiB: a .fse string is short; a wild pointer must
	// not walk host memory.
	buf := unsafe.Slice((*byte)(unsafe.Pointer(ptr)), 64*1024)
	n := 0
	for n < len(buf) && buf[n] != 0 {
		n++
	}
	return string(buf[:n])
}

func putBytes(b []byte) {
	_, _ = api.out.Write(b)
}

func handlerPrint(a0, _, _, _, _, _ uintptr) uintptr {
	putBytes([]byte(cstring(a0)))
	return 0
}

func handlerPrintU64(a0, _, _, _, _, _ uintptr) uintptr {
	fmt.Fprintf(api.out, "%d", uint64(a0))
	return 0
}

func handlerPrintNewline(_, _, _, _, _, _ uintptr) uintptr {
	putBytes([]byte("\n"))
	return 0
}

// readKeyByte reads one byte from stdin. LF becomes CR (13): the
// .fse apps check Enter as 13, a terminal in raw mode sends 13,
// but piped stdin sends LF (10). Same rule as C Flame.
func readKeyByte() int {
	var b [1]byte
	n, err := api.in.Read(b[:])
	if err != nil || n == 0 {
		return -1
	}
	if b[0] == 10 {
		return 13
	}
	return int(b[0])
}

func handlerReadKey(_, _, _, _, _, _ uintptr) uintptr {
	return uintptr(int64(readKeyByte()))
}

func handlerSleepMs(a0, _, _, _, _, _ uintptr) uintptr {
	time.Sleep(time.Duration(a0) * time.Millisecond)
	return 0
}

func handlerClearScreen(_, _, _, _, _, _ uintptr) uintptr {
	putBytes([]byte("\x1b[2J\x1b[H"))
	return 0
}

func handlerGetTime(a0, a1, a2, a3, a4, a5 uintptr) uintptr {
	now := time.Now()
	vals := []uintptr{a0, a1, a2, a3, a4, a5}
	nums := []int{now.Year(), int(now.Month()), now.Day(), now.Hour(), now.Minute(), now.Second()}
	for i, p := range vals {
		if p != 0 {
			*(*uint32)(unsafe.Pointer(p)) = uint32(nums[i])
		}
	}
	return 0
}

// ---- sandboxed file I/O ----

// sandboxPath resolves a .fse path inside the sandbox root.
// Absolute paths and any ".." component are rejected. Backslashes
// (FisixOS style) become slashes. Returns "" on rejection.
func sandboxPath(p string) string {
	p = strings.ReplaceAll(p, "\\", "/")
	if filepath.IsAbs(p) {
		return ""
	}
	parts := strings.Split(p, "/")
	for _, part := range parts {
		if part == ".." {
			return ""
		}
	}
	clean := filepath.Clean(filepath.Join(api.root, p))
	rel, err := filepath.Rel(api.root, clean)
	if err != nil || rel == ".." || strings.HasPrefix(rel, ".."+string(os.PathSeparator)) {
		return ""
	}
	return clean
}

func handlerFileRead(a0, a1, a2, _, _, _ uintptr) uintptr {
	path := sandboxPath(cstring(a0))
	if path == "" {
		return ^uintptr(0)
	}
	data, err := os.ReadFile(path)
	if err != nil {
		return ^uintptr(0)
	}
	n := len(data)
	if int(a2) < n {
		n = int(a2)
	}
	if n > 0 {
		dst := unsafe.Slice((*byte)(unsafe.Pointer(a1)), n)
		copy(dst, data[:n])
	}
	return uintptr(n)
}

func handlerFileWrite(a0, a1, a2, _, _, _ uintptr) uintptr {
	path := sandboxPath(cstring(a0))
	if path == "" {
		return ^uintptr(0)
	}
	data := unsafe.Slice((*byte)(unsafe.Pointer(a1)), int(a2))
	if err := os.WriteFile(path, data, 0o644); err != nil {
		return ^uintptr(0)
	}
	return 0
}

func handlerDirList(a0, a1, a2, _, _, _ uintptr) uintptr {
	path := sandboxPath(cstring(a0))
	if path == "" {
		return ^uintptr(0)
	}
	entries, err := os.ReadDir(path)
	if err != nil {
		return ^uintptr(0)
	}
	var names []string
	for _, e := range entries {
		name := e.Name()
		if e.IsDir() {
			name += "/"
		}
		names = append(names, name)
	}
	joined := strings.Join(names, "\n")
	if len(names) > 0 {
		joined += "\n"
	}
	out := []byte(joined)
	if len(out) > int(a2) {
		// Keep whole names only: truncate at the last newline
		// that fits, like C Flame skips names that do not fit.
		out = out[:int(a2)]
		if i := strings.LastIndexByte(string(out), '\n'); i >= 0 {
			out = out[:i+1]
		} else {
			out = out[:0]
		}
	}
	if len(out) > 0 {
		dst := unsafe.Slice((*byte)(unsafe.Pointer(a1)), len(out))
		copy(dst, out)
	}
	return uintptr(len(names))
}

func handlerFileDelete(a0, _, _, _, _, _ uintptr) uintptr {
	path := sandboxPath(cstring(a0))
	if path == "" {
		return ^uintptr(0)
	}
	if err := os.Remove(path); err != nil {
		return ^uintptr(0)
	}
	return 0
}

func handlerFileRename(a0, a1, _, _, _, _ uintptr) uintptr {
	oldPath := sandboxPath(cstring(a0))
	newPath := sandboxPath(cstring(a1))
	if oldPath == "" || newPath == "" {
		return ^uintptr(0)
	}
	if err := os.Rename(oldPath, newPath); err != nil {
		return ^uintptr(0)
	}
	return 0
}

func handlerFileMkdir(a0, _, _, _, _, _ uintptr) uintptr {
	path := sandboxPath(cstring(a0))
	if path == "" {
		return ^uintptr(0)
	}
	if err := os.Mkdir(path, 0o755); err != nil {
		return ^uintptr(0)
	}
	return 0
}

func handlerFileExists(a0, _, _, _, _, _ uintptr) uintptr {
	path := sandboxPath(cstring(a0))
	if path == "" {
		return ^uintptr(0)
	}
	if _, err := os.Stat(path); err != nil {
		if os.IsNotExist(err) {
			return 0
		}
		return ^uintptr(0)
	}
	return 1
}

func handlerFileSize(a0, _, _, _, _, _ uintptr) uintptr {
	path := sandboxPath(cstring(a0))
	if path == "" {
		return ^uintptr(0)
	}
	st, err := os.Stat(path)
	if err != nil || st.IsDir() {
		return ^uintptr(0)
	}
	return uintptr(st.Size())
}
