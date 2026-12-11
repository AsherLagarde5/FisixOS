# Rust → .fse, for real

This folder is what makes Rust code actually compile into a
FisixOS `.fse` file. Before it, the pieces existed but did not
work together on current Rust:

- `tools/rust-fse-example.rs` was a single-file starter, and its
  documented build failed on rustc 1.100+: stable refuses custom
  target JSONs, and the JSON itself was out of date
  (`stack-protector` → `supports-stack-protector`,
  `target-c-int-width` / `target-pointer-width` are now numbers,
  not strings). Fixed in `tools/x86_64-unknown-fisix.json`.
- There was no API crate — every Rust program had to copy the
  `FisixApi` struct by hand. Now `fisix/` is that crate.

## Layout

```
tools/rust-fse/
  Cargo.toml            workspace: fisix + apps/hello + apps/clipong
  rust-toolchain.toml   nightly (custom targets need -Z flags)
  build.sh              cargo build + make_fse.py, one command
  fisix/                no_std API bindings (boot/fse.h, API v3)
    src/lib.rs          FisixApi struct + Api wrappers
  apps/hello/           hello world .fse
  apps/clipong/         CliPong, in Rust, from the original
```

## Build

```sh
cd tools/rust-fse
./build.sh hello                    # -> hello.fse
./build.sh clipong                  # -> clipong.fse
./build.sh clipong ../../builtin-tools/compiled/clipong.fse
```

Needs: nightly Rust + `rust-src` (`rustup component add rust-src
--toolchain nightly`), `x86_64-linux-gnu-gcc`, python3.
`build.sh` runs `cargo +nightly build -Zbuild-std=core
-Zjson-target-spec --target tools/x86_64-unknown-fisix.json`,
links with `tools/fse.ld` (base 0x300000, entry `fse_main`),
then `tools/make_fse.py` writes the 64-byte FSE1 header.

## What a Rust .fse can and cannot do

Can: `no_std`, `no_main`, `fse_main(api: *const FisixApi)`,
`print` / `print_u64` / `read_key` / `poll_key` / `sleep_ms` /
`clear_screen` / file I/O, all through the `fisix` crate.
Cannot: `std`, `alloc`/heap, `crossterm`, threads, files
outside the API table. That is why the original CliPong
(`builtin-tools/clipong/`, std + crossterm) is ported here
in `apps/clipong/` with Fisix API calls instead of crossterm —
same game rules (60x20, first to 5, same ball/paddle math),
not a direct compile of the original.

## Adding a new Rust app

1. Copy `apps/hello/` to `apps/<name>/`, rename the package
   to `fisix-<name>` in its `Cargo.toml`.
2. Add it to `members` in the workspace `Cargo.toml`.
3. Write `src/main.rs` with `#![no_std] #![no_main]` and a
   `#[no_mangle] pub extern "C" fn fse_main(...)`.
4. `./build.sh <name>`

## Status

Host-built and verified: `hello.fse` and `clipong.fse` build
with `cargo`, have a valid FSE1 header (`fse-maker.py info`),
and actually run — hello prints and returns 0, CliPong draws
the board, the ball moves, the CPU paddle tracks it, and it
quits cleanly on 'q' (return 0). Not yet run in FisixOS itself
— that needs booting the ISO with the new .fse in SYSTEM/APPS,
which is the next test, not claimed here. To ship the Rust
CliPong instead of the C one:
`./build.sh clipong ../../builtin-tools/compiled/clipong.fse`

## Multi-arch (2026-12-07)

`.fse` is no longer x86-64-only: the header carries the arch
in `reserved[0]` (`boot/fse.h`: 0 x86-64, 1 AArch64, 2 RISC-V
64). Rust targets exist for all three
(`tools/x86_64-unknown-fisix.json`,
`tools/aarch64-unknown-fisix.json`,
`tools/riscv64-unknown-fisix.json`; the RISC-V one needs
`"llvm-abiname": "lp64d"`), and `build.sh` takes `--arch`:

```sh
./build.sh hello hello-aarch64.fse --arch aarch64
./build.sh hello hello-riscv64.fse --arch riscv64
```

The `fisix` crate provides freestanding `memcpy`/`memmove`/
`memset` — LLVM lowers slice copies to those, and a `.fse`
has no libc (the aarch64 build was the one that first needed
them). Verified 2026-12-07: Rust hello builds and runs live
under Flame-Go on all three arches (x86-64 native, AArch64
and RISC-V 64 under qemu-user), and Rust clipong builds and
plays live on AArch64.
