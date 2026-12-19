//! The line between the compositor and the device it runs on.
//!
//! The compositor (lib.rs, gl.rs, hw.rs) never names Android. Everything it needs from the platform is one of three things:
//!
//!   - **where frames go**      `Presenter`      (Android: a Surface drawn with OpenGL ES or the CPU; headless: memory)
//!   - **window buffers**       `BufferBackend`  (Android: AHardwareBuffer; headless: none, clients use shared memory)
//!   - **what the user does**   `InputEvent`     (Android: JNI calls from the UI thread; headless: whoever holds `Running`)
//!
//! `runtime::start` runs the compositor loop on its own thread against a `Presenter`; `platform::android` and `platform::headless` are the
//! two adapters. Nothing outside `platform/android` may use `jni`, `ANativeWindow` or `AHardwareBuffer`.

use crate::Server;
use std::{ffi::c_void, os::fd::OwnedFd, sync::OnceLock};

pub mod headless;
#[cfg(target_os = "android")]
pub mod android;

/// Input and output changes, queued by the UI side and applied on the compositor thread.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum InputEvent {
    Motion(f64, f64),
    Button(u32, bool),
    Axis(f64, f64),
    Key(u32, bool),
    Relative(f64, f64),
    /// A touch point: kind 0 = down, 1 = motion, 2 = up, 3 = cancel; the slot is the platform's pointer id, kept until the point lifts.
    Touch(u32, u32, f64, f64),
    /// Ends the current batch of touch events (sent once per screen frame, after every point that moved in it).
    TouchFrame,
    /// New resolution (real pixels) and refresh rate (millihertz).
    Output(usize, usize, i32),
}

/// What a presenter can do with the compositor's own window buffers.
pub enum HwBuffers {
    /// The GPU renderer samples them in place.
    Sampled,
    /// No GPU renderer: the CPU locks each buffer and blits straight from the client's memory.
    CpuBlit,
    /// Not offered; the text (if any) is logged.
    Off(&'static str),
}

/// Where the compositor's frames go. Created and used on the compositor thread only, so it may hold thread-bound state (an EGL context).
pub trait Presenter {
    fn name(&self) -> &'static str;
    /// True while frames are drawn with the GPU (reported to the UI).
    fn is_gpu(&self) -> bool;
    fn hw_buffers(&self) -> HwBuffers;
    /// Called once with the logical (client-visible) size, before the first frame.
    fn prepare(&mut self, logical: (usize, usize));
    /// Shows a frame if the scene changed since the last one; true if one was shown.
    fn present(&mut self, server: &mut Server, logical: (usize, usize)) -> bool;
}

/// Builds the presenter on the compositor thread.
pub type PresenterFactory = Box<dyn FnOnce() -> Box<dyn Presenter> + Send>;

/// A window buffer the platform allocated: an opaque handle (an AHardwareBuffer* on Android) and its row length.
pub struct RawBuffer {
    pub handle: *mut c_void,
    pub stride_px: usize,
}

/// Allocates and maps window buffers that can be shared with clients as dma-bufs. All handles are the ones `alloc` returned.
pub trait BufferBackend: Send + Sync {
    fn name(&self) -> &'static str;
    fn alloc(&self, width: usize, height: usize) -> Option<RawBuffer>;
    /// The dma-buf behind the buffer.
    fn dma_buf(&self, handle: *mut c_void) -> Option<OwnedFd>;
    /// Locks the whole buffer for CPU reads: (base of RGBA8888 pixels, row length in bytes). Pair with `unlock`.
    fn lock(&self, handle: *mut c_void) -> Option<(*const u8, usize)>;
    fn unlock(&self, handle: *mut c_void);
    fn release(&self, handle: *mut c_void);
}

/// A platform with no shareable buffers: clients use shared memory.
pub struct NoBuffers;
impl BufferBackend for NoBuffers {
    fn name(&self) -> &'static str { "none" }
    fn alloc(&self, _: usize, _: usize) -> Option<RawBuffer> { None }
    fn dma_buf(&self, _: *mut c_void) -> Option<OwnedFd> { None }
    fn lock(&self, _: *mut c_void) -> Option<(*const u8, usize)> { None }
    fn unlock(&self, _: *mut c_void) {}
    fn release(&self, _: *mut c_void) {}
}

static BUFFERS: OnceLock<Box<dyn BufferBackend>> = OnceLock::new();

/// The buffer backend in use: Android's on Android, none elsewhere, unless `set_buffers` chose one first.
pub fn buffers() -> &'static dyn BufferBackend {
    BUFFERS
        .get_or_init(|| {
            #[cfg(target_os = "android")]
            { Box::new(android::buffers::AndroidBuffers) }
            #[cfg(not(target_os = "android"))]
            { Box::new(NoBuffers) }
        })
        .as_ref()
}

/// Chooses the backend (before the first buffer is made). False if one is already set.
pub fn set_buffers(backend: Box<dyn BufferBackend>) -> bool {
    BUFFERS.set(backend).is_ok()
}
