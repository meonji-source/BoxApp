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

// DRM fourcc codes: the byte order is the name read backwards, in memory.
const ARGB8888: u32 = 0x3432_5241;
const XRGB8888: u32 = 0x3432_5258;
const ABGR8888: u32 = 0x3432_4241;
const XBGR8888: u32 = 0x3432_4258;
const FORMATS: [u32; 4] = [ARGB8888, XRGB8888, ABGR8888, XBGR8888];
const LINEAR: u64 = 0;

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

pub fn create_global(dh: &DisplayHandle) {
    dh.create_global::<State, ZwpLinuxDmabufV1, ()>(6, ());
}

impl GlobalDispatch<ZwpLinuxDmabufV1, ()> for State {
    fn bind(_: &mut State, _: &DisplayHandle, _: &Client, resource: New<ZwpLinuxDmabufV1>, _: &(), init: &mut DataInit<'_, State>) {
        let dmabuf = init.init(resource, ());
        // Version 3 learns the formats from modifier events, older versions from format events; version 4 and
        // above get them through feedback instead, and must not receive the deprecated events.
        match dmabuf.version() {
            0..=2 => {
                for f in FORMATS {
                    dmabuf.format(f);
                }
            }
            3 => {
                for f in FORMATS {
                    dmabuf.modifier(f, (LINEAR >> 32) as u32, LINEAR as u32);
                }
            }
            _ => {}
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
    let mut table = Vec::new();
    for f in FORMATS {
        table.extend_from_slice(&f.to_ne_bytes());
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
    let indices: Vec<u8> = (0..FORMATS.len() as u16).flat_map(|i| i.to_ne_bytes()).collect();
    let v = fb.version();
    crate::log(&format!(
        "dmabuf feedback: client at version {}, {} formats, tranche {}{}",
        v,
        FORMATS.len(),
        if v >= 6 { "sampling" } else { "no flags" },
        if v < 6 { ", main device event" } else { "" }
    ));
    // Older clients need the main device event; version 6 clients read the device from the tranches instead.
    if v < 6 {
        fb.main_device(device.clone());
    }
    fb.format_table(fd.as_fd(), table.len() as u32);
    fb.tranche_target_device(device);
    fb.tranche_formats(indices);
    if v >= 6 {
        // Version 6 requires at least one flag per tranche. Box samples the client's buffers as EGL textures,
        // which is what the sampling flag describes.
        fb.tranche_flags(TrancheFlags::Sampling);
    }
    fb.tranche_done();
    fb.done();
}

impl Dispatch<ZwpLinuxDmabufFeedbackV1, ()> for State {
    fn request(_: &mut State, _: &Client, _: &ZwpLinuxDmabufFeedbackV1, _: zwp_linux_dmabuf_feedback_v1::Request, _: &(), _: &DisplayHandle, _: &mut DataInit<'_, State>) {}
}

#[derive(Default)]
pub struct ParamsData {
    /// The one plane a linear RGB buffer has: its descriptor.
    plane: Mutex<Option<OwnedFd>>,
}

impl Dispatch<ZwpLinuxBufferParamsV1, ParamsData> for State {
    fn request(state: &mut State, client: &Client, params: &ZwpLinuxBufferParamsV1, request: zwp_linux_buffer_params_v1::Request, data: &ParamsData, dh: &DisplayHandle, init: &mut DataInit<'_, State>) {
        match request {
            zwp_linux_buffer_params_v1::Request::Add { fd, plane_idx, .. } => {
                let mut plane = data.plane.lock().unwrap();
                if plane_idx != 0 || plane.is_some() {
                    crate::log(&format!("dmabuf: add plane {plane_idx} refused (already set: {})", plane.is_some()));
                    params.post_error(ParamsError::PlaneIdx, "Box takes single-plane buffers only".to_string());
                } else {
                    *plane = Some(fd);
                }
            }
            zwp_linux_buffer_params_v1::Request::Create { width, height, format, .. } => {
                match found(state, data, width, height, format) {
                    Some(buffer) => match client.create_resource::<WlBuffer, BoxBufferData, State>(dh, 1, buffer) {
                        Ok(b) => params.created(&b),
                        Err(_) => params.failed(),
                    },
                    None => {
                        crate::log("dmabuf: create of an unknown buffer failed");
                        params.failed()
                    }
                }
            }
            zwp_linux_buffer_params_v1::Request::CreateImmed { buffer_id, width, height, format, .. } => {
                // A buffer Box does not know about shows nothing (a null hardware buffer is released at once) instead
                // of ending the client's connection.
                let buffer = found(state, data, width, height, format).unwrap_or_else(|| {
                    crate::log(&format!("dmabuf: a client sent a buffer that Box did not allocate ({width}x{height}); it will not be shown"));
                    BoxBufferData { ahb: Arc::new(Ahb { ptr: std::ptr::null_mut(), width: 0, height: 0, stride_px: 0, serial: 0 }), swap: false, alpha: false }
                });
                init.init(buffer_id, buffer);
            }
            _ => {}
        }
    }
}

fn found(state: &State, data: &ParamsData, _width: i32, _height: i32, format: u32) -> Option<BoxBufferData> {
    let plane = data.plane.lock().unwrap();
    let ahb = state.dmabufs.find(plane.as_ref()?)?;
    // The buffer is shared memory seen as R,G,B,A; a client drawing "ARGB8888" put B,G,R,A bytes in it.
    Some(BoxBufferData { ahb, swap: matches!(format, ARGB8888 | XRGB8888), alpha: matches!(format, ARGB8888 | ABGR8888) })
}
