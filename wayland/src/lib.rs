//! Box's Wayland compositor. Step 1: software (wl_shm) clients only, no input.
//! This file has no Android code, so it can be run and tested on any Linux machine.

use smithay::wayland::tablet_manager::TabletSeatHandler;
use smithay::{
    delegate_compositor, delegate_presentation, delegate_data_device, delegate_output, delegate_cursor_shape, delegate_pointer_constraints, delegate_relative_pointer, delegate_seat, delegate_shm, delegate_viewporter, delegate_xdg_shell,
    backend::input::{Axis, ButtonState, KeyState, TouchSlot},
    input::{
        keyboard::{FilterResult, Keycode, XkbConfig},
        pointer::{CursorIcon, AxisFrame, ButtonEvent, CursorImageStatus, CursorImageSurfaceData, MotionEvent, PointerHandle, RelativeMotionEvent},
        touch::{DownEvent as TouchDownEvent, MotionEvent as TouchMotionEvent, TouchHandle, UpEvent as TouchUpEvent},
        Seat, SeatHandler, SeatState,
    },
    output::{Mode, Output, PhysicalProperties, Scale, Subpixel},
    reexports::{
        wayland_protocols::xdg::shell::server::xdg_toplevel,
        wayland_server::{
            backend::{ClientData, ClientId, DisconnectReason, ObjectId},
            Resource,
            protocol::{wl_buffer, wl_callback, wl_seat, wl_shm, wl_surface::WlSurface},
            Client, Display, DisplayHandle, ListeningSocket,
        },
    },
    utils::{Point, Rectangle, Serial, Transform, SERIAL_COUNTER},
    wayland::{
        buffer::BufferHandler,
        viewporter::{ViewportCachedState, ViewporterState},
        compositor::{
            get_parent, send_surface_state, with_states, with_surface_tree_upward, BufferAssignment, CompositorClientState, CompositorHandler, CompositorState,
            SubsurfaceCachedState, SurfaceAttributes, TraversalAction,
        },
        output::OutputHandler,
        pointer_constraints::{with_pointer_constraint, PointerConstraint, PointerConstraintsHandler, PointerConstraintsState},
        relative_pointer::RelativePointerManagerState,
        shell::xdg::{PopupSurface, PositionerState, SurfaceCachedState, ToplevelSurface, XdgShellHandler, XdgShellState},
        selection::{
            data_device::{set_data_device_focus, ClientDndGrabHandler, DataDeviceHandler, DataDeviceState, ServerDndGrabHandler},
            SelectionHandler,
        },
        shm::{with_buffer_contents, ShmHandler, ShmState},
    },
};
use std::{collections::HashMap, io, os::fd::AsRawFd, path::Path, sync::Arc, time::{Duration, Instant}};

#[cfg(target_os = "android")]
mod android;
mod gl;
mod dmabuf;
mod hw;
mod xcursor;

const BACKGROUND: u32 = rgba(30, 34, 46);
/// The same colour for the GPU renderer.
pub const BACKGROUND_RGB: [f32; 3] = [30.0 / 255.0, 34.0 / 255.0, 46.0 / 255.0];

/// One pixel in memory order R, G, B, A (little endian), which is what Android's RGBA_8888 expects.
const fn rgba(r: u8, g: u8, b: u8) -> u32 {
    u32::from_le_bytes([r, g, b, 255])
}

/// Like `rgba`, with the alpha of a premultiplied Argb8888 pixel.
const fn rgba_a(r: u8, g: u8, b: u8, a: u8) -> u32 {
    u32::from_le_bytes([r, g, b, a])
}

/// A pointer shape the client asked for by name (wp_cursor_shape): drawn from the theme, animated by time.
struct Named {
    frames: Arc<Vec<xcursor::Frame>>,
    id: u64,
    started: Instant,
    shown: usize,
}

impl Named {
    fn frame_index(&self) -> usize {
        let total: u32 = self.frames.iter().map(|f| f.delay_ms.max(1)).sum();
        if self.frames.len() < 2 || total == 0 {
            return 0;
        }
        let mut t = (self.started.elapsed().as_millis() as u32) % total;
        for (i, f) in self.frames.iter().enumerate() {
            let d = f.delay_ms.max(1);
            if t < d {
                return i;
            }
            t -= d;
        }
        0
    }
}

/// The pointer picture a client set with wl_pointer.set_cursor, and which pixel of it is the pointer's tip.
struct Cursor {
    surface: WlSurface,
    content: Content,
    hotspot: (i32, i32),
}

/// What one surface shows: its size, and either its pixels or a hardware buffer.
struct Content {
    /// Size in the compositor's logical coordinates (buffer pixels / scale).
    width: usize,
    height: usize,
    /// Buffer size in pixels, and the scale the client drew it at (wl_surface.set_buffer_scale).
    px_width: usize,
    px_height: usize,
    scale: usize,
    /// Premultiplied RGBA, memory order R, G, B, A.
    pixels: Vec<u32>,
    /// Instead of `pixels`: a hardware buffer the client drew into, sampled by the GPU in place.
    hw: Option<hw::HwFrame>,
    /// Identifies the surface for a renderer; `generation` changes whenever `pixels` does.
    id: u64,
    generation: u64,
}

impl Content {
    fn new(id: u64) -> Content {
        Content { width: 0, height: 0, px_width: 0, px_height: 0, scale: 1, pixels: Vec::new(), hw: None, id, generation: 0 }
    }

    fn has_content(&self) -> bool {
        !self.pixels.is_empty() || self.hw.is_some()
    }

    fn drop_hw(&mut self) {
        if let Some(old) = self.hw.take() {
            old.buffer.release();
            hw::unmark_shown(old.ahb.serial);
            // The client got the release event and may draw into it again: queue the memory so the next
            // create_buffer of this size reuses it instead of allocating a fresh one.
            hw::recycle(old.ahb.clone());
        }
    }

    /// The surface committed a new buffer. A shared-memory buffer is copied (and released at once); a hardware
    /// buffer is kept, unreleased, until the surface shows another.
    fn attach(&mut self, buffer: &wl_buffer::WlBuffer, scale: usize) {
        if let Some(data) = buffer.data::<hw::BoxBufferData>() {
            if data.ahb.ptr.is_null() {
                buffer.release();
                return;
            }
            self.drop_hw();
            (self.px_width, self.px_height) = (data.ahb.width, data.ahb.height);
            self.scale = scale;
            (self.width, self.height) = (data.ahb.width / scale, data.ahb.height / scale);
            self.pixels = Vec::new();
            self.hw = Some(hw::HwFrame { buffer: buffer.clone(), ahb: data.ahb.clone(), swap: data.swap, alpha: data.alpha });
            hw::mark_shown(data.ahb.serial);
            hw::touch(data.ahb.serial);
            self.generation += 1;
            return;
        }
        if let Some((width, height, pixels)) = read_shm(buffer) {
            self.drop_hw();
            (self.px_width, self.px_height, self.pixels) = (width, height, pixels);
            self.scale = scale;
            (self.width, self.height) = (width / scale, height / scale);
            self.generation += 1;
        }
        buffer.release(); // we copied it, so the client may reuse it
    }

    /// The surface committed no buffer: it shows nothing.
    fn detach(&mut self) {
        (self.width, self.height, self.px_width, self.px_height) = (0, 0, 0, 0);
        self.pixels.clear();
        self.drop_hw();
        self.generation += 1;
    }
}

/// A subsurface (a child surface drawn on top of or beneath its parent, like the page area of a browser).
struct Sub {
    surface: WlSurface,
    content: Content,
}

/// A menu, dropdown or tooltip: its own surface tree, placed relative to its parent.
struct Popup {
    popup: PopupSurface,
    content: Content,
    /// Set when the client asked for a grab (menus): a click outside dismisses it.
    grabbed: bool,
}

struct Window {
    toplevel: ToplevelSurface,
    content: Content,
    /// Subsurfaces of the window and of its popups.
    subs: HashMap<ObjectId, Sub>,
    /// Oldest first, so a popup of a popup comes after its parent.
    popups: Vec<Popup>,
    /// Where the user dragged the window to (its top-left corner); None until it is moved.
    pos: Option<(isize, isize)>,
    /// Size (window geometry) and position to go back to when un-maximized.
    restore: Option<(Option<(i32, i32)>, Option<(isize, isize)>)>,
}

/// A window being dragged or resized with the pointer (a client asked for it from its title bar or edge).
enum Grab {
    Move { surface: WlSurface, grab_dx: f64, grab_dy: f64 },
    Resize { surface: WlSurface, edges: xdg_toplevel::ResizeEdge, start: (f64, f64), size: (i32, i32), pos: (isize, isize) },
}

