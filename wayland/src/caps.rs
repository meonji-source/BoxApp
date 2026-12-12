//! What the Android side can really allocate and share, decided by testing instead of assumed.
//!
//! Box used to advertise four formats with the LINEAR modifier no matter what the hardware did. A probe on the
//! Xiaomi Pad 8 (tests/gpu/probe) showed the buffers are in fact linear, but stride depends on width and usage
//! (2560 wide -> 2816 px, 1920 wide -> 1920 px), so nothing here may assume width * 4. A GPU buffer layout that is
//! tiled or compressed would be read as garbage by the compositor, so each candidate format is only offered to
//! clients after real buffers of several sizes passed `Ahb::probe_layout` (dma-buf fd, size, CPU view == dma-buf view).
//! If nothing passes, no GPU buffer sharing is offered and clients use shared memory (slower, but correct).

use std::{collections::HashMap, sync::OnceLock};

pub const LINEAR: u64 = 0;
/// "No modifier given": what clients send when they do not use modifiers. Treated as linear.
pub const INVALID: u64 = 0x00ff_ffff_ffff_ffff;

// DRM fourcc codes: the byte order is the name read backwards, in memory.
pub const ARGB8888: u32 = 0x3432_5241;
pub const XRGB8888: u32 = 0x3432_5258;
pub const ABGR8888: u32 = 0x3432_4241;
pub const XBGR8888: u32 = 0x3432_4258;

/// AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM: bytes R, G, B, A in memory.
pub const AHB_R8G8B8A8: u32 = 1;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Format {
    pub fourcc: u32,
    pub name: &'static str,
    pub ahb_format: u32,
    /// The client's bytes are B, G, R, A (ARGB/XRGB as little-endian words); the GPU samples the buffer as R, G, B, A,
    /// so the compositor swaps red and blue. Only valid because the compositor is the buffer's only reader.
    pub swap: bool,
    pub alpha: bool,
}

/// Every format Box could serve. Android allocates more (RGB565, RGB888, 10-bit, FP16, YCbCr), but the compositor's
/// shader and the guest's Turnip import path are not validated for them yet, so they are not candidates.
pub const CANDIDATES: [Format; 4] = [
    Format { fourcc: ARGB8888, name: "ARGB8888", ahb_format: AHB_R8G8B8A8, swap: true, alpha: true },
    Format { fourcc: XRGB8888, name: "XRGB8888", ahb_format: AHB_R8G8B8A8, swap: true, alpha: false },
    Format { fourcc: ABGR8888, name: "ABGR8888", ahb_format: AHB_R8G8B8A8, swap: false, alpha: true },
    Format { fourcc: XBGR8888, name: "XBGR8888", ahb_format: AHB_R8G8B8A8, swap: false, alpha: false },
];

/// Sizes the layout is tested at. 2560x1600 matters: its stride differs from its width.
pub const SAMPLE_SIZES: [(usize, usize); 4] = [(64, 64), (1280, 800), (2560, 1600), (3200, 2000)];

#[derive(Debug, Default)]
pub struct Caps {
    pub formats: Vec<Format>,
    /// One line per decision, for the log and the diagnostics report.
    pub report: Vec<String>,
}

impl Caps {
    #[allow(dead_code)] // used by tests and the diagnostics report
    pub fn find(&self, fourcc: u32) -> Option<&Format> {
        self.formats.iter().find(|f| f.fourcc == fourcc)
    }
}

/// Pure decision logic: `check(ahb_format, size)` says whether a buffer of that format and size passed verification.
pub fn build(candidates: &[Format], sizes: &[(usize, usize)], mut check: impl FnMut(u32, (usize, usize)) -> Result<(), String>) -> Caps {
    let mut memo: HashMap<(u32, (usize, usize)), Result<(), String>> = HashMap::new();
    let mut caps = Caps::default();
    for f in candidates {
        let mut failure = None;
        for &size in sizes {
            let r = memo.entry((f.ahb_format, size)).or_insert_with(|| check(f.ahb_format, size)).clone();
            if let Err(e) = r {
                failure = Some(format!("{}x{}: {e}", size.0, size.1));
                break;
            }
        }
        match failure {
            None => {
                caps.report.push(format!("caps: {} offered (linear, verified at {} sizes)", f.name, sizes.len()));
                caps.formats.push(*f);
            }
            Some(why) => caps.report.push(format!("caps: {} NOT offered: {why}", f.name)),
        }
    }
    caps
}

fn verify() -> Caps {
    build(&CANDIDATES, &SAMPLE_SIZES, |ahb_format, (w, h)| {
        if ahb_format != AHB_R8G8B8A8 {
            return Err("Box allocates RGBA8888 only".into());
        }
        crate::hw::Ahb::alloc(w, h).ok_or_else(|| "allocation failed".to_string())?.probe_layout()
    })
}

/// The verified capabilities, computed once (allocates a few test buffers the first time).
pub fn get() -> &'static Caps {
    static CAPS: OnceLock<Caps> = OnceLock::new();
    CAPS.get_or_init(verify)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn offers_everything_that_passes() {
        let caps = build(&CANDIDATES, &SAMPLE_SIZES, |_, _| Ok(()));
        assert_eq!(caps.formats.len(), 4);
        assert!(caps.find(ARGB8888).unwrap().swap);
        assert!(!caps.find(ABGR8888).unwrap().swap);
    }

    #[test]
    fn one_bad_size_withdraws_the_format() {
        // A layout that is only linear for small buffers must not be advertised.
        let caps = build(&CANDIDATES, &SAMPLE_SIZES, |_, (w, _)| if w >= 2560 { Err("rows not at stride".into()) } else { Ok(()) });
        assert!(caps.formats.is_empty());
        assert!(caps.report.iter().all(|l| l.contains("NOT offered") && l.contains("2560x1600")));
    }

    #[test]
    fn nothing_offered_when_nothing_can_be_verified() {
        let caps = build(&CANDIDATES, &SAMPLE_SIZES, |_, _| Err("no hardware".into()));
        assert!(caps.formats.is_empty());
        assert_eq!(caps.report.len(), 4);
    }

    #[test]
    fn each_buffer_size_is_tested_once_per_ahb_format() {
        let mut calls = 0;
        build(&CANDIDATES, &SAMPLE_SIZES, |_, _| { calls += 1; Ok(()) });
        assert_eq!(calls, SAMPLE_SIZES.len()); // the four fourccs share one AHB format
    }

    #[test]
    fn unknown_format_is_not_found() {
        assert!(build(&CANDIDATES, &SAMPLE_SIZES, |_, _| Ok(())).find(0x3231_564e /* NV12 */).is_none());
    }
}
