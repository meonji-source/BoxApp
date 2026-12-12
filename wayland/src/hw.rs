//! Window buffers the compositor allocates itself (Android hardware buffers), shared with clients as dma-bufs.
//! A client whose GPU driver can import dma-bufs draws straight into them and this process's GPU samples them:
//! no pixel is copied. See protocol/box-buffers-v1.xml.

use smithay::reexports::wayland_server::protocol::wl_buffer::WlBuffer;
use std::{ffi::c_void, sync::Arc};

/// An Android AHardwareBuffer (RGBA8888, linear, CPU+GPU usable).
pub struct Ahb {
    pub ptr: *mut c_void,
    pub width: usize,
    pub height: usize,
    pub stride_px: usize,
    /// Never reused, unlike the pointer: lets the renderer keep a texture per buffer without mistaking a new buffer for an old one.
    pub serial: u64,
}
static SERIAL: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
static LIVE: std::sync::atomic::AtomicI64 = std::sync::atomic::AtomicI64::new(0);
/// How many hardware buffers exist right now.
pub fn live_buffers() -> i64 {
    LIVE.load(std::sync::atomic::Ordering::Relaxed)
}
pub fn next_serial() -> u64 {
    LIVE.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    SERIAL.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
}
// SAFETY: AHardwareBuffer is reference counted and thread safe.
unsafe impl Send for Ahb {}
unsafe impl Sync for Ahb {}

/// The buffer a window currently shows, held (unreleased) until the client attaches another.
pub struct HwFrame {
    pub buffer: WlBuffer,
    pub ahb: Arc<Ahb>,
    /// The client's pixels are B,G,R,A in memory (wl_shm argb/xrgb); the texture sees them as R,G,B,A.
    pub swap: bool,
    pub alpha: bool,
}

pub struct BoxBufferData {
    pub ahb: Arc<Ahb>,
    pub swap: bool,
    /// The format has an alpha channel (premultiplied, as Wayland defines it).
    pub alpha: bool,
}

use crate::State;
use smithay::reexports::wayland_server::{
    protocol::wl_buffer, Client, DataInit, Dispatch, DisplayHandle, GlobalDispatch, New, Resource,
};
use std::os::fd::{AsFd, OwnedFd};

#[cfg(target_os = "android")]
mod ffi;
#[cfg(not(target_os = "android"))]
mod ffi {
    use super::*;
    impl Ahb {
        pub fn alloc(_: usize, _: usize) -> Option<Ahb> {
            None
        }
        pub fn dma_buf(&self) -> Option<OwnedFd> {
            None
        }
        pub fn probe_layout(&self) -> Result<(), String> {
            Err("not running on Android: there are no hardware buffers to verify".into())
        }
    }
}

/// Largest buffer (width x height in pixels) Box will allocate for a client. Android allocated up to 8192x8192
/// (256 MiB) on the Xiaomi Pad 8, but a client asking for that is a runaway, not a window, and the tablet has
/// little free memory. Override with BOX_MAX_BUFFER_PIXELS.
pub const DEFAULT_MAX_PIXELS: u64 = 8192 * 8192;
pub fn max_pixels() -> u64 {
    static MAX: std::sync::OnceLock<u64> = std::sync::OnceLock::new();
    *MAX.get_or_init(|| std::env::var("BOX_MAX_BUFFER_PIXELS").ok().and_then(|v| v.parse().ok()).filter(|&n| n > 0).unwrap_or(DEFAULT_MAX_PIXELS))
}

impl Drop for Ahb {
    fn drop(&mut self) {
        if self.serial != 0 {
            LIVE.fetch_sub(1, std::sync::atomic::Ordering::Relaxed);
        }
        #[cfg(target_os = "android")]
        if !self.ptr.is_null() {
            ffi::release(self.ptr);
        }
    }
}