/// One window as a renderer sees it: where it goes (logical coordinates) and its pixels (RGBA).
pub struct SceneWindow<'a> {
    pub id: u64,
    pub generation: u64,
    pub x: isize,
    pub y: isize,
    pub width: usize,
    pub height: usize,
    pub px_width: usize,
    pub px_height: usize,
    pub pixels: &'a [u32],
    /// Set for windows backed by a hardware buffer (then `pixels` is empty): AHardwareBuffer pointer, and whether
    /// the texture's red and blue must be swapped.
    pub hw: Option<(*mut std::ffi::c_void, bool, u64, bool)>,
}

impl Window {
    fn has_content(&self) -> bool {
        self.content.has_content()
    }
}

struct State {
    compositor: CompositorState,
    xdg: XdgShellState,
    shm: ShmState,
    data_device: DataDeviceState,
    /// wp_viewporter: browsers draw 2x pixels and ask for them to be shown at the logical size.
    _viewporter: ViewporterState,
    /// wp_presentation: tells clients (KWin, nested) when frames reach the screen and how fast the screen refreshes.
    _presentation: smithay::wayland::presentation::PresentationState,
    presentations: Vec<smithay::wayland::presentation::PresentationFeedbackCallback>,
    refresh: Duration,
    presented_count: u64,
    display_handle: DisplayHandle,
    /// The one output, and its integer scale: every surface is told it is on it (wl_surface.enter, preferred scale).
    output: Output,
    scale: i32,
    seat_state: SeatState<State>,
    seat: Seat<State>,
    pointer: PointerHandle<State>,
    touch: TouchHandle<State>,
    /// Each touch point that is down: the surface it went down on and that surface's origin on the screen.
    /// wl_touch positions are surface-local, so a point keeps measuring against the origin recorded at its
    /// down, even when it slides off the surface it started on.
    touch_points: HashMap<u32, (WlSurface, f64, f64)>,
    windows: Vec<Window>,
    frame_callbacks: Vec<wl_callback::WlCallback>,
    size: (usize, usize),
    pointer_pos: (f64, f64),
    /// The picture a client (KWin, for the nested desktop) asked to show as the pointer.
    cursor: Option<Cursor>,
    named: Option<Named>,
    theme: xcursor::Theme,
    theme_cache: std::collections::HashMap<&'static str, Option<Arc<Vec<xcursor::Frame>>>>,
    _cursor_shape: smithay::wayland::cursor_shape::CursorShapeManagerState,
    grab: Option<Grab>,
    /// Where the pointer was when a button was last pressed (what a move or resize starts from).
    press_pos: (f64, f64),
    dirty: bool,
    next_window_id: u64,
    /// Ask every new window to fill the screen (for a desktop running as one window).
    fullscreen: bool,
    /// Which dma-buf is which hardware buffer (see dmabuf.rs).
    dmabufs: dmabuf::Registry,
    /// Pointer lock (games capture the mouse): the surface whose lock is active, and the protocol globals.
    locked: Option<WlSurface>,
    _constraints: PointerConstraintsState,
    _relative: RelativePointerManagerState,
}

#[derive(Default)]
struct ClientState(CompositorClientState);
impl ClientData for ClientState {
    fn initialized(&self, _: ClientId) {}
    fn disconnected(&self, id: ClientId, reason: DisconnectReason) {
        log(&format!("client {id:?} left: {reason:?}"));
    }
}

static LOG: std::sync::OnceLock<std::path::PathBuf> = std::sync::OnceLock::new();
/// A copy of the compositor's log where it can be read from outside the app (Termux reads it at
/// ~/storage/shared/Box/output/box-wl.log); the app targets SDK 28, so legacy storage access is granted.
const SHARED_LOG: &str = "/sdcard/Box/output/box-wl.log";

#[cfg(target_os = "android")]
#[link(name = "log")]
extern "C" {
    fn __android_log_write(prio: i32, tag: *const std::os::raw::c_char, msg: *const std::os::raw::c_char) -> i32;
}

/// The app's stderr goes to /dev/null, so eprintln alone is invisible: every line also goes to
/// logcat under the tag "boxwl" (readable with Shizuku: rish -c 'logcat -s boxwl').
#[cfg(target_os = "android")]
fn logcat(line: &str) {
    if let Ok(msg) = std::ffi::CString::new(line) {
        unsafe { __android_log_write(4 /* INFO */, b"boxwl\0".as_ptr().cast(), msg.as_ptr()); }
    }
}

/// Appends a line to the compositor's log file (next to its socket, so the guest can read it), if one was set.
pub fn log(line: &str) {
    eprintln!("boxwl: {line}");
    #[cfg(target_os = "android")]
    logcat(line);
    let stamp = format!("{:>9}ms", std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() % 1_000_000_000).unwrap_or(0));
    if let Some(path) = LOG.get() {
        append_log(path, &stamp, line);
    }
    append_log(std::path::Path::new(SHARED_LOG), &stamp, line);
}

fn append_log(path: &std::path::Path, stamp: &str, line: &str) {
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
        use std::io::Write;
        let _ = writeln!(f, "{stamp} {line}");
    }
}
pub fn live_hw_buffers() -> i64 {
    hw::live_buffers()
}
/// Sends the compositor's log to `path` and records panics there.
pub fn set_log(path: std::path::PathBuf) {
    if LOG.set(path).is_ok() {
        std::panic::set_hook(Box::new(|info| log(&format!("PANIC {info}"))));
    }
}

pub struct Server {
    /// A small ring drawn where the compositor believes the pointer is (for finding input offsets).
    marker: Option<Vec<u32>>,
    display: Display<State>,
    socket: ListeningSocket,
    state: State,
    frame: Vec<u32>,
    started: Instant,
    _output: Output,
}

impl Server {
    /// Listens on the Unix socket at `socket_path`; clients set WAYLAND_DISPLAY to it.
    pub fn new(socket_path: &Path, width: usize, height: usize) -> io::Result<Server> {
        Server::with_scale(socket_path, width, height, 1)
    }

    /// Like `new`, but `width` x `height` are the screen's real pixels and clients are told the output
    /// has integer scale `scale`: the logical space is `scale` times smaller, and clients that
    /// support it draw at full sharpness.
    pub fn with_scale(socket_path: &Path, width: usize, height: usize, scale: usize) -> io::Result<Server> {
        let scale = scale.max(1);
        let (physical_w, physical_h) = (width, height);
        let (width, height) = (width / scale, height / scale);
        let display: Display<State> = Display::new().map_err(io::Error::other)?;
        let dh = display.handle();
        let mut seat_state = SeatState::new();
        let mut seat = seat_state.new_wl_seat(&dh, "box-seat");
        let pointer = seat.add_pointer();
        // Fingers are real touch points: the seat offers wl_touch next to pointer and keyboard.
        let touch = seat.add_touch();
        // The keymap is compiled here, so the keyboard layout files must be readable by this process
        // (point XKB_CONFIG_ROOT at the installed system's /usr/share/X11/xkb before calling).
        seat.add_keyboard(XkbConfig::default(), 400, 30)
            .map_err(|e| io::Error::other(format!("keyboard layout unavailable ({e}); install xkeyboard-config")))?;
        let output = Output::new(
            "box-0".into(),
            PhysicalProperties { size: (0, 0).into(), subpixel: Subpixel::Unknown, make: "Box".into(), model: "Android".into() },
        );
        output.create_global::<State>(&dh);
        let mode = Mode { size: (physical_w as i32, physical_h as i32).into(), refresh: 60_000 };
        output.change_current_state(Some(mode), Some(Transform::Normal), Some(Scale::Integer(scale as i32)), Some((0, 0).into()));
        output.set_preferred(mode);

        let state = State {
            compositor: CompositorState::new::<State>(&dh),
            xdg: XdgShellState::new::<State>(&dh),
            shm: ShmState::new::<State>(&dh, vec![]),
            data_device: DataDeviceState::new::<State>(&dh),
            _viewporter: ViewporterState::new::<State>(&dh),
            _presentation: smithay::wayland::presentation::PresentationState::new::<State>(&dh, libc::CLOCK_MONOTONIC as u32),
            presentations: Vec::new(),
            refresh: Duration::from_nanos(16_666_667),
            presented_count: 0,
            locked: None,
            _constraints: PointerConstraintsState::new::<State>(&dh),
            _relative: RelativePointerManagerState::new::<State>(&dh),
            display_handle: dh.clone(),
            output: output.clone(),
            scale: scale as i32,
            seat_state,
            seat,
            pointer,
            touch,
            touch_points: HashMap::new(),
            windows: Vec::new(),
            frame_callbacks: Vec::new(),
            size: (width, height),
            pointer_pos: (width as f64 / 2.0, height as f64 / 2.0),
            cursor: None,
            named: None,
            theme: xcursor::Theme::new(socket_path.ancestors().nth(3).unwrap_or(Path::new("/"))),
            theme_cache: Default::default(),
            _cursor_shape: smithay::wayland::cursor_shape::CursorShapeManagerState::new::<State>(&dh),
            grab: None,
            press_pos: (width as f64 / 2.0, height as f64 / 2.0),
            dirty: true,
            next_window_id: 1,
            fullscreen: false,
            dmabufs: Default::default(),
        };
        // A socket left behind by a killed app would make bind fail.
        let _ = std::fs::remove_file(socket_path);
        let socket = ListeningSocket::bind_absolute(socket_path.to_path_buf()).map_err(io::Error::other)?;
        Ok(Server { marker: None, display, socket, state, frame: vec![BACKGROUND; width * height], started: Instant::now(), _output: output })
    }

