// Trampoline declarations.
//
// The assembly files (trampoline_amd64.s, trampoline_arm64.s,
// trampoline_riscv64.s) define these; exactly one is linked per
// host arch, and all define the same symbols, so this file is
// arch-independent.
//
// callEntry calls fse_main(api) in the .fse code's native
// convention. The tramp* functions are the API table entries the
// .fse code calls; each forwards its six args to its Go handler.
// The tramp*Addr functions return the address of the stub's
// native entry point -- the .abi0 symbol, NOT the ABIInternal
// wrapper reflect would give (see gen_tramp_amd64.py).
package main

import "unsafe"

//go:noescape
func callEntry(entry, api unsafe.Pointer) int32

//go:noescape
func trampPrint(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampPrintU64(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampPrintNewline(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampReadKey(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampFileRead(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampFileWrite(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampDirList(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampFileDelete(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampFileRename(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampFileMkdir(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampFileExists(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampFileSize(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampGetTime(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampClearScreen(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampSleepMs(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampPollKey(a0, a1, a2, a3, a4, a5 uintptr) uintptr

//go:noescape
func trampPrintAddr() uintptr

//go:noescape
func trampPrintU64Addr() uintptr

//go:noescape
func trampPrintNewlineAddr() uintptr

//go:noescape
func trampReadKeyAddr() uintptr

//go:noescape
func trampFileReadAddr() uintptr

//go:noescape
func trampFileWriteAddr() uintptr

//go:noescape
func trampDirListAddr() uintptr

//go:noescape
func trampFileDeleteAddr() uintptr

//go:noescape
func trampFileRenameAddr() uintptr

//go:noescape
func trampFileMkdirAddr() uintptr

//go:noescape
func trampFileExistsAddr() uintptr

//go:noescape
func trampFileSizeAddr() uintptr

//go:noescape
func trampGetTimeAddr() uintptr

//go:noescape
func trampClearScreenAddr() uintptr

//go:noescape
func trampSleepMsAddr() uintptr

//go:noescape
func trampPollKeyAddr() uintptr
