//! Window buffers the compositor allocates itself (Android hardware buffers), shared with clients as dma-bufs.
//! A client whose GPU driver can import dma-bufs draws straight into them and this process's GPU samples them:
//! no pixel is copied. See protocol/box-buffers-v1.xml.

use smithay::reexports::wayland_server::protocol::wl_buffer::WlBuffer;
use std::{
    collections::HashMap,
    ffi::c_void,
    sync::{Arc, LazyLock, Mutex},
};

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
/// Above this many live buffers at once, say so once: a client is holding buffers it never shows (a leak),
/// and every one of them is memory Box cannot reuse.
const MAX_LIVE: i64 = 96;
static PRESSURE_SAID: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// Released hardware buffers waiting to be handed out again, keyed by size. When the compositor stops showing a
/// buffer (it sends the client the `wl_buffer.release` event) or the client destroys the buffer object, its memory
/// joins the queue for its size; the next `create_buffer` of that size takes one out instead of asking the allocator
/// for fresh memory. A client drawing faster than the screen then rotates through the same few buffers (a queue:
/// one shown, one being drawn, one waiting) with no new allocations between frames.
const POOL_PER_SIZE: usize = 3;
const POOL_TOTAL: usize = 12;
static POOL: LazyLock<Mutex<HashMap<(usize, usize), Vec<Arc<Ahb>>>>> = LazyLock::new(|| Mutex::new(HashMap::new()));

/// A buffer no longer shown by the compositor: queue it for reuse if the queue has room, else let it go.
pub fn recycle(ahb: Arc<Ahb>) {
    if ahb.ptr.is_null() {
        return;
    }
    let mut pool = POOL.lock().unwrap();
    let total: usize = pool.values().map(|v| v.len()).sum();
    if total >= POOL_TOTAL {
        return;
    }
    let entry = pool.entry((ahb.width, ahb.height)).or_default();
    // The same buffer can reach here twice (released, then destroyed): keep one entry per buffer.
    if entry.len() < POOL_PER_SIZE && !entry.iter().any(|a| Arc::ptr_eq(a, &ahb)) {
        entry.push(ahb);
    }
}

/// A queued buffer of this size, if one is waiting.
fn take(width: usize, height: usize) -> Option<Arc<Ahb>> {
    POOL.lock().unwrap().get_mut(&(width, height)).and_then(|v| v.pop())
}
pub fn next_serial() -> u64 {
    let live = LIVE.fetch_add(1, std::sync::atomic::Ordering::Relaxed) + 1;
    if live >= MAX_LIVE && !PRESSURE_SAID.swap(true, std::sync::atomic::Ordering::Relaxed) {
        crate::log(&format!("hardware buffer pressure: {live} live buffers; a client may be holding buffers it never shows"));
    }
    SERIAL.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
}
// SAFETY: AHardwareBuffer is reference counted and thread safe.
unsafe impl Send for Ahb {}
unsafe impl Sync for Ahb {}

/// The client's hardware buffer locked in place for CPU reads: its pixels stay where the client drew them,
/// so the CPU fallback composes straight from them (zero copy). Unlocked when dropped.
pub struct Lock<'a> {
    /// Base of the pixel data (RGBA8888, linear).
    pub ptr: *const u8,
    /// Row length in bytes; can exceed `width * 4` when the allocator pads rows.
    pub stride: usize,
    ahb: &'a Ahb,
}

impl Drop for Lock<'_> {
    fn drop(&mut self) {
        #[cfg(target_os = "android")]
        ffi::unlock(self.ahb.ptr);
    }
}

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
        pub fn lock(&self) -> Option<Lock<'_>> {
            None
        }
    }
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
                let (w, h) = (width.max(0) as usize, height.max(0) as usize);
                // A buffer the client released comes back first; fresh allocation only when the queue is empty.
                let made = match take(w, h) {
                    Some(a) => {
                        crate::metrics::POOL_HITS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                        Some(a)
                    }
                    None => {
                        crate::metrics::POOL_FRESH.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                        Ahb::alloc(w, h).map(Arc::new)
                    }
                }
                .and_then(|a| a.dma_buf().map(|fd: OwnedFd| (a, fd)));
                match made {
                    Some((ahb, fd)) => {
                        let (stride, size) = ((ahb.stride_px * 4) as i32, (ahb.stride_px * 4 * ahb.height) as i32);
                        // wl_shm Argb8888 = 0, Xrgb8888 = 1: bytes B,G,R,A. Anything else is taken as R,G,B,A.
                        let swap = matches!(format, 0 | 1);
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
    fn request(_: &mut State, _: &Client, _: &wl_buffer::WlBuffer, request: wl_buffer::Request, data: &BoxBufferData, _: &DisplayHandle, _: &mut DataInit<'_, State>) {
        if let wl_buffer::Request::Destroy = request {
            // The client is done with this buffer object: its memory can serve a later frame. The compositor
            // holds its own reference while it shows the buffer; both then point at the same pixels.
            recycle(data.ahb.clone());
        }
    }
}