    /// Waits up to `timeout_ms` for client traffic and handles it.
    pub fn dispatch(&mut self, timeout_ms: i32) -> io::Result<()> {
        let mut fds = [
            libc::pollfd { fd: self.socket.as_raw_fd(), events: libc::POLLIN, revents: 0 },
            libc::pollfd { fd: self.display.backend().poll_fd().as_raw_fd(), events: libc::POLLIN, revents: 0 },
        ];
        // SAFETY: `fds` is a valid array of the given length for the duration of the call.
        unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, timeout_ms) };
        while let Some(stream) = self.socket.accept()? {
            self.display.handle().insert_client(stream, Arc::new(ClientState::default()))?;
        }
        self.display.dispatch_clients(&mut self.state)?;
        self.display.flush_clients()
    }

    /// Call once per display frame. Redraws if anything changed, then lets clients draw their next frame.
    /// Returns the new picture, or None if it is unchanged.
    pub fn present(&mut self) -> io::Result<Option<&[u32]>> {
        let changed = self.tick()?;
        if changed {
            self.draw();
        }
        Ok(changed.then_some(self.frame.as_slice()))
    }

    /// Like `present`, but does not draw: a GPU renderer draws `scene()` itself. True if anything changed.
    pub fn tick(&mut self) -> io::Result<bool> {
        let before = self.state.windows.len();
        self.state.windows.retain(|w| w.toplevel.alive());
        for window in &mut self.state.windows {
            let before = window.subs.len();
            window.subs.retain(|_, sub| sub.surface.is_alive());
            let popups = window.popups.len();
            window.popups.retain(|p| p.popup.alive());
            if window.subs.len() != before || window.popups.len() != popups {
                self.state.dirty = true;
            }
        }
        if let Some(n) = self.state.named.as_mut() {
            let i = n.frame_index();
            if i != n.shown {
                n.shown = i;
                self.state.dirty = true;
            }
        }
        let changed = self.state.dirty || before != self.state.windows.len();
        self.state.dirty = false;
        if changed {
            metrics::FRAMES.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        }
        let time = self.started.elapsed().as_millis() as u32;
        metrics::TICKS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        for callback in self.state.frame_callbacks.drain(..) {
            metrics::CALLBACKS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            callback.done(time);
        }
        if !self.state.presentations.is_empty() {
            // The frame is on its way to the screen: tell the clients when, and how fast the screen refreshes.
            let mut now = libc::timespec { tv_sec: 0, tv_nsec: 0 };
            // SAFETY: valid pointer to a timespec.
            unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut now) };
            let time = Duration::new(now.tv_sec as u64, now.tv_nsec as u32);
            self.state.presented_count += 1;
            for feedback in self.state.presentations.drain(..) {
                feedback.presented(&self.state.output, time, smithay::wayland::presentation::Refresh::fixed(self.state.refresh), self.state.presented_count, smithay::reexports::wayland_protocols::wp::presentation_time::server::wp_presentation_feedback::Kind::Vsync);
            }
        }
        self.display.flush_clients()?;
        Ok(changed)
    }

    /// Windows opened from now on are told to fill the whole screen. Used to run a desktop session
    /// (a compositor of its own) as the only window.
    /// Offers clients buffers allocated by the compositor (box_buffers_v1). The GPU renderer samples them in place;
    /// the CPU renderer locks them and blits straight from the client's memory. Either way, no pixel is copied.
    pub fn enable_hw_buffers(&mut self) {
        hw::create_global(&self.display.handle());
        dmabuf::create_global(&self.display.handle());
    }

    /// Change the screen's resolution (real pixels) and refresh rate (millihertz) while running: clients are told
    /// the new output mode, and full-screen or maximised windows are resized to fit.
    pub fn set_output(&mut self, width: usize, height: usize, refresh_mhz: i32) {
        let scale = self.state.scale.max(1) as usize;
        let (lw, lh) = ((width / scale).max(1), (height / scale).max(1));
        self.state.size = (lw, lh);
        self.frame = vec![BACKGROUND; lw * lh];
        let mode = Mode { size: (width as i32, height as i32).into(), refresh: refresh_mhz.max(1000) };
        self.state.output.change_current_state(Some(mode), None, None, None);
        self.state.output.set_preferred(mode);
        self.state.refresh = Duration::from_nanos(1_000_000_000_000 / refresh_mhz.max(1000) as u64);
        let (px, py) = self.state.pointer_pos;
        self.state.pointer_pos = (px.clamp(0.0, lw as f64 - 1.0), py.clamp(0.0, lh as f64 - 1.0));
        for win in &self.state.windows {
            let resize = win.toplevel.with_pending_state(|st| {
                let big = st.states.contains(xdg_toplevel::State::Fullscreen) || st.states.contains(xdg_toplevel::State::Maximized);
                if big {
                    st.size = Some((lw as i32, lh as i32).into());
                }
                big
            });
            if resize {
                win.toplevel.send_pending_configure();
            }
        }
        self.state.dirty = true;
        log(&format!("output is now {width}x{height} at {:.1} Hz (clients see {lw}x{lh})", refresh_mhz as f64 / 1000.0));
    }

    pub fn set_fullscreen(&mut self, on: bool) {
        self.state.fullscreen = on;
    }

    /// Logical size of the screen (real pixels / scale).
    pub fn logical_size(&self) -> (usize, usize) {
        self.state.size
    }

    /// Reclaims hardware buffers a client holds without showing or destroying them.
    pub fn evict_leaked(&self) -> usize {
        hw::evict_leaked(&self.state.display_handle)
    }

    /// The surfaces to draw, bottom to top: each window, then its subsurfaces in stacking order.
    pub fn scene(&self) -> Vec<SceneWindow<'_>> {
        (0..self.state.windows.len())
            .flat_map(|index| self.state.layers(index))
            .map(|l| {
                let c = l.content;
                SceneWindow { id: c.id, generation: c.generation, x: l.x, y: l.y, width: c.width, height: c.height, px_width: c.px_width, px_height: c.px_height, pixels: &c.pixels, hw: c.hw.as_ref().map(|f| (f.ahb.ptr, f.swap, f.ahb.serial, false)) }
            })
            .chain(self.marker.as_ref().map(|px| {
                let (x, y) = self.state.pointer_pos;
                SceneWindow { id: u64::MAX, generation: 0, x: x as isize - 12, y: y as isize - 12, width: 25, height: 25, px_width: 25, px_height: 25, pixels: px, hw: None }
            }))
            .chain(self.state.cursor.as_ref().filter(|c| c.content.has_content() && self.state.locked.is_none()).map(|c| {
                let (x, y) = self.state.pointer_pos;
                let k = &c.content;
                // Read live: the client can change the hotspot with set_cursor without committing again.
                let hot = with_states(&c.surface, |st| st.data_map.get::<CursorImageSurfaceData>().map(|d| { let h = d.lock().unwrap().hotspot; (h.x, h.y) })).unwrap_or(c.hotspot);
                SceneWindow { id: k.id, generation: k.generation, x: x as isize - hot.0 as isize, y: y as isize - hot.1 as isize, width: k.width, height: k.height, px_width: k.px_width, px_height: k.px_height, pixels: &k.pixels, hw: k.hw.as_ref().map(|f| (f.ahb.ptr, f.swap, f.ahb.serial, f.alpha)) }
            }))
            .chain(self.state.named.as_ref().filter(|_| self.state.locked.is_none()).map(|n| {
                let (x, y) = self.state.pointer_pos;
                let scale = self.state.scale.max(1) as usize;
                let f = &n.frames[n.frame_index()];
                SceneWindow { id: n.id, generation: n.frame_index() as u64, x: x as isize - f.xhot as isize / scale as isize, y: y as isize - f.yhot as isize / scale as isize, width: f.width / scale, height: f.height / scale, px_width: f.width, px_height: f.height, pixels: &f.pixels, hw: None }
            }))
            .collect()
    }

    /// Draw a ring at the pointer position on top of everything (GPU renderer only).
    pub fn show_pointer(&mut self, on: bool) {
        const SIZE: usize = 25;
        self.marker = on.then(|| {
            let mut px = vec![0u32; SIZE * SIZE];
            let c = (SIZE / 2) as f32;
            for y in 0..SIZE {
                for x in 0..SIZE {
                    let d = ((x as f32 - c).powi(2) + (y as f32 - c).powi(2)).sqrt();
                    if (9.0..=12.0).contains(&d) || d <= 1.5 {
                        px[y * SIZE + x] = rgba_a(255, 40, 40, 255);
                    }
                }
            }
            px
        });
        self.state.dirty = true;
    }

    pub fn window_count(&self) -> usize {
        self.state.windows.iter().filter(|w| w.has_content()).count()
    }

    /// Pointer moved to (x, y) in screen pixels. Sends enter/leave/motion to whichever window is under it.
    pub fn pointer_motion(&mut self, x: f64, y: f64) {
        if self.state.locked.is_some() {
            return; // a locked pointer does not move; the mouse reports relative motion instead
        }
        let (sw, sh) = self.state.size;
        self.state.pointer_pos = (x.clamp(0.0, sw as f64 - 1.0), y.clamp(0.0, sh as f64 - 1.0));
        // The pointer picture is drawn by us, so it must be redrawn wherever it moves.
        if self.marker.is_some() || self.state.cursor.is_some() || self.state.named.is_some() {
            self.state.dirty = true;
        }
        if self.state.drag() {
            return;
        }
        self.send_pointer_motion();
    }

    fn send_pointer_motion(&mut self) {
        let (x, y) = self.state.pointer_pos;
        let focus = self.state.window_at(x, y);
        let pointer = self.state.pointer.clone();
        let time = self.time();
        pointer.motion(&mut self.state, focus, &MotionEvent { location: (x, y).into(), serial: SERIAL_COUNTER.next_serial(), time });
        pointer.frame(&mut self.state);
        self.state.update_lock();
    }

    /// True while a client (a game) holds the pointer locked: the UI should then capture the mouse and send `pointer_relative`.
    pub fn pointer_locked(&self) -> bool {
        self.state.locked.is_some()
    }

    /// Mouse movement by (dx, dy) device pixels. Locked: sent to the client as relative motion and the pointer stays put.
    /// Otherwise it just moves the pointer.
    pub fn pointer_relative(&mut self, dx: f64, dy: f64) {
        let scale = self.state.scale.max(1) as f64;
        if self.state.locked.is_none() {
            let (x, y) = self.state.pointer_pos;
            self.pointer_motion(x + dx / scale, y + dy / scale);
            return;
        }
        let (x, y) = self.state.pointer_pos;
        let focus = self.state.window_at(x, y);
        let pointer = self.state.pointer.clone();
        let utime = self.started.elapsed().as_micros() as u64;
        let delta = (dx / scale, dy / scale);
        pointer.relative_motion(&mut self.state, focus, &RelativeMotionEvent { delta: delta.into(), delta_unaccel: delta.into(), utime });
        pointer.frame(&mut self.state);
    }

    /// `code` is a Linux button code (BTN_LEFT = 0x110, BTN_RIGHT = 0x111, BTN_MIDDLE = 0x112).
    /// Pressing also gives keyboard focus to the window under the pointer.
    pub fn pointer_button(&mut self, code: u32, pressed: bool) {
        let serial = SERIAL_COUNTER.next_serial();
        let pointer = self.state.pointer.clone();
        if pressed {
            let (x, y) = self.state.pointer_pos;
            self.state.press_pos = (x, y);
            let hit = self.state.window_at(x, y).map(|(surface, _)| surface);
            if !hit.as_ref().is_some_and(|surface| self.state.in_popup(surface)) {
                self.state.dismiss_popups();
            }
            let target = hit.map(|surface| self.state.toplevel_of(&surface));
            if let Some(keyboard) = self.state.seat.get_keyboard() {
                keyboard.set_focus(&mut self.state, target, serial);
            }
        }
        if !pressed {
            if let Some(Grab::Resize { surface, .. }) = self.state.grab.take() {
                if let Some(win) = self.state.windows.iter().find(|w| w.toplevel.wl_surface() == &surface) {
                    win.toplevel.with_pending_state(|state| state.states.unset(xdg_toplevel::State::Resizing));
                    win.toplevel.send_pending_configure();
                }
            }
            self.state.grab = None;
            self.send_pointer_motion();
        }
        let state = if pressed { ButtonState::Pressed } else { ButtonState::Released };
        let time = self.time();
        pointer.button(&mut self.state, &ButtonEvent { button: code, state, serial, time });
        pointer.frame(&mut self.state);
    }

    /// Scroll by (dx, dy) in pixels; positive dy scrolls the content down (wheel towards the user).
    pub fn pointer_axis(&mut self, dx: f64, dy: f64) {
        let mut frame = AxisFrame::new(self.time());
        if dx != 0.0 {
            frame = frame.value(Axis::Horizontal, dx);
        }
        if dy != 0.0 {
            frame = frame.value(Axis::Vertical, dy);
        }
        let pointer = self.state.pointer.clone();
        pointer.axis(&mut self.state, frame);
        pointer.frame(&mut self.state);
    }

    /// A finger (or pen tip) touched the screen at (x, y) in screen pixels; `slot` identifies the point until
    /// it lifts (Android's pointer id). Like a pointer press it dismisses grabbed popups when it lands outside
    /// one and gives keyboard focus to the window under it; the point then keeps that window even when it slides off.
    pub fn touch_down(&mut self, x: f64, y: f64, slot: u32) {
        let hit = self.state.window_at(x, y);
        if let Some((surface, _)) = &hit {
            if !self.state.in_popup(surface) {
                self.state.dismiss_popups();
            }
            if let Some(keyboard) = self.state.seat.get_keyboard() {
                let target = self.state.toplevel_of(surface);
                keyboard.set_focus(&mut self.state, Some(target), SERIAL_COUNTER.next_serial());
            }
        }
        let focus = hit.as_ref().map(|(surface, origin)| (surface.clone(), origin.clone()));
        if let Some((surface, origin)) = &hit {
            self.state.touch_points.insert(slot, (surface.clone(), origin.x, origin.y));
        }
        // The location is global; smithay subtracts the focus origin recorded here to get the surface-local
        // position the client sees.
        let local = match self.state.touch_points.get(&slot) {
            Some((_, ox, oy)) => (x - ox, y - oy),
            None => (x, y),
        };
        let touch = self.state.touch.clone();
        let time = self.time();
        touch.down(&mut self.state, focus, &TouchDownEvent { slot: TouchSlot::from(Some(slot)), location: (x, y).into(), serial: SERIAL_COUNTER.next_serial(), time });
        log(&format!("touch down s{slot} ({x:.0},{y:.0})->({:.0},{:.0}) hit={} pts={}", local.0, local.1, hit.is_some(), self.state.touch_points.len()));
    }

    /// A touch point moved to (x, y) in screen pixels. Smithay keeps the surface and origin it went down on, so
    /// the position stays relative to that surface (a point may leave it; the protocol allows that).
    pub fn touch_motion(&mut self, x: f64, y: f64, slot: u32) {
        let focus = self.state.touch_points.get(&slot).map(|(surface, ox, oy)| (surface.clone(), (*ox, *oy).into()));
        let touch = self.state.touch.clone();
        let time = self.time();
        touch.motion(&mut self.state, focus, &TouchMotionEvent { slot: TouchSlot::from(Some(slot)), location: (x, y).into(), time });
        let mut d = String::new();
        for (other, (_, ox, oy)) in self.state.touch_points.iter() {
            if other != &slot {
                let dist = ((x - ox).powi(2) + (y - oy).powi(2)).sqrt();
                d.push_str(&format!(" d{other}={dist:.0}"));
            }
        }
        log(&format!("touch m s{slot} ({x:.0},{y:.0}) pts={}{}", self.state.touch_points.len(), d));
    }

    /// A touch point lifted.
    pub fn touch_up(&mut self, slot: u32) {
        self.state.touch_points.remove(&slot);
        let touch = self.state.touch.clone();
        let time = self.time();
        touch.up(&mut self.state, &TouchUpEvent { slot: TouchSlot::from(Some(slot)), serial: SERIAL_COUNTER.next_serial(), time });
        log(&format!("touch up s{slot}"));
    }

    /// Every touch point was cancelled at once (the gestures were taken over, e.g. by the system UI).
    pub fn touch_cancel(&mut self) {
        self.state.touch_points.clear();
        let touch = self.state.touch.clone();
        touch.cancel(&mut self.state);
        log("touch cancel");
    }

    /// Ends the current batch of touch events (one per screen frame, after all the points that moved in it).
    pub fn touch_frame(&mut self) {
        let touch = self.state.touch.clone();
        touch.frame(&mut self.state);
    }

    /// `code` is a Linux evdev key code (KEY_A = 30), as reported by Android's KeyEvent.getScanCode().
    pub fn key(&mut self, code: u32, pressed: bool) {
        let Some(keyboard) = self.state.seat.get_keyboard() else { return };
        let state = if pressed { KeyState::Pressed } else { KeyState::Released };
        let time = self.time();
        // xkb key codes are evdev codes + 8.
        keyboard.input::<(), _>(&mut self.state, Keycode::new(code + 8), state, SERIAL_COUNTER.next_serial(), time, |_, _, _| FilterResult::Forward);
    }

    /// Screen rectangle (x, y, width, height) of the topmost window, for tests.
    pub fn top_window_rect(&self) -> Option<(isize, isize, usize, usize)> {
        let index = self.state.windows.iter().rposition(|w| !w.content.pixels.is_empty())?;
        let (x, y) = self.state.origin(index);
        Some((x, y, self.state.windows[index].content.width, self.state.windows[index].content.height))
    }

    fn time(&self) -> u32 {
        self.started.elapsed().as_millis() as u32
    }

    /// Windows are stacked in the order they were opened, each centred (stepped so earlier ones stay visible).
    fn draw(&mut self) {
        let (sw, sh) = self.state.size;
        self.frame.fill(BACKGROUND);
        for index in 0..self.state.windows.len() {
            for layer in self.state.layers(index) {
                blit(&mut self.frame, (sw, sh), layer.content, layer.x, layer.y);
            }
        }
    }
}

