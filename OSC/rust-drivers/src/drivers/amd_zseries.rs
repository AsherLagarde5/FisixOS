//! AMD Ryzen Z-series handheld drivers: Z1, Z1 Extreme, Z2,
//! Z2 Extreme (including Ryzen AI Z2 Extreme branding).
//!
//! Mirrors the C classification in kernel/drivers/amd_zseries.c:
//! brand string primarily, CPU family as corroboration
//! (family 25 = Zen 4 Phoenix/Hawk Point class for Z1/Z1
//! Extreme/Z2, family 26 = Zen 5 Strix Point class for
//! Z2 Extreme). Exact model numbers are not required, because
//! only some were verified from public CPUID records; brand +
//! family is the contract, same as the C code.
//!
//! Host-tested only, like the rest of this pack: not linked
//! into the C kernel, not bare-metal verified on Ally /
//! Legion Go hardware.
use super::{CpuDriver, Specs};

fn brand_has(brand: &str, needle: &str) -> bool {
    brand.to_ascii_uppercase().contains(needle)
}

/// Which Z chip a brand/family pair names, if any.
/// Returns the chip id, e.g. "amd-ryzen-z1-extreme".
pub fn classify(brand: &str, family: u32) -> Option<&'static str> {
    let (id, expected_family) = if brand_has(brand, "Z2 EXTREME") {
        ("amd-ryzen-z2-extreme", 26)
    } else if brand_has(brand, "Z1 EXTREME") {
        ("amd-ryzen-z1-extreme", 25)
    } else if brand_has(brand, "Z2 GO") || brand_has(brand, "Z2 A") {
        return None; // real chips, not in this profile set
    } else if brand_has(brand, "Z1") {
        ("amd-ryzen-z1", 25)
    } else if brand_has(brand, "Z2") {
        ("amd-ryzen-z2", 25)
    } else {
        return None;
    };
    if family != expected_family {
        return None;
    }
    Some(id)
}

pub struct AmdZSeries {
    id: &'static str,
    name: &'static str,
}

impl CpuDriver for AmdZSeries {
    fn id(&self) -> &'static str {
        self.id
    }
    fn name(&self) -> &'static str {
        self.name
    }
    fn matches(&self, specs: &Specs) -> bool {
        !specs.vendor_intel
            && classify(specs.brand, specs.family) == Some(self.id)
    }
    fn applies(&self, specs: &Specs) -> Vec<&'static str> {
        let mut out = vec![
            "AMD Z-series handheld profile",
            "Gaming mode auto-enter",
            "GOP framebuffer (RDNA iGPU named, no acceleration)",
        ];
        if specs.has_nvme() {
            out.push("NVMe");
        }
        if specs.has_xhci() {
            out.push("xHCI USB (touch/gamepad)");
        }
        out
    }
}

pub static Z1: AmdZSeries = AmdZSeries {
    id: "amd-ryzen-z1",
    name: "AMD Ryzen Z1 (Zen 4, RDNA 3 4 CU handheld)",
};
pub static Z1_EXTREME: AmdZSeries = AmdZSeries {
    id: "amd-ryzen-z1-extreme",
    name: "AMD Ryzen Z1 Extreme (Zen 4, RDNA 3 12 CU handheld)",
};
pub static Z2: AmdZSeries = AmdZSeries {
    id: "amd-ryzen-z2",
    name: "AMD Ryzen Z2 (Zen 4, RDNA 3 12 CU handheld)",
};
pub static Z2_EXTREME: AmdZSeries = AmdZSeries {
    id: "amd-ryzen-z2-extreme",
    name: "AMD Ryzen Z2 Extreme (Zen 5, RDNA 3.5 16 CU handheld)",
};

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn classifies_all_four() {
        assert_eq!(classify("AMD Ryzen Z1", 25), Some("amd-ryzen-z1"));
        assert_eq!(
            classify("AMD Ryzen Z1 Extreme", 25),
            Some("amd-ryzen-z1-extreme")
        );
        assert_eq!(classify("AMD Ryzen Z2", 25), Some("amd-ryzen-z2"));
        assert_eq!(
            classify("AMD Ryzen Z2 Extreme", 26),
            Some("amd-ryzen-z2-extreme")
        );
        assert_eq!(
            classify("AMD Ryzen AI Z2 Extreme", 26),
            Some("amd-ryzen-z2-extreme")
        );
    }

    #[test]
    fn wrong_family_or_chip_does_not_match() {
        assert_eq!(classify("AMD Ryzen Z1 Extreme", 26), None);
        assert_eq!(classify("AMD Ryzen Z2 Go", 23), None);
        assert_eq!(classify("AMD Ryzen 7 7840U", 25), None);
        // Intel vendor flag blocks a Z match even with the brand.
        let specs = Specs::new(true, 25, 116).with_brand("AMD Ryzen Z1 Extreme");
        assert!(!Z1_EXTREME.matches(&specs));
        let specs = Specs::new(false, 25, 116).with_brand("AMD Ryzen Z1 Extreme");
        assert!(Z1_EXTREME.matches(&specs));
        assert!(!Z1.matches(&specs));
    }
}
