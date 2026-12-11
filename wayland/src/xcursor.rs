//! Reads X cursor files (the Breeze theme in the guest) so the compositor can draw named pointer shapes itself.

use std::path::{Path, PathBuf};
use std::sync::Arc;

pub struct Frame {
    pub width: usize,
    pub height: usize,
    pub xhot: i32,
    pub yhot: i32,
    pub delay_ms: u32,
    /// Premultiplied RGBA, one u32 per pixel (bytes r, g, b, a).
    pub pixels: Vec<u32>,
}

/// A theme's cursor files, looked up inside the guest's root file system.
pub struct Theme {
    rootfs: PathBuf,
    dirs: Vec<PathBuf>,
}

impl Theme {
    pub fn new(rootfs: &Path) -> Theme {
        let icons = rootfs.join("usr/share/icons");
        let dirs = ["breeze_cursors", "default", "Adwaita"].iter().map(|n| icons.join(n).join("cursors")).collect();
        Theme { rootfs: rootfs.to_path_buf(), dirs }
    }

    /// The frames of the first of `names` that the theme has, at the size closest to `target` pixels.
    pub fn load(&self, names: &[&str], target: u32) -> Option<Arc<Vec<Frame>>> {
        for dir in &self.dirs {
            for name in names {
                if let Some(bytes) = self.read(&dir.join(name)) {
                    if let Some(frames) = parse(&bytes, target) {
                        return Some(Arc::new(frames));
                    }
                }
            }
        }
        None
    }

    /// Reads a file, following symlinks inside the guest (an absolute link points into the guest, not at the phone).
    fn read(&self, path: &Path) -> Option<Vec<u8>> {
        let mut current = path.to_path_buf();
        for _ in 0..8 {
            let meta = std::fs::symlink_metadata(&current).ok()?;
            if !meta.file_type().is_symlink() {
                return std::fs::read(&current).ok();
            }
            let target = std::fs::read_link(&current).ok()?;
            current = if target.is_absolute() { self.rootfs.join(target.strip_prefix("/").ok()?) } else { current.parent()?.join(target) };
        }
        None
    }
}

fn u32_at(b: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(at..at + 4)?.try_into().ok()?))
}

fn parse(b: &[u8], target: u32) -> Option<Vec<Frame>> {
    if b.get(0..4)? != b"Xcur" {
        return None;
    }
    let count = u32_at(b, 12)? as usize;
    // Each table entry: chunk type, nominal size, file position. Image chunks are type 0xfffd0002.
    let mut images: Vec<(u32, usize)> = Vec::new();
    for i in 0..count.min(4096) {
        let at = 16 + i * 12;
        if u32_at(b, at)? == 0xfffd_0002 {
            images.push((u32_at(b, at + 4)?, u32_at(b, at + 8)? as usize));
        }
    }
    let size = images.iter().map(|(s, _)| *s).min_by_key(|s| s.abs_diff(target))?;
    let mut frames = Vec::new();
    for (_, pos) in images.into_iter().filter(|(s, _)| *s == size) {
        let (width, height) = (u32_at(b, pos + 16)? as usize, u32_at(b, pos + 20)? as usize);
        if width == 0 || height == 0 || width > 512 || height > 512 {
            return None;
        }
        let (xhot, yhot, delay_ms) = (u32_at(b, pos + 24)? as i32, u32_at(b, pos + 28)? as i32, u32_at(b, pos + 32)?);
        let mut pixels = Vec::with_capacity(width * height);
        for p in 0..width * height {
            let argb = u32_at(b, pos + 36 + p * 4)?;
            let [bl, g, r, a] = argb.to_le_bytes();
            pixels.push(u32::from_le_bytes([r, g, bl, a]));
        }
        frames.push(Frame { width, height, xhot, yhot, delay_ms, pixels });
    }
    (!frames.is_empty()).then_some(frames)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn le(v: u32) -> [u8; 4] {
        v.to_le_bytes()
    }

    #[test]
    fn reads_a_two_frame_cursor() {
        let mut f = b"Xcur".to_vec();
        for v in [16u32, 0x10000, 2] { f.extend(le(v)); }
        let toc_end = 16 + 2 * 12;
        let chunk = 36 + 4; // 1x1 image
        for (i, _) in (0..2).enumerate() {
            for v in [0xfffd_0002u32, 24, (toc_end + i * chunk) as u32] { f.extend(le(v)); }
        }
        for delay in [10u32, 20] {
            for v in [36u32, 0xfffd_0002, 24, 1, 1, 1, 3, 4, delay, 0x80402010] { f.extend(le(v)); }
        }
        let frames = parse(&f, 24).unwrap();
        assert_eq!(frames.len(), 2);
        assert_eq!((frames[0].xhot, frames[0].yhot, frames[1].delay_ms), (3, 4, 20));
        // ARGB 0x80402010: a=0x80 r=0x40 g=0x20 b=0x10 -> bytes r,g,b,a
        assert_eq!(frames[0].pixels[0].to_le_bytes(), [0x40, 0x20, 0x10, 0x80]);
    }
}