/// Draws one surface's pixels onto the frame at (x0, y0), blending by its (premultiplied) alpha.
/// A hardware buffer is locked in place and blitted straight from the client's memory: zero copy.
static LOCK_FAIL_SAID: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
fn blit(frame: &mut [u32], (sw, sh): (usize, usize), c: &Content, x0: isize, y0: isize) {
    if c.pixels.is_empty() && c.hw.is_none() {
        return;
    }
    // The client's buffer, mapped for CPU reads. Its pixels never leave the place the client drew them.
    let locked = c.hw.as_ref().and_then(|f| f.ahb.lock());
    if c.hw.is_some() && locked.is_none() && !LOCK_FAIL_SAID.swap(true, std::sync::atomic::Ordering::Relaxed) {
        crate::log("a hardware buffer could not be locked for the CPU blit; that window shows nothing");
    }
    if c.hw.is_some() {
        metrics::BLIT_ZC.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    } else {
        metrics::BLIT_SHM.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    }
    for row in 0..c.height {
        let y = y0 + row as isize;
        if y < 0 || y >= sh as isize {
            continue;
        }
        let skip = (-x0).max(0) as usize;
        let left = x0.max(0) as usize;
        if skip >= c.width || left >= sw {
            continue;
        }
        let len = (c.width - skip).min(sw - left);
        let target = y as usize * sw + left;
        // A picture drawn at a higher scale: take every scale-th pixel.
        if !c.pixels.is_empty() {
            let source = row * c.scale * c.px_width;
            for i in 0..len {
                let src = c.pixels[source + (skip + i) * c.scale];
                let alpha = src >> 24;
                frame[target + i] = if alpha == 255 { src } else { over(src, frame[target + i], alpha) };
            }
        } else if let (Some(f), Some(l)) = (&c.hw, &locked) {
            for i in 0..len {
                let off = row * c.scale * l.stride + (skip + i) * c.scale * 4;
                // SAFETY: the buffer is locked and mapped; the range is inside it (rows are padded, pixels are 4-byte).
                let v = unsafe { (l.ptr.add(off) as *const u32).read_unaligned() }.to_le();
                // The client drew wl_shm-style bytes (B, G, R, A) when `swap` is set; the buffer holds R, G, B, A.
                let src = if f.swap { (v & 0xFF00FF00) | ((v & 0x000000FF) << 16) | ((v & 0x00FF0000) >> 16) } else { v };
                let alpha = if f.alpha { src >> 24 } else { 255 };
                frame[target + i] = if alpha == 255 { src | 0xFF00_0000 } else { over(src, frame[target + i], alpha) };
            }
        }
    }
}

