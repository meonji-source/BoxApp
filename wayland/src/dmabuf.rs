//! zwp_linux_dmabuf_v1, so a desktop compositor running inside the Linux system (KWin, Mutter, ...) believes it has a GPU
//! it can allocate dma-bufs on, and sends its frames to Box that way. Android's EGL and Vulkan cannot import dma-bufs
//! that another driver allocated, so every buffer a client submits must be one Box itself allocated and handed out
//! through box_buffers_v1. They are recognised by the identity of their dma-buf (device and inode), which stays the same
//! however many times the descriptor is duplicated. A buffer Box did not allocate is shown as nothing.

use crate::hw::{Ahb, BoxBufferData};
use crate::State;
use smithay::reexports::{
    wayland_protocols::wp::linux_dmabuf::zv1::server::{
        zwp_linux_buffer_params_v1::{self, Error as ParamsError, ZwpLinuxBufferParamsV1},
        zwp_linux_dmabuf_feedback_v1::{self, TrancheFlags, ZwpLinuxDmabufFeedbackV1},
        zwp_linux_dmabuf_v1::{self, ZwpLinuxDmabufV1},
    },
    wayland_server::{protocol::wl_buffer::WlBuffer, Client, DataInit, Dispatch, DisplayHandle, GlobalDispatch, New, Resource},
};
use std::{
    collections::HashMap,
    os::fd::{AsFd, AsRawFd, FromRawFd, OwnedFd},
    sync::{Arc, Mutex, Weak},
};

/// The render node the compositor claims to have: DRM render node 226:128, like /dev/dri/renderD128.
/// The guest's libdrm stand-in answers a lookup of this number with a path that can be opened.
pub const DEVICE: u64 = (226 << 8) | 128;

use crate::caps::{self, Format, INVALID, LINEAR};

/// Which dma-buf is which hardware buffer.
#[derive(Default)]
pub struct Registry(HashMap<(u64, u64), Weak<Ahb>>);

impl Registry {
    pub fn add(&mut self, fd: &impl AsRawFd, ahb: &Arc<Ahb>) {
        self.0.retain(|_, w| w.strong_count() > 0);
        if let Some(key) = identity(fd.as_raw_fd()) {
            self.0.insert(key, Arc::downgrade(ahb));
        }
    }
    fn find(&self, fd: &impl AsRawFd) -> Option<Arc<Ahb>> {
        identity(fd.as_raw_fd()).and_then(|k| self.0.get(&k)).and_then(Weak::upgrade)
    }
}

fn identity(fd: i32) -> Option<(u64, u64)> {
    let mut st: libc::stat = unsafe { std::mem::zeroed() };
    (unsafe { libc::fstat(fd, &mut st) } == 0).then_some((st.st_dev as u64, st.st_ino as u64))
}

/// Offers zwp_linux_dmabuf_v1 with the formats that passed verification (caps.rs). Returns false, offering nothing, when none did.
pub fn create_global(dh: &DisplayHandle) -> bool {
    if caps::get().formats.is_empty() {
        crate::log("dmabuf: no verified buffer format, zwp_linux_dmabuf_v1 is not offered");
        return false;
    }
    dh.create_global::<State, ZwpLinuxDmabufV1, ()>(4, ());
    true
}

impl GlobalDispatch<ZwpLinuxDmabufV1, ()> for State {
    fn bind(_: &mut State, _: &DisplayHandle, _: &Client, resource: New<ZwpLinuxDmabufV1>, _: &(), init: &mut DataInit<'_, State>) {
        let dmabuf = init.init(resource, ());
        // Versions before 4 learn the formats from events; newer ones also get them through feedback.
        if dmabuf.version() >= 3 {
            for f in &caps::get().formats {
                dmabuf.modifier(f.fourcc, (LINEAR >> 32) as u32, LINEAR as u32);
            }
        } else {
            for f in &caps::get().formats {
                dmabuf.format(f.fourcc);
            }
        }
    }
}

impl Dispatch<ZwpLinuxDmabufV1, ()> for State {
    fn request(_: &mut State, _: &Client, _: &ZwpLinuxDmabufV1, request: zwp_linux_dmabuf_v1::Request, _: &(), _: &DisplayHandle, init: &mut DataInit<'_, State>) {
        match request {
            zwp_linux_dmabuf_v1::Request::CreateParams { params_id } => {
                init.init(params_id, ParamsData::default());
            }
            zwp_linux_dmabuf_v1::Request::GetDefaultFeedback { id } => send_feedback(&init.init(id, ())),
            zwp_linux_dmabuf_v1::Request::GetSurfaceFeedback { id, .. } => send_feedback(&init.init(id, ())),
            _ => {}
        }
    }
}

