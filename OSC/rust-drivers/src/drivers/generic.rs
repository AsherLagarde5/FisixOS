//! Generic x86_64 fallback driver. Matches everything, checked
//! LAST, so a specific driver always wins over it. Install still
//! works on an unknown CPU — just with no CPU-specific extras.
use super::{CpuDriver, Specs};

pub struct GenericX86;

impl CpuDriver for GenericX86 {
    fn id(&self) -> &'static str { "generic-x86_64" }
    fn name(&self) -> &'static str { "Generic x86_64 (no CPU-specific driver)" }

    fn matches(&self, _specs: &Specs) -> bool { true }

    fn applies(&self, _specs: &Specs) -> Vec<&'static str> {
        vec!["Generic x86_64"]
    }
}