/// Premultiplied `src` over `dst` (both R, G, B, A in memory order), `alpha` being src's alpha 0..=255.
fn over(src: u32, dst: u32, alpha: u32) -> u32 {
    let inv = 255 - alpha;
    let channel = |shift: u32| {
        let s = (src >> shift) & 255;
        let d = (dst >> shift) & 255;
        (s + d * inv / 255).min(255) << shift
    };
    channel(0) | channel(8) | channel(16) | (255 << 24)
}

/// Copies a shared-memory buffer into tightly packed, opaque RGBA. None for unsupported or inconsistent buffers.
fn read_shm(buffer: &wl_buffer::WlBuffer) -> Option<(usize, usize, Vec<u32>)> {
    with_buffer_contents(buffer, |ptr, len, data| {
        let has_alpha = match data.format {
            wl_shm::Format::Argb8888 => true,
            wl_shm::Format::Xrgb8888 => false,
            _ => return None,
        };
        let (width, height) = (usize::try_from(data.width).ok()?, usize::try_from(data.height).ok()?);
        let (stride, offset) = (usize::try_from(data.stride).ok()?, usize::try_from(data.offset).ok()?);
        let row_bytes = width.checked_mul(4)?;
        let end = height.checked_sub(1)?.checked_mul(stride)?.checked_add(offset)?.checked_add(row_bytes)?;
        if stride < row_bytes || end > len {
            return None;
        }
        let mut pixels = Vec::with_capacity(width * height);
        for row in 0..height {
            // SAFETY: the range was checked against the pool length above. The client can still
            // write to the memory while we copy, which at worst tears the picture.
            let bytes = unsafe { std::slice::from_raw_parts(ptr.add(offset + row * stride), row_bytes) };
            pixels.extend(bytes.chunks_exact(4).map(|p| if has_alpha { rgba_a(p[2], p[1], p[0], p[3]) } else { rgba(p[2], p[1], p[0]) }));
        }
        Some((width, height, pixels))
    })
    .ok()
    .flatten()
}

/// One surface of a window with where it goes on the screen.
struct Layer<'a> {
    surface: WlSurface,
    content: &'a Content,
    x: isize,
    y: isize,
}

/// A window's surface tree, bottom to top, with each surface's offset from the window's own surface.
fn surface_stack(root: &WlSurface) -> Vec<(WlSurface, (i32, i32))> {
    let mut out = Vec::new();
    let location = |states: &smithay::wayland::compositor::SurfaceData| {
        let loc = states.cached_state.get::<SubsurfaceCachedState>().current().location;
        (loc.x, loc.y)
    };
    with_surface_tree_upward(
        root,
        (0, 0),
        |_, states, &(px, py)| {
            let (x, y) = location(states);
            TraversalAction::DoChildren((px + x, py + y))
        },
        |surface, states, &(px, py)| {
            let (x, y) = location(states);
            out.push((surface.clone(), (px + x, py + y)));
        },
        |_, _, _| true,
    );
    out
}

/// Where a surface's window geometry (the frame without shadows) starts inside its buffer.
fn window_geometry_origin(surface: &WlSurface) -> (i32, i32) {
    with_states(surface, |states| {
        states.cached_state.get::<SurfaceCachedState>().current().geometry.map(|g| (g.loc.x, g.loc.y)).unwrap_or((0, 0))
    })
}

/// Size of a surface's window geometry (the frame without shadows), if the client set one.
fn geometry_size(surface: &WlSurface) -> Option<(i32, i32)> {
    with_states(surface, |states| states.cached_state.get::<SurfaceCachedState>().current().geometry.map(|g| (g.size.w, g.size.h)))
}

/// The window's own surface that clients commit to, which may be a subsurface's parent chain's root.
fn root_surface(surface: &WlSurface) -> WlSurface {
    let mut root = surface.clone();
    while let Some(parent) = get_parent(&root) {
        root = parent;
    }
    root
}

impl State {
    /// Tells a surface which output it is on and the scale to draw at; clients (browsers) size their buffers by it.
    fn announce_surface(&self, surface: &WlSurface) {
        self.output.enter(surface);
        with_states(surface, |data| send_surface_state(surface, data, self.scale, Transform::Normal));
    }