mod proto {
    use smithay::reexports::wayland_server::{self, protocol::*};
    #[allow(unused_imports)]
    use smithay::reexports::wayland_server::backend as wayland_backend;
    pub mod __interfaces {
        use smithay::reexports::wayland_server::{backend as wayland_backend, protocol::__interfaces::*};
        wayland_scanner::generate_interfaces!("protocol/box-buffers-v1.xml");
    }
    use self::__interfaces::*;
    wayland_scanner::generate_server_code!("protocol/box-buffers-v1.xml");
}
use proto::box_buffers_v1::{self, BoxBuffersV1};

pub fn create_global(dh: &DisplayHandle) {
    dh.create_global::<State, BoxBuffersV1, ()>(1, ());
}

impl GlobalDispatch<BoxBuffersV1, ()> for State {
    fn bind(_: &mut State, _: &DisplayHandle, _: &Client, resource: New<BoxBuffersV1>, _: &(), init: &mut DataInit<'_, State>) {
        init.init(resource, ());
    }
}

impl Dispatch<BoxBuffersV1, ()> for State {
    fn request(state: &mut State, _: &Client, resource: &BoxBuffersV1, request: box_buffers_v1::Request, _: &(), _: &DisplayHandle, init: &mut DataInit<'_, State>) {
        match request {
            box_buffers_v1::Request::GetStride { width, height } => {
                let bytes = Ahb::alloc(width.max(0) as usize, height.max(0) as usize).map(|a| (a.stride_px * 4) as i32).unwrap_or(0);
                resource.stride(width, height, bytes);
            }
            box_buffers_v1::Request::CreateBuffer { id, width, height, format } => {
                let made = Ahb::alloc(width.max(0) as usize, height.max(0) as usize).and_then(|a| a.dma_buf().map(|fd: OwnedFd| (a, fd)));
                match made {
                    Some((ahb, fd)) => {
                        let sizes = i32::try_from(ahb.stride_px * 4).ok().zip(ahb.stride_px.checked_mul(4).and_then(|b| b.checked_mul(ahb.height)).and_then(|n| i32::try_from(n).ok()));
                        let Some((stride, size)) = sizes else {
                            crate::log(&format!("hardware buffer {width}x{height}: size does not fit the protocol"));
                            let _ = init.init(id, BoxBufferData { ahb: Arc::new(Ahb { ptr: std::ptr::null_mut(), width: 0, height: 0, stride_px: 0, serial: 0 }), swap: false, alpha: false });
                            resource.post_error(0u32, "buffer too large".to_string());
                            return;
                        };
                        // wl_shm Argb8888 = 0, Xrgb8888 = 1: bytes B,G,R,A. Anything else is taken as R,G,B,A.
                        let swap = matches!(format, 0 | 1);
                        let ahb = Arc::new(ahb);
                        state.dmabufs.add(&fd, &ahb);
                        let buffer = init.init(id, BoxBufferData { ahb, swap, alpha: matches!(format, 0 | 0x3432_4241) });
                        resource.buffer_fd(&buffer, fd.as_fd(), stride, size);
                    }
                    None => {
                        // The client's object must exist; it is told, and clients fall back to shared memory.
                        let _ = init.init(id, BoxBufferData { ahb: Arc::new(Ahb { ptr: std::ptr::null_mut(), width: 0, height: 0, stride_px: 0, serial: 0 }), swap: false, alpha: false });
                        crate::log(&format!("hardware buffer {width}x{height} could not be allocated"));
                        resource.post_error(0u32, "cannot allocate a hardware buffer".to_string());
                    }
                }
            }
            box_buffers_v1::Request::Destroy => {}
        }
    }
}

impl Dispatch<wl_buffer::WlBuffer, BoxBufferData> for State {
    fn request(_: &mut State, _: &Client, _: &wl_buffer::WlBuffer, _: wl_buffer::Request, _: &BoxBufferData, _: &DisplayHandle, _: &mut DataInit<'_, State>) {}
}
