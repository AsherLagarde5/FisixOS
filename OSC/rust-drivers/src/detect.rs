//! Auto-detect: given a machine's specs (from CPUID + PCI scan),
//! pick the driver the installer should apply.
//!
//! Order matters: `ALL_DRIVERS` is checked in order, specific
//! drivers first, generic last. The first match wins, so a
//! Tiger Lake machine gets `tiger-lake`, never `generic-x86_64`.
use crate::drivers::{CpuDriver, Specs, ALL_DRIVERS};

/// The driver to apply for these specs, or `None` if the
/// registry is empty (it never is — generic always matches).
pub fn detect(specs: &Specs) -> Option<&'static dyn CpuDriver> {
    ALL_DRIVERS.iter().copied().find(|d| d.matches(specs))
}

/// Same as `detect`, but always returns a driver — generic if
/// nothing specific matched.
pub fn detect_or_generic(specs: &Specs) -> &'static dyn CpuDriver {
    detect(specs).unwrap_or(&crate::drivers::generic::GenericX86)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::drivers::Specs;

    fn tiger_lake_specs() -> Specs {
        Specs::new(true, 6, 140)
            .with_devices(&[(0x01, 0x08, 0x02), (0x0C, 0x03, 0x30), (0x0C, 0x80, 0x00)])
    }

    #[test]
    fn tiger_lake_machine_gets_tiger_lake() {
        let d = detect(&tiger_lake_specs()).unwrap();
        assert_eq!(d.id(), "tiger-lake");
        assert_eq!(
            d.applies(&tiger_lake_specs()),
            vec!["Tiger Lake CPU", "NVMe", "xHCI USB", "Serial IO I2C (trackpad)"]
        );
    }

    #[test]
    fn ice_lake_gets_generic_not_tiger_lake() {
        let d = detect(&Specs::new(true, 6, 106)).unwrap();
        assert_eq!(d.id(), "generic-x86_64");
    }

    #[test]
    fn unknown_cpu_gets_generic() {
        let d = detect_or_generic(&Specs::new(false, 15, 107));
        assert_eq!(d.id(), "generic-x86_64");
    }

    #[test]
    fn installer_bundles_every_driver() {
        // The installer bundles ALL_DRIVERS — if a driver is in
        // the registry, it is in the installer. No separate list.
        let bundled = crate::drivers::bundled_drivers();
        assert!(bundled.iter().any(|(id, _)| *id == "tiger-lake"));
        assert!(bundled.iter().any(|(id, _)| *id == "generic-x86_64"));
        assert_eq!(bundled.len(), ALL_DRIVERS.len());
    }
}