    /// Where a popup goes relative to its parent's window geometry, moved (flipped, slid) to stay on the screen.
    fn place_popup(&self, index: usize, parent: &WlSurface, positioner: &PositionerState) -> Rectangle<i32, smithay::utils::Logical> {
        let (px, py) = self.root_origin(index, parent);
        let (gx, gy) = window_geometry_origin(parent);
        let target = Rectangle::new(
            (-(px as i32 + gx), -(py as i32 + gy)).into(),
            (self.size.0 as i32, self.size.1 as i32).into(),
        );
        positioner.get_unconstrained_geometry(target)
    }

    /// Top-left corner of window `index` on the screen.
    fn origin(&self, index: usize) -> (isize, isize) {
        let (sw, sh) = self.size;
        if let Some(pos) = self.windows[index].pos {
            return pos;
        }
        let win = &self.windows[index].content;
        let step = index as isize * 32;
        // Centred, but never with the top-left corner (title bar, menus) pushed off the screen.
        (((sw as isize - win.width as isize) / 2 + step).max(0), ((sh as isize - win.height as isize) / 2 + step).max(0))
    }

    /// Where a window's own surface or one of its popups goes on the screen (the root of a surface tree).
    fn root_origin(&self, index: usize, root: &WlSurface) -> (isize, isize) {
        let win = &self.windows[index];
        if win.toplevel.wl_surface() == root {
            return self.origin(index);
        }
        let Some(popup) = win.popups.iter().find(|p| p.popup.wl_surface() == root) else { return self.origin(index) };
        let parent = popup.popup.get_parent_surface().map(|p| root_surface(&p));
        let (px, py) = match &parent {
            Some(parent) if parent != root => self.root_origin(index, parent),
            _ => self.origin(index),
        };
        let (gx, gy) = parent.as_ref().map(window_geometry_origin).unwrap_or((0, 0));
        let loc = popup.popup.with_pending_state(|s| s.geometry.loc);
        (px + (gx + loc.x) as isize, py + (gy + loc.y) as isize)
    }

    /// What window `index` shows, bottom to top: its own surface and subsurfaces, then its popups.
    fn layers(&self, index: usize) -> Vec<Layer<'_>> {
        let win = &self.windows[index];
        if !win.has_content() {
            return Vec::new();
        }
        let mut roots = vec![win.toplevel.wl_surface().clone()];
        roots.extend(win.popups.iter().map(|p| p.popup.wl_surface().clone()));
        let mut out = Vec::new();
        for root in roots {
            let (x0, y0) = self.root_origin(index, &root);
            for (surface, (dx, dy)) in surface_stack(&root) {
                let content = if surface == root {
                    if &root == win.toplevel.wl_surface() {
                        &win.content
                    } else {
                        match win.popups.iter().find(|p| p.popup.wl_surface() == &root) {
                            Some(p) => &p.content,
                            None => continue,
                        }
                    }
                } else {
                    match win.subs.get(&surface.id()) {
                        Some(sub) => &sub.content,
                        None => continue,
                    }
                };
                if content.has_content() {
                    out.push(Layer { surface, content, x: x0 + dx as isize, y: y0 + dy as isize });
                }
            }
        }
        out
    }

    /// The toplevel surface of the window that `surface` (a popup or subsurface included) belongs to.
    fn toplevel_of(&self, surface: &WlSurface) -> WlSurface {
        let root = root_surface(surface);
        for win in &self.windows {
            if win.popups.iter().any(|p| p.popup.wl_surface() == &root) {
                return win.toplevel.wl_surface().clone();
            }
        }
        root
    }

    /// Continues a window move or resize with the pointer at its current position. False if nothing is being dragged.
    fn drag(&mut self) -> bool {
        let (x, y) = self.pointer_pos;
        let Some(grab) = &self.grab else { return false };
        match grab {
            Grab::Move { surface, grab_dx, grab_dy } => {
                let new = ((x - grab_dx).round() as isize, ((y - grab_dy).round() as isize).max(0));
                if let Some(win) = self.windows.iter_mut().find(|w| w.toplevel.wl_surface() == surface) {
                    win.pos = Some(new);
                }
            }
            Grab::Resize { surface, edges, start, size, pos } => {
                use xdg_toplevel::ResizeEdge as E;
                let (dx, dy) = ((x - start.0) as i32, (y - start.1) as i32);
                let left = matches!(edges, E::Left | E::TopLeft | E::BottomLeft);
                let right = matches!(edges, E::Right | E::TopRight | E::BottomRight);
                let top = matches!(edges, E::Top | E::TopLeft | E::TopRight);
                let bottom = matches!(edges, E::Bottom | E::BottomLeft | E::BottomRight);
                let width = (size.0 + if right { dx } else if left { -dx } else { 0 }).max(120);
                let height = (size.1 + if bottom { dy } else if top { -dy } else { 0 }).max(80);
                let new_pos = (pos.0 + if left { (size.0 - width) as isize } else { 0 }, pos.1 + if top { (size.1 - height) as isize } else { 0 });
                let surface = surface.clone();
                if let Some(win) = self.windows.iter_mut().find(|w| w.toplevel.wl_surface() == &surface) {
                    win.pos = Some(new_pos);
                    win.toplevel.with_pending_state(|state| {
                        state.states.set(xdg_toplevel::State::Resizing);
                        state.size = Some((width, height).into());
                    });
                    win.toplevel.send_pending_configure();
                }
            }
        }
        self.dirty = true;
        true
    }

    /// Dismisses the grabbing popups (a click landed outside all of them).
    fn dismiss_popups(&mut self) {
        for win in &mut self.windows {
            for popup in win.popups.iter_mut().filter(|p| p.grabbed) {
                popup.popup.send_popup_done();
                popup.grabbed = false;
            }
        }
    }

    /// Is `surface` part of a popup?
    fn in_popup(&self, surface: &WlSurface) -> bool {
        let root = root_surface(surface);
        self.windows.iter().any(|w| w.popups.iter().any(|p| p.popup.wl_surface() == &root))
    }

    /// The topmost surface under (x, y), with that surface's origin (what smithay needs as the focus location).
    fn window_at(&self, x: f64, y: f64) -> Option<(WlSurface, Point<f64, smithay::utils::Logical>)> {
        (0..self.windows.len()).rev().find_map(|index| {
            self.layers(index).into_iter().rev().find_map(|l| {
                let inside = x >= l.x as f64 && y >= l.y as f64 && x < (l.x + l.content.width as isize) as f64 && y < (l.y + l.content.height as isize) as f64;
                // A surface can declare where it takes input (Firefox's page container takes none and lets the window below it have it).
                let local = ((x - l.x as f64).floor() as i32, (y - l.y as f64).floor() as i32);
                let accepts = with_states(&l.surface, |states| {
                    let mut guard = states.cached_state.get::<SurfaceAttributes>();
                    guard.current().input_region.as_ref().is_none_or(|region| region.contains(local))
                });
                (inside && accepts).then(|| (l.surface, (l.x as f64, l.y as f64).into()))
            })
        })
    }
}

impl CompositorHandler for State {
    fn compositor_state(&mut self) -> &mut CompositorState {
        &mut self.compositor
    }