fn send_feedback(fb: &ZwpLinuxDmabufFeedbackV1) {
    // The format table: 16 bytes per entry (format, padding, modifier), shared as a file.
    let formats = &caps::get().formats;
    let mut table = Vec::new();
    for f in formats {
        table.extend_from_slice(&f.fourcc.to_ne_bytes());
        table.extend_from_slice(&0u32.to_ne_bytes());
        table.extend_from_slice(&LINEAR.to_ne_bytes());
    }
    let fd = unsafe { libc::syscall(libc::SYS_memfd_create, c"box-dmabuf-formats".as_ptr(), 1 /* MFD_CLOEXEC */) };
    if fd < 0 {
        return;
    }
    let fd = unsafe { OwnedFd::from_raw_fd(fd as i32) };
    if unsafe { libc::write(fd.as_raw_fd(), table.as_ptr().cast(), table.len()) } != table.len() as isize {
        return;
    }
    let device = DEVICE.to_ne_bytes().to_vec();
    let indices: Vec<u8> = (0..formats.len() as u16).flat_map(|i| i.to_ne_bytes()).collect();
    fb.main_device(device.clone());
    fb.format_table(fd.as_fd(), table.len() as u32);
    fb.tranche_target_device(device);
    fb.tranche_formats(indices);
    fb.tranche_flags(TrancheFlags::empty());
    fb.tranche_done();
    fb.done();
}

