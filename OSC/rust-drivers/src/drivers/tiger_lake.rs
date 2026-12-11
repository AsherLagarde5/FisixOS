//! Intel Tiger Lake driver — e.g. Dell Latitude 5420, i5-1145G7.
//! Family 6, model 140. This is the template for a new CPU driver:
//! copy this file, change the id / name / family / model, and add
//! one line to `ALL_DRIVERS` in `drivers/mod.rs`.
use crate::cpu;
use super::{CpuDriver, Specs};

pub struct TigerLake;

impl CpuDriver for TigerLake {
    fn id(&self) -> &'static str { "tiger-lake" }
    fn name(&self) -> &'static str { "Intel Tiger Lake (i5-1145G7)" }

    fn matches(&self, specs: &Specs) -> bool {
        cpu::is_tiger_lake(specs.vendor_intel, specs.family, specs.model)
    }

    fn applies(&self, specs: &Specs) -> Vec<&'static str> {
        let mut out = vec!["Tiger Lake CPU"];
        if specs.has_nvme() { out.push("NVMe"); }
        if specs.has_xhci() { out.push("xHCI USB"); }
        if specs.has_serial_io_i2c() { out.push("Serial IO I2C (trackpad)"); }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn matches_1145g7_only() {
        let d = TigerLake;
        // i5-1145G7: Intel, family 6, model 140
        assert!(d.matches(&Specs::new(true, 6, 140)));
        // Ice Lake (model 106) is NOT Tiger Lake
        assert!(!d.matches(&Specs::new(true, 6, 106)));
        // Same family/model, wrong vendor, is NOT Tiger Lake
        assert!(!d.matches(&Specs::new(false, 6, 140)));
    }
}