    fn client_compositor_state<'a>(&self, client: &'a Client) -> &'a CompositorClientState {
        &client.get_data::<ClientState>().expect("every client is inserted with ClientState").0
    }

    fn commit(&mut self, surface: &WlSurface) {
        metrics::COMMITS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let presentation = with_states(surface, |states| std::mem::take(&mut states.cached_state.get::<smithay::wayland::presentation::PresentationFeedbackCachedState>().current().callbacks));
        self.presentations.extend(presentation);
        let (buffer, callbacks, buffer_scale) = with_states(surface, |states| {
            let mut guard = states.cached_state.get::<SurfaceAttributes>();
            let attributes = guard.current();
            (attributes.buffer.take(), std::mem::take(&mut attributes.frame_callbacks), attributes.buffer_scale.max(1) as usize)
        });
        if buffer.is_some() {
            metrics::COMMITS_WITH_BUFFER.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        }
        self.frame_callbacks.extend(callbacks);

        // xdg-shell: the first commit has no buffer, and the client waits for our configure.
        if let Some(toplevel) = self.xdg.toplevel_surfaces().iter().find(|t| t.wl_surface() == surface) {
            if !toplevel.is_initial_configure_sent() {
                toplevel.send_configure();
            }
        }

        // Which window does this surface belong to? A subsurface belongs to the window of its root surface.
        let root = root_surface(surface);
        // xdg_popup: same, the client waits for the first configure.
        if let Some(popup) = self.windows.iter().flat_map(|w| w.popups.iter()).find(|p| p.popup.wl_surface() == surface) {
            if !popup.popup.is_initial_configure_sent() {
                let _ = popup.popup.send_configure();
            }
        }

        if let Some(cursor) = self.cursor.as_mut().filter(|c| &c.surface == surface) {
            match buffer {
                Some(BufferAssignment::NewBuffer(buffer)) => cursor.content.attach(&buffer, buffer_scale),
                Some(BufferAssignment::Removed) => cursor.content.detach(),
                None => {}
            }
            cursor.hotspot = with_states(surface, |states| {
                states.data_map.get::<CursorImageSurfaceData>().map(|d| {
                    let h = d.lock().unwrap().hotspot;
                    (h.x, h.y)
                }).unwrap_or((0, 0))
            });
            self.dirty = true;
            return;
        }
        let Some(window) = self.windows.iter_mut().find(|w| w.toplevel.wl_surface() == &root || w.popups.iter().any(|p| p.popup.wl_surface() == &root)) else {
            // Other surfaces we do not draw yet: let the client reuse the buffer.
            if let Some(BufferAssignment::NewBuffer(buffer)) = buffer {
                buffer.release();
            }
            return;
        };
        let mut created = false;
        let content = if surface == &root {
            if &root == window.toplevel.wl_surface() {
                &mut window.content
            } else {
                &mut window.popups.iter_mut().find(|p| p.popup.wl_surface() == &root).expect("checked above").content
            }
        } else {
            let new_id = self.next_window_id;
            let sub = window.subs.entry(surface.id()).or_insert_with(|| Sub { surface: surface.clone(), content: Content::new(new_id) });
            if sub.content.id == new_id {
                self.next_window_id += 1;
                created = true;
            }
            &mut sub.content
        };
        match buffer {
            Some(BufferAssignment::NewBuffer(buffer)) => content.attach(&buffer, buffer_scale),
            Some(BufferAssignment::Removed) => content.detach(),
            None => {}
        }
        // wp_viewport: the client says how big the buffer is shown (a browser's page is drawn at 2x pixels).
        let destination = with_states(surface, |states| states.cached_state.get::<ViewportCachedState>().current().dst);
        if let Some(size) = destination {
            if content.has_content() {
                (content.width, content.height) = (size.w.max(1) as usize, size.h.max(1) as usize);
            }
        }
        // A window bigger than the screen (a browser's saved size, a wide dialog) is asked to fit it. Browsers
        // draw into a subsurface, so the size is the extent of the whole surface tree, not just the root buffer.
        let (screen_w, screen_h) = self.size;
        if &root == window.toplevel.wl_surface() {
            let (mut width, mut height) = (window.content.width as isize, window.content.height as isize);
            for (stacked, (dx, dy)) in surface_stack(&root) {
                if let Some(sub) = window.subs.get(&stacked.id()) {
                    width = width.max(dx as isize + sub.content.width as isize);
                    height = height.max(dy as isize + sub.content.height as isize);
                }
            }
            if width > screen_w as isize || height > screen_h as isize {
                let fit = (width.min(screen_w as isize) as i32, height.min(screen_h as isize) as i32);
                window.toplevel.with_pending_state(|state| state.size = Some(fit.into()));
                window.toplevel.send_pending_configure();
            }
        }
        if created {
            self.announce_surface(surface);
        }
        // A commit with no buffer can still move a subsurface or reorder the stack.
        self.dirty = true;
    }
}

impl XdgShellHandler for State {
    fn xdg_shell_state(&mut self) -> &mut XdgShellState {
        &mut self.xdg
    }

    fn new_toplevel(&mut self, toplevel: ToplevelSurface) {
        let (fullscreen, size) = (self.fullscreen, self.size);
        toplevel.with_pending_state(|state| {
            state.states.set(xdg_toplevel::State::Activated);
            if fullscreen {
                state.states.set(xdg_toplevel::State::Fullscreen);
                state.size = Some((size.0 as i32, size.1 as i32).into());
            }
        });
        let surface = toplevel.wl_surface().clone();
        let id = self.next_window_id;
        self.next_window_id += 1;
        self.windows.push(Window { toplevel, content: Content::new(id), subs: HashMap::new(), popups: Vec::new(), pos: None, restore: None });
        self.announce_surface(&surface);
        // New windows get the keyboard, like most desktops. Clicking another window moves it.
        if let Some(keyboard) = self.seat.get_keyboard() {
            keyboard.set_focus(self, Some(surface), SERIAL_COUNTER.next_serial());
        }
    }

    fn new_popup(&mut self, popup: PopupSurface, positioner: PositionerState) {
        let Some(parent) = popup.get_parent_surface().map(|p| root_surface(&p)) else { return };
        let Some(index) = self.windows.iter().position(|w| w.toplevel.wl_surface() == &parent || w.popups.iter().any(|p| p.popup.wl_surface() == &parent)) else { return };
        let geometry = self.place_popup(index, &parent, &positioner);
        popup.with_pending_state(|state| {
            state.geometry = geometry;
            state.positioner = positioner;
        });
        let surface = popup.wl_surface().clone();
        let id = self.next_window_id;
        self.next_window_id += 1;
        self.windows[index].popups.push(Popup { popup, content: Content::new(id), grabbed: false });
        self.announce_surface(&surface);
    }

    fn grab(&mut self, popup: PopupSurface, _seat: wl_seat::WlSeat, _serial: Serial) {
        for win in &mut self.windows {
            for p in win.popups.iter_mut().filter(|p| p.popup.wl_surface() == popup.wl_surface()) {
                p.grabbed = true;
            }
        }
    }

    fn reposition_request(&mut self, popup: PopupSurface, positioner: PositionerState, token: u32) {
        let parent = popup.get_parent_surface().map(|p| root_surface(&p));
        if let Some(index) = parent.as_ref().and_then(|parent| self.windows.iter().position(|w| w.toplevel.wl_surface() == parent || w.popups.iter().any(|p| p.popup.wl_surface() == parent))) {
            let geometry = self.place_popup(index, parent.as_ref().expect("found a window"), &positioner);
            popup.with_pending_state(|state| {
                state.geometry = geometry;
                state.positioner = positioner;
            });
        }
        popup.send_repositioned(token);
        let _ = popup.send_configure();
        self.dirty = true;
    }

    fn move_request(&mut self, surface: ToplevelSurface, _seat: wl_seat::WlSeat, _serial: Serial) {
        let Some(index) = self.windows.iter().position(|w| w.toplevel.wl_surface() == surface.wl_surface()) else { return };
        let (x0, y0) = self.origin(index);
        let (x, y) = self.press_pos;
        self.grab = Some(Grab::Move { surface: surface.wl_surface().clone(), grab_dx: x - x0 as f64, grab_dy: y - y0 as f64 });
    }

    fn resize_request(&mut self, surface: ToplevelSurface, _seat: wl_seat::WlSeat, _serial: Serial, edges: xdg_toplevel::ResizeEdge) {
        let Some(index) = self.windows.iter().position(|w| w.toplevel.wl_surface() == surface.wl_surface()) else { return };
        let pos = self.origin(index);
        let win = &self.windows[index];
        let size = geometry_size(surface.wl_surface()).unwrap_or((win.content.width as i32, win.content.height as i32));
        self.grab = Some(Grab::Resize { surface: surface.wl_surface().clone(), edges, start: self.press_pos, size, pos });
    }

    fn maximize_request(&mut self, surface: ToplevelSurface) {
        let screen = (self.size.0 as i32, self.size.1 as i32);
        if let Some(index) = self.windows.iter().position(|w| w.toplevel.wl_surface() == surface.wl_surface()) {
            let before = (geometry_size(surface.wl_surface()), self.windows[index].pos);
            let win = &mut self.windows[index];
            win.restore.get_or_insert(before);
            win.pos = Some((0, 0));
            win.toplevel.with_pending_state(|state| {
                state.states.set(xdg_toplevel::State::Maximized);
                state.size = Some(screen.into());
            });
        }
        surface.send_pending_configure();
        self.dirty = true;
    }

    fn unmaximize_request(&mut self, surface: ToplevelSurface) {
        if let Some(win) = self.windows.iter_mut().find(|w| w.toplevel.wl_surface() == surface.wl_surface()) {
            let (size, pos) = win.restore.take().unwrap_or((None, None));
            win.pos = pos;
            win.toplevel.with_pending_state(|state| {
                state.states.unset(xdg_toplevel::State::Maximized);
                state.size = size.map(Into::into);
            });
        }
        surface.send_pending_configure();
        self.dirty = true;
    }

