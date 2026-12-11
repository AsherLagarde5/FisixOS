// Flame-Go: run a .fse file natively on Linux, macOS and Windows.
//
// A .fse file is machine code for one architecture (header
// reserved[0]: 0 = x86-64, 1 = AArch64, 2 = RISC-V 64). Flame-Go
// runs it live: the code is mapped at 0x300000 and called for
// real, with the full FisixOS API v3 (print, keys, poll_key,
// sleep, clear screen, time, sandboxed file I/O). This is not a
// disassembler or a preview: CliPong plays, Nano edits, ReTerm
// runs its shell.
//
// One binary per host arch, built with plain `go build` -- no C
// toolchain, no MinGW, no MSVC. The amd64, arm64 and riscv64
// trampolines are handwritten assembly in this module; each runs
// only the .fse arch that matches the host. An x86-64 .fse on an
// ARM64 host is refused with a message (run the amd64 Flame
// binary under Rosetta, or translate with FisixOS's own fx86),
// never silently executed as the wrong machine code.
package main

import (
	"strings"
	"encoding/binary"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"unsafe"

	"golang.org/x/term"
)

const (
	loadAddr   = 0x300000
	headerSize = 64
	bssSlack   = 64 * 1024 // .fse carries no .bss size; see README
	maxCode    = 256 * 1024
)

const (
	archX86_64  = 0
	archAarch64 = 1
	archRiscv64 = 2
)

var archNames = map[uint32]string{
	archX86_64:  "x86-64",
	archAarch64: "AArch64",
	archRiscv64: "RISC-V 64",
}

func hostArch() uint32 {
	switch runtime.GOARCH {
	case "amd64":
		return archX86_64
	case "arm64":
		return archAarch64
	case "riscv64":
		return archRiscv64
	}
	return 0xFFFFFFFF
}

type fseHeader struct {
	magic       uint32
	version     uint32
	entryOffset uint32
	codeSize    uint32
	apiVersion  uint32
	arch        uint32
}

func usage() {
	fmt.Fprintf(os.Stderr, "Flame-Go 1.0.0 - run .fse files natively\n")
	fmt.Fprintf(os.Stderr, "usage: flame-go <file.fse> [--root DIR]\n")
	fmt.Fprintf(os.Stderr, "  --root DIR   sandbox root for .fse file I/O (default .)\n")
	fmt.Fprintf(os.Stderr, "  --help       this text\n")
}

