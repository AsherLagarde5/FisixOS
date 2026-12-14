//! One driver per CPU, one file per driver.
//!
//! This is the rule Asher set on 2026-12-07: do NOT put every CPU
//! driver in one giant file — that would be thousands of lines.
//! Each CPU gets its own file in `src/drivers/`, implementing
//! the `CpuDriver` trait below. Adding a new CPU is:
//!   1. copy `tiger_lake.rs` to e.g. `ice_lake.rs`,
//!   2. fill in its vendor / family / model / name,
//!   3. add one line to the `ALL_DRIVERS` list in `mod.rs`.
//!
//! The installer never hard-codes a driver list. It bundles
//! `ALL_DRIVERS` — every driver in this registry — and at install
//! time `crate::detect::detect()` picks the one that matches the
//! machine's actual specs. No match for a specific CPU? The
//! generic driver is the fallback, so install still works.

use crate::pci;

/// What the installer knows about a machine, from CPUID + PCI scan.
/// `devices` is a list of (class, subclass, prog_if) triples.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Specs {
    pub vendor_intel: bool,
    pub family: u32,
    pub model: u32,
    pub devices: Vec<(u8, u8, u8)>,
    /// CPUID brand string, e.g. "AMD Ryzen Z1 Extreme".
    /// Empty when unknown; brand-matched drivers (AMD
    /// Z-series) then simply do not match.
    pub brand: &'static str,
}

impl Specs {
    pub fn new(vendor_intel: bool, family: u32, model: u32) -> Self {
        Specs { vendor_intel, family, model, devices: Vec::new(), brand: "" }
    }
    pub fn with_brand(mut self, brand: &'static str) -> Self {
        self.brand = brand;
        self
    }
    pub fn with_devices(mut self, devices: &[(u8, u8, u8)]) -> Self {
        self.devices = devices.to_vec();
        self
    }
    pub fn has_nvme(&self) -> bool {
        self.devices.iter().any(|&(c, s, p)| pci::is_nvme(c, s, p))
    }
    pub fn has_xhci(&self) -> bool {
        self.devices.iter().any(|&(c, s, p)| pci::is_xhci(c, s, p))
    }
    pub fn has_serial_io_i2c(&self) -> bool {
        self.devices.iter().any(|&(c, s, _)| pci::is_serial_io_i2c(c, s))
    }
}

/// One custom driver, for one CPU (or one CPU family).
/// `matches` must be specific — a driver only claims machines
/// it actually applies to. The generic driver is the only one
/// allowed to match everything, and it is checked last.
pub trait CpuDriver: Sync {
    /// Short id used by the installer, e.g. "tiger-lake".
    fn id(&self) -> &'static str;
    /// Human name, e.g. "Intel Tiger Lake (i5-1145G7)".
    fn name(&self) -> &'static str;
    /// Does this driver apply to these specs?
    fn matches(&self, specs: &Specs) -> bool;
    /// Human-readable list of what this driver enables on a
    /// matching machine. Used by the installer to show the user
    /// what it applied, e.g. ["NVMe", "xHCI", "Serial IO I2C"].
    fn applies(&self, specs: &Specs) -> Vec<&'static str>;
}

pub mod amd_zseries;
pub mod generic;
pub mod tiger_lake;

/// Every driver the installer bundles. One entry per file.
/// Add a new CPU driver here — one line — and the installer
/// automatically bundles it and can detect it. No other list
/// to update.
pub static ALL_DRIVERS: &[&dyn CpuDriver] = &[
    &tiger_lake::TigerLake,
    &amd_zseries::Z1,
    &amd_zseries::Z1_EXTREME,
    &amd_zseries::Z2,
    &amd_zseries::Z2_EXTREME,
    &generic::GenericX86,
];

/// Ids/names of every bundled driver, for the installer manifest.
pub fn bundled_drivers() -> Vec<(&'static str, &'static str)> {
    ALL_DRIVERS.iter().map(|d| (d.id(), d.name())).collect()
}
