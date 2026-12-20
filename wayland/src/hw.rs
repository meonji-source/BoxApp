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

/// Hardware buffers handed to clients, with the resource the client holds. A client that holds buffers it
/// never shows and never destroys costs memory Box cannot reuse; the tracker lets the compositor reclaim them.
struct Tracked {
    buffer: wl_buffer::WlBuffer,
    ahb: Arc<Ahb>,
    /// The last time the client committed this buffer to a surface.
    last: std::time::Instant,
    /// Whether the client ever committed this buffer: a compositor holds buffers it has used for later
    /// reuse (kwin's swapchain), so only buffers that were never attached are safe to reclaim.
    ever_attached: bool,
}
static OUT: LazyLock<Mutex<Vec<Tracked>>> = LazyLock::new(|| Mutex::new(Vec::new()));

/// How long a buffer may sit unused before it is reclaimed.
const LEAK_GRACE: std::time::Duration = std::time::Duration::from_secs(30);

fn track(buffer: wl_buffer::WlBuffer, ahb: Arc<Ahb>) {
    OUT.lock().unwrap().push(Tracked { buffer, ahb, last: std::time::Instant::now(), ever_attached: false });
}

/// The client destroyed its buffer object: it is no longer outstanding.
fn untrack(serial: u64) {
    OUT.lock().unwrap().retain(|t| t.ahb.serial != serial);
}

/// The client committed this buffer to a surface: it is in use, so reclaiming must not touch it.
pub fn touch(serial: u64) {
    let now = std::time::Instant::now();
    for t in OUT.lock().unwrap().iter_mut() {
        if t.ahb.serial == serial {
            t.last = now;
            t.ever_attached = true;
        }
    }
}

/// Serials of hardware buffers a surface currently shows, counted: a buffer shown by several surfaces is
/// reclaimed only when none of them shows it.
static SHOWN: LazyLock<Mutex<HashMap<u64, u32>>> = LazyLock::new(|| Mutex::new(HashMap::new()));

pub fn mark_shown(serial: u64) {
    *SHOWN.lock().unwrap().entry(serial).or_default() += 1;
}

pub fn unmark_shown(serial: u64) {
    let mut shown = SHOWN.lock().unwrap();
    if let Some(n) = shown.get_mut(&serial) {
        *n -= 1;
        if *n == 0 {
            shown.remove(&serial);
        }
    }
}

/// Reclaims hardware buffers a client created and then abandoned without ever showing them: ones no surface
/// shows, the client never committed once, and neither the pool nor any surface needs their memory (the
/// buffer's resource data and this tracker are their only holders). The wl_buffer resource is destroyed
/// server side, so the client's proxy dies with it and its dma-buf fd closes, returning the memory to the
/// system. Compositors hold used buffers for later reuse, so anything ever attached is left alone.
/// Set BOX_WL_NO_EVICT, or create /data/data/dev.box/files/no-evict, to disable this entirely.
pub fn evict_leaked(dh: &DisplayHandle) -> usize {
    if std::env::var_os("BOX_WL_NO_EVICT").is_some() || std::path::Path::new("/data/data/dev.box/files/no-evict").exists() {
        return 0;
    }
    let mut out = OUT.lock().unwrap();
    let mut evicted = 0;
    out.retain(|t| {
        // Never attached: the client made it and threw it away. Two holders means the resource data and this
        // tracker: no surface shows it and the pool does not need it, so the client is only holding it.
        if t.ever_attached || SHOWN.lock().unwrap().contains_key(&t.ahb.serial) || Arc::strong_count(&t.ahb) > 2 || t.last.elapsed() < LEAK_GRACE {
            return true;
        }
        // The backend handle's type parameter is the server's state type (the display is Display<State>),
        // not the object's data type: destroy_object downcasts the erased server state to State<D>.
        match dh.backend_handle().destroy_object::<State>(&t.buffer.id()) {
            Ok(()) => {
                evicted += 1;
                crate::log(&format!("reclaimed a leaked hardware buffer ({})", live_buffers()));
                false
            }
            // The resource is already gone (the client disconnected): drop the stale tracker entry; the
            // buffer itself lives on in the pool if anything still needs it.
            Err(_) => false,
        }
    });
    if evicted > 0 {
        crate::metrics::EVICTED.fetch_add(evicted as u64, std::sync::atomic::Ordering::Relaxed);
    }
    evicted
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
        crate::platform::buffers().unlock(self.ahb.ptr);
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

impl Ahb {
    /// A new buffer from the platform's backend (None where the platform has no shareable buffers).
    pub fn alloc(width: usize, height: usize) -> Option<Ahb> {
        let raw = crate::platform::buffers().alloc(width, height)?;
        Some(Ahb { ptr: raw.handle, width, height, stride_px: raw.stride_px, serial: next_serial() })
    }
    /// Locks the whole buffer for CPU reads. The client's pixels stay where they were drawn: no copy.
    pub fn lock(&self) -> Option<Lock<'_>> {
        let (ptr, stride) = crate::platform::buffers().lock(self.ptr)?;
        Some(Lock { ptr, stride, ahb: self })
    }
    pub fn dma_buf(&self) -> Option<OwnedFd> {
        crate::platform::buffers().dma_buf(self.ptr)
    }
}

impl Drop for Ahb {
    fn drop(&mut self) {
        if self.serial != 0 {
            LIVE.fetch_sub(1, std::sync::atomic::Ordering::Relaxed);
        }
        if !self.ptr.is_null() {
            crate::platform::buffers().release(self.ptr);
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
                        let buffer = init.init(id, BoxBufferData { ahb: ahb.clone(), swap, alpha: matches!(format, 0 | 0x3432_4241) });
                        track(buffer.clone(), ahb);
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
            untrack(data.ahb.serial);
        }
    }
}
