# FisixOS driver pack — auto-detect installer

Asher, 2026-12-07: the installer must bundle **every** custom driver,
auto-detect the machine's specs with `cpu.rs`, and apply the driver
that matches — Tiger Lake gets the Tiger Lake driver, and so on.
It must NOT be one giant file with every CPU in it.

## How it works

```
CPUID + PCI scan
  -> Specs { vendor_intel, family, model, devices }
  -> detect::detect(specs)
  -> first driver in ALL_DRIVERS whose matches() is true
  -> installer applies that driver, shows what it applied
```

- `src/cpu.rs` — decodes CPUID (vendor / family / model).
- `src/pci.rs` — PCI class checks (NVMe, xHCI, Serial IO I2C).
- `src/drivers/mod.rs` — the `CpuDriver` trait + `ALL_DRIVERS`
  registry. **This is the only list the installer uses.**
  `bundled_drivers()` returns it, so the installer bundles
  every driver in the registry automatically.
- `src/drivers/tiger_lake.rs` — Tiger Lake, family 6 model 140.
- `src/drivers/generic.rs` — generic x86_64 fallback, checked
  last, matches everything so install still works on unknown CPUs.
- `src/detect.rs` — `detect()` / `detect_or_generic()`.

## Adding a new CPU driver

1. Copy `src/drivers/tiger_lake.rs` to e.g. `src/drivers/ice_lake.rs`.
2. Change `id()`, `name()`, and the `matches()` family/model.
3. Add one line to `ALL_DRIVERS` in `src/drivers/mod.rs`,
   **before** the generic driver.
4. Run `cargo test` — add a test like the Tiger Lake one.

That's it. No other file to update, no giant file to grow.

## Status

Host-tested with `cargo test` only. Not yet linked into the
freestanding C kernel / EFI installer — that step still needs a
no_std build + panic handler + C link step, same as the rest of
`rust-drivers`. Do not claim the installer runs this until that
step is done and tested in QEMU.