func main() {
	var root string
	var help bool
	// Go's flag package stops at the first positional argument, so
	// `flame-go file.fse --root DIR` would treat --root as a second
	// file. Scan --root/--help out of the args first so the flags
	// work in either position.
	args := os.Args[1:]
	var positional []string
	for i := 0; i < len(args); i++ {
		switch {
		case args[i] == "--root" && i+1 < len(args):
			root = args[i+1]
			i++
		case strings.HasPrefix(args[i], "--root="):
			root = strings.TrimPrefix(args[i], "--root=")
		case args[i] == "--help" || args[i] == "-h":
			help = true
		default:
			positional = append(positional, args[i])
		}
	}
	if root == "" {
		root = "."
	}
	if help || len(positional) != 1 {
		usage()
		if help {
			os.Exit(0)
		}
		os.Exit(2)
	}
	fsePath := positional[0]

	absRoot, err := filepath.Abs(root)
	if err != nil {
		fmt.Fprintf(os.Stderr, "flame-go: bad --root: %v\n", err)
		os.Exit(1)
	}
	api.root = absRoot

	data, err := os.ReadFile(fsePath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "flame-go: cannot read %s: %v\n", fsePath, err)
		os.Exit(1)
	}
	if len(data) < headerSize {
		fmt.Fprintf(os.Stderr, "flame-go: %s is too small to be a .fse file\n", fsePath)
		os.Exit(1)
	}
	hdr := fseHeader{
		magic:       binary.LittleEndian.Uint32(data[0:4]),
		version:     binary.LittleEndian.Uint32(data[4:8]),
		entryOffset: binary.LittleEndian.Uint32(data[8:12]),
		codeSize:    binary.LittleEndian.Uint32(data[12:16]),
		apiVersion:  binary.LittleEndian.Uint32(data[16:20]),
		arch:        binary.LittleEndian.Uint32(data[20:24]),
	}
	if hdr.magic != 0x31455346 {
		fmt.Fprintf(os.Stderr, "flame-go: %s is not a .fse file (bad magic)\n", fsePath)
		os.Exit(1)
	}
	if hdr.version != 1 {
		fmt.Fprintf(os.Stderr, "flame-go: unsupported .fse version %d\n", hdr.version)
		os.Exit(1)
	}
	if hdr.apiVersion > 3 {
		fmt.Fprintf(os.Stderr, "flame-go: unsupported API version %d\n", hdr.apiVersion)
		os.Exit(1)
	}
	if hdr.codeSize == 0 || hdr.codeSize > maxCode {
		fmt.Fprintf(os.Stderr, "flame-go: bad code size %d\n", hdr.codeSize)
		os.Exit(1)
	}
	if int(hdr.entryOffset) < headerSize || int(hdr.entryOffset) >= headerSize+int(hdr.codeSize) {
		fmt.Fprintf(os.Stderr, "flame-go: entry offset %d out of range\n", hdr.entryOffset)
		os.Exit(1)
	}
	if int64(headerSize)+int64(hdr.codeSize) > int64(len(data)) {
		fmt.Fprintf(os.Stderr, "flame-go: file is truncated (header says %d code bytes)\n", hdr.codeSize)
		os.Exit(1)
	}
	ha := hostArch()
	if hdr.arch != ha {
		name, ok := archNames[hdr.arch]
		if !ok {
			name = fmt.Sprintf("unknown arch %d", hdr.arch)
		}
		fmt.Fprintf(os.Stderr, "flame-go: this .fse is %s code, but this Flame-Go binary is %s.\n", name, archNames[ha])
		if hdr.arch == archX86_64 && ha == archAarch64 {
			fmt.Fprintf(os.Stderr, "  Run the amd64 Flame-Go binary under Rosetta 2, or translate\n")
			fmt.Fprintf(os.Stderr, "  the .fse with FisixOS's own fx86 (x86_64 -> ARM64 translator).\n")
		} else if hdr.arch == archAarch64 && ha == archX86_64 {
			fmt.Fprintf(os.Stderr, "  Run the arm64 Flame-Go binary on an ARM64 machine.\n")
		} else {
			fmt.Fprintf(os.Stderr, "  Run the matching-arch Flame-Go binary for this .fse.\n")
		}
		fmt.Fprintf(os.Stderr, "  Flame never executes one arch's machine code as another's.\n")
		os.Exit(1)
	}

	// Map codeSize + .bss slack at 0x300000. Fresh mapping is
	// zeroed, which is what .fse .bss needs: objcopy drops NOBITS
	// from the file, so the .fse carries no .bss size at all.
	total := int(hdr.codeSize) + bssSlack
	base, err := mapExec(loadAddr, total)
	if err != nil {
		fmt.Fprintf(os.Stderr, "flame-go: cannot map 0x300000: %v\n", err)
		os.Exit(1)
	}
	defer unmapExec(base, total)
	code := unsafe.Slice((*byte)(unsafe.Pointer(uintptr(base))), int(hdr.codeSize))
	copy(code, data[headerSize:headerSize+int(hdr.codeSize)])

	apiTable := buildAPITab()

	// Raw terminal if stdin is a TTY, so live programs get keys
	// immediately (CliPong polls every 10 ms). Piped stdin stays
	// as-is, so scripted tests work.
	var oldState *term.State
	if term.IsTerminal(int(os.Stdin.Fd())) {
		if st, err := term.MakeRaw(int(os.Stdin.Fd())); err == nil {
			oldState = st
			defer func() { _ = term.Restore(int(os.Stdin.Fd()), oldState) }()
		}
	}

	entry := unsafe.Pointer(uintptr(base) + uintptr(hdr.entryOffset) - headerSize)
	rc := callEntry(entry, unsafe.Pointer(&apiTable[0]))
	if oldState != nil {
		_ = term.Restore(int(os.Stdin.Fd()), oldState)
	}
	os.Exit(int(rc))
}

// buildAPITab returns the 16-entry API v3 table in fse.h order.
// Entries are the .abi0 addresses of the assembly stubs: the
// stubs speak the host's native calling convention for .fse code
// (System V on amd64, AAPCS64 on arm64, LP64 on riscv64).
func buildAPITab() [16]uintptr {
	return [16]uintptr{
		trampPrintAddr(),
		trampPrintU64Addr(),
		trampPrintNewlineAddr(),
		trampReadKeyAddr(),
		trampFileReadAddr(),
		trampFileWriteAddr(),
		trampDirListAddr(),
		trampFileDeleteAddr(),
		trampFileRenameAddr(),
		trampFileMkdirAddr(),
		trampFileExistsAddr(),
		trampFileSizeAddr(),
		trampGetTimeAddr(),
		trampClearScreenAddr(),
		trampSleepMsAddr(),
		trampPollKeyAddr(),
	}
}