impl Dispatch<ZwpLinuxDmabufFeedbackV1, ()> for State {
    fn request(_: &mut State, _: &Client, _: &ZwpLinuxDmabufFeedbackV1, _: zwp_linux_dmabuf_feedback_v1::Request, _: &(), _: &DisplayHandle, _: &mut DataInit<'_, State>) {}
}

/// The one plane a linear RGB buffer has, as the client described it.
struct Plane {
    fd: OwnedFd,
    offset: u32,
    stride: u32,
    modifier: u64,
}

#[derive(Default)]
pub struct ParamsData {
    plane: Mutex<Option<Plane>>,
}

/// What a client says about the buffer it submits.
pub struct Claim {
    pub width: i32,
    pub height: i32,
    pub format: u32,
    pub flags: u32,
    pub offset: u32,
    pub stride: u32,
    pub modifier: u64,
}

/// Why the buffer the client describes cannot be what Box allocated, or None when the description fits it. Identity
/// (the dma-buf) only says *which* hardware buffer this is; the client must also describe its real layout, otherwise
/// the compositor would sample memory with a different stride than the client drew with.
pub fn claim_error(c: &Claim, ahb_width: usize, ahb_height: usize, ahb_stride_bytes: usize, formats: &[Format]) -> Option<String> {
    if c.flags != 0 {
        return Some(format!("flags 0x{:x} (y-invert, interlaced) are not supported", c.flags));
    }
    if !formats.iter().any(|f| f.fourcc == c.format) {
        return Some(format!("format 0x{:08x} is not one Box offers", c.format));
    }
    if c.modifier != LINEAR && c.modifier != INVALID {
        return Some(format!("modifier 0x{:x} is not linear", c.modifier));
    }
    if c.offset != 0 {
        return Some(format!("offset {} (Box buffers start at 0)", c.offset));
    }
    if c.width <= 0 || c.height <= 0 || c.width as usize > ahb_width || c.height as usize > ahb_height {
        return Some(format!("{}x{} does not fit the {}x{} buffer", c.width, c.height, ahb_width, ahb_height));
    }
    if c.stride as usize != ahb_stride_bytes {
        return Some(format!("stride {} but the buffer's rows are {} bytes", c.stride, ahb_stride_bytes));
    }
    None
}

impl Dispatch<ZwpLinuxBufferParamsV1, ParamsData> for State {
    fn request(state: &mut State, client: &Client, params: &ZwpLinuxBufferParamsV1, request: zwp_linux_buffer_params_v1::Request, data: &ParamsData, dh: &DisplayHandle, init: &mut DataInit<'_, State>) {
        match request {
            zwp_linux_buffer_params_v1::Request::Add { fd, plane_idx, offset, stride, modifier_hi, modifier_lo } => {
                let mut plane = data.plane.lock().unwrap();
                if plane_idx != 0 || plane.is_some() {
                    crate::log(&format!("dmabuf: add plane {plane_idx} refused (already set: {})", plane.is_some()));
                    params.post_error(ParamsError::PlaneIdx, "Box takes single-plane buffers only".to_string());
                } else {
                    *plane = Some(Plane { fd, offset, stride, modifier: ((modifier_hi as u64) << 32) | modifier_lo as u64 });
                }
            }
            zwp_linux_buffer_params_v1::Request::Create { width, height, format, flags } => {
                match found(state, data, width, height, format, flags.into()) {
                    Ok(buffer) => match client.create_resource::<WlBuffer, BoxBufferData, State>(dh, 1, buffer) {
                        Ok(b) => params.created(&b),
                        Err(_) => params.failed(),
                    },
                    Err(why) => {
                        crate::log(&format!("dmabuf: create refused: {why}"));
                        params.failed()
                    }
                }
            }
            zwp_linux_buffer_params_v1::Request::CreateImmed { buffer_id, width, height, format, flags } => {
                // A buffer that is not Box's, or that is described wrongly, shows nothing (a null hardware buffer is
                // released at once) instead of ending the client's connection.
                let buffer = found(state, data, width, height, format, flags.into()).unwrap_or_else(|why| {
                    crate::log(&format!("dmabuf: buffer {width}x{height} refused, it will not be shown: {why}"));
                    BoxBufferData { ahb: Arc::new(Ahb { ptr: std::ptr::null_mut(), width: 0, height: 0, stride_px: 0, serial: 0 }), swap: false, alpha: false }
                });
                init.init(buffer_id, buffer);
            }
            _ => {}
        }
    }
}

fn found(state: &State, data: &ParamsData, width: i32, height: i32, format: u32, flags: u32) -> Result<BoxBufferData, String> {
    let plane = data.plane.lock().unwrap();
    let plane = plane.as_ref().ok_or("no plane was added")?;
    let ahb = state.dmabufs.find(&plane.fd).ok_or("Box did not allocate this dma-buf")?;
    let claim = Claim { width, height, format, flags, offset: plane.offset, stride: plane.stride, modifier: plane.modifier };
    let formats = &caps::get().formats;
    if let Some(why) = claim_error(&claim, ahb.width, ahb.height, ahb.stride_px * 4, formats) {
        return Err(why);
    }
    let f = formats.iter().find(|f| f.fourcc == format).ok_or("format vanished")?;
    Ok(BoxBufferData { ahb, swap: f.swap, alpha: f.alpha })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::caps::{ABGR8888, ARGB8888, CANDIDATES, XRGB8888};

    fn claim() -> Claim {
        Claim { width: 2560, height: 1600, format: ARGB8888, flags: 0, offset: 0, stride: 11264, modifier: LINEAR }
    }
    fn check(c: &Claim) -> Option<String> {
        claim_error(c, 2560, 1600, 11264, &CANDIDATES) // the Pad's real stride for 2560 wide: 2816 px
    }

    #[test]
    fn a_correct_description_is_accepted() {
        assert_eq!(check(&claim()), None);
        assert_eq!(check(&Claim { modifier: INVALID, format: XRGB8888, ..claim() }), None);
    }

    #[test]
    fn stride_must_be_the_real_one_not_width_times_four() {
        let why = check(&Claim { stride: 2560 * 4, ..claim() }).unwrap();
        assert!(why.contains("stride"), "{why}");
    }

    #[test]
    fn tiled_modifiers_offsets_flags_and_formats_are_refused() {
        assert!(check(&Claim { modifier: 0x0500_0000_0000_0001, ..claim() }).unwrap().contains("modifier"));
        assert!(check(&Claim { offset: 4096, ..claim() }).unwrap().contains("offset"));
        assert!(check(&Claim { flags: 1, ..claim() }).unwrap().contains("flags"));
        assert!(check(&Claim { format: 0x3231_564e, ..claim() }).unwrap().contains("format"));
    }

    #[test]
    fn size_larger_than_the_buffer_is_refused_smaller_is_allowed() {
        assert!(check(&Claim { width: 2561, ..claim() }).is_some());
        assert!(check(&Claim { height: 0, ..claim() }).is_some());
        assert_eq!(check(&Claim { width: 2500, height: 1500, ..claim() }), None);
    }

    #[test]
    fn a_format_the_device_failed_to_verify_is_refused() {
        let only_abgr: Vec<Format> = CANDIDATES.iter().copied().filter(|f| f.fourcc == ABGR8888).collect();
        assert!(claim_error(&claim(), 2560, 1600, 11264, &only_abgr).is_some());
    }
}