    fn toplevel_destroyed(&mut self, _surface: ToplevelSurface) {
        self.dirty = true;
    }
}

// xdg-shell requires seat support to exist. No seat is advertised until input is added.
impl SeatHandler for State {
    type KeyboardFocus = WlSurface;
    type PointerFocus = WlSurface;
    type TouchFocus = WlSurface;
    fn seat_state(&mut self) -> &mut SeatState<State> {
        &mut self.seat_state
    }

    // The clipboard follows the keyboard: the focused window's client may read the selection.
    // The pointer picture: a client sets a surface to show (or hides it). Its pixels arrive with its commits.
    fn cursor_image(&mut self, _seat: &Seat<State>, image: CursorImageStatus) {
        match image {
            CursorImageStatus::Surface(surface) => {
                self.named = None;
                if self.cursor.as_ref().is_none_or(|c| c.surface != surface) {
                    let id = self.next_window_id;
                    self.next_window_id += 1;
                    self.cursor = Some(Cursor { surface, content: Content::new(id), hotspot: (0, 0) });
                }
                if let Some(c) = self.cursor.as_ref() {
                    let hot = with_states(&c.surface, |st| st.data_map.get::<CursorImageSurfaceData>().map(|d| { let h = d.lock().unwrap().hotspot; (h.x, h.y) }));
                    static LAST: std::sync::Mutex<String> = std::sync::Mutex::new(String::new());
                    let line = format!("cursor surface: size {}x{} (buffer {}x{}), hotspot {:?}", c.content.width, c.content.height, c.content.px_width, c.content.px_height, hot);
                    if let Ok(mut last) = LAST.lock() {
                        if *last != line {
                            log(&line);
                            *last = line;
                        }
                    }
                }
            }
            CursorImageStatus::Named(icon) => {
                self.cursor = None;
                self.set_named(icon);
            }
            CursorImageStatus::Hidden => {
                self.cursor = None;
                self.named = None;
            }
        }
        self.dirty = true;
    }

    fn focus_changed(&mut self, seat: &Seat<State>, focused: Option<&WlSurface>) {
        set_data_device_focus(&self.display_handle, seat, focused.and_then(|surface| surface.client()));
    }
}

// Clipboard and drag and drop between clients (GTK needs the global to set up its seat at all). Clients
// exchange the data themselves; the compositor only introduces them.
impl SelectionHandler for State {
    type SelectionUserData = ();
}
impl DataDeviceHandler for State {
    fn data_device_state(&self) -> &DataDeviceState {
        &self.data_device
    }
}
impl ClientDndGrabHandler for State {}
impl ServerDndGrabHandler for State {}
impl BufferHandler for State {
    fn buffer_destroyed(&mut self, _buffer: &wl_buffer::WlBuffer) {}
}
impl ShmHandler for State {
    fn shm_state(&self) -> &ShmState {
        &self.shm
    }
}
impl OutputHandler for State {}

delegate_compositor!(State);
delegate_xdg_shell!(State);
delegate_shm!(State);
delegate_output!(State);
delegate_seat!(State);
delegate_data_device!(State);
delegate_viewporter!(State);
delegate_presentation!(State);
delegate_pointer_constraints!(State);
delegate_relative_pointer!(State);

impl PointerConstraintsHandler for State {
    fn new_constraint(&mut self, surface: &WlSurface, _pointer: &PointerHandle<State>) {
        log(&format!("pointer constraint requested by {:?}; pointer focus is {}", surface.id(), if self.pointer.current_focus().as_ref() == Some(surface) { "that surface" } else { "another surface or none" }));
        self.update_lock();
    }
    fn cursor_position_hint(&mut self, _surface: &WlSurface, _pointer: &PointerHandle<State>, _location: Point<f64, smithay::utils::Logical>) {}
}

impl TabletSeatHandler for State {}
delegate_cursor_shape!(State);

impl State {
    /// Show a pointer shape by name, from the theme in the guest (nothing if the theme lacks it).
    fn set_named(&mut self, icon: CursorIcon) {
        let key = icon.name();
        if !self.theme_cache.contains_key(key) {
            let mut names = vec![key];
            names.extend_from_slice(icon.alt_names());
            let frames = self.theme.load(&names, 24 * self.scale.max(1) as u32);
            log(&format!("cursor shape {key}: {}", match &frames { Some(f) => format!("{} frame(s), {}x{}", f.len(), f[0].width, f[0].height), None => "not in the theme".into() }));
            self.theme_cache.insert(key, frames);
        }
        self.named = self.theme_cache.get(key).cloned().flatten().map(|frames| {
            let id = self.next_window_id;
            self.next_window_id += 1;
            Named { frames, id, started: Instant::now(), shown: 0 }
        });
    }

    /// Keep the pointer lock in step with focus: a lock is active only while its window is under the pointer.
    fn update_lock(&mut self) {
        let pointer = self.pointer.clone();
        let focus = pointer.current_focus();
        if let Some(held) = self.locked.clone() {
            let alive = with_pointer_constraint(&held, &pointer, |c| c.is_some_and(|c| c.is_active()));
            if !alive || focus.as_ref() != Some(&held) {
                with_pointer_constraint(&held, &pointer, |c| {
                    if let Some(c) = c {
                        if c.is_active() {
                            c.deactivate();
                        }
                    }
                });
                self.locked = None;
                log(&format!("pointer lock released (alive: {alive})"));
            }
        }
        if self.locked.is_none() {
            if let Some(surface) = focus {
                let locked = with_pointer_constraint(&surface, &pointer, |c| match c {
                    Some(c) if matches!(*c, PointerConstraint::Locked(_)) => {
                        c.activate();
                        true
                    }
                    _ => false,
                });
                if locked {
                    log("pointer lock active");
                    self.locked = Some(surface);
                }
            }
        }
    }
}

/// Counters for the frame-rate report in the log (reset every time they are printed).
pub mod metrics {
    use std::sync::atomic::{AtomicU64, Ordering::Relaxed};
    pub static COMMITS: AtomicU64 = AtomicU64::new(0);
    pub static COMMITS_WITH_BUFFER: AtomicU64 = AtomicU64::new(0);
    pub static CALLBACKS: AtomicU64 = AtomicU64::new(0);
    pub static TICKS: AtomicU64 = AtomicU64::new(0);
    pub static DRAWS: AtomicU64 = AtomicU64::new(0);
    pub static DRAW_US: AtomicU64 = AtomicU64::new(0);
    pub static SWAP_US: AtomicU64 = AtomicU64::new(0);
    pub static DRAW_MAX_US: AtomicU64 = AtomicU64::new(0);
    pub static FRAMES: AtomicU64 = AtomicU64::new(0);
    pub static POOL_HITS: AtomicU64 = AtomicU64::new(0);
    pub static POOL_FRESH: AtomicU64 = AtomicU64::new(0);
    pub static BLIT_ZC: AtomicU64 = AtomicU64::new(0);
    pub static BLIT_SHM: AtomicU64 = AtomicU64::new(0);
    pub static EVICTED: AtomicU64 = AtomicU64::new(0);

    pub fn take(counter: &AtomicU64) -> u64 {
        counter.swap(0, Relaxed)
    }

    /// One line: per-second rates over `secs` seconds.
    pub fn report(secs: f64) -> String {
        let per = |c: &AtomicU64| take(c) as f64 / secs;
        let draws = DRAWS.load(Relaxed).max(1) as f64;
        let line = format!(
            "frames: commits {:.0}/s ({:.0}/s with a buffer), frame callbacks {:.0}/s, loop turns {:.0}/s, draws {:.0}/s, draw {:.1} ms avg ({:.1} in swap), {:.1} ms max, shown {:.0}/s, buffers {:.0}/s from the queue ({:.0}/s fresh), blits {:.0}/s zero-copy ({:.0}/s from shm)",
            per(&COMMITS), per(&COMMITS_WITH_BUFFER), per(&CALLBACKS), per(&TICKS), DRAWS.load(Relaxed) as f64 / secs,
            DRAW_US.load(Relaxed) as f64 / draws / 1000.0, SWAP_US.load(Relaxed) as f64 / draws / 1000.0, DRAW_MAX_US.load(Relaxed) as f64 / 1000.0,
            per(&FRAMES), per(&POOL_HITS), per(&POOL_FRESH), per(&BLIT_ZC), per(&BLIT_SHM),
        );
        for c in [&DRAWS, &DRAW_US, &SWAP_US, &DRAW_MAX_US, &FRAMES, &POOL_HITS, &POOL_FRESH, &BLIT_ZC, &BLIT_SHM] {
            take(c);
        }
        line
    }
}
