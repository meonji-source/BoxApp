//! Box's Wayland compositor. Step 1: software (wl_shm) clients only, no input.
//! This file has no Android code, so it can be run and tested on any Linux machine.

use smithay::{
    delegate_compositor, delegate_output, delegate_seat, delegate_shm, delegate_xdg_shell,
    backend::input::{Axis, ButtonState, KeyState},
    input::{
        keyboard::{FilterResult, Keycode, XkbConfig},
        pointer::{AxisFrame, ButtonEvent, MotionEvent, PointerHandle},
        Seat, SeatHandler, SeatState,
    },
    output::{Mode, Output, PhysicalProperties, Scale, Subpixel},
    reexports::{
        wayland_protocols::xdg::shell::server::xdg_toplevel,
        wayland_server::{
            backend::{ClientData, ClientId, DisconnectReason},
            Resource,
            protocol::{wl_buffer, wl_callback, wl_seat, wl_shm, wl_surface::WlSurface},
            Client, Display, ListeningSocket,
        },
    },
    utils::{Point, Serial, Transform, SERIAL_COUNTER},
    wayland::{
        buffer::BufferHandler,
        compositor::{with_states, BufferAssignment, CompositorClientState, CompositorHandler, CompositorState, SurfaceAttributes},
        output::OutputHandler,
        shell::xdg::{PopupSurface, PositionerState, ToplevelSurface, XdgShellHandler, XdgShellState},
        shm::{with_buffer_contents, ShmHandler, ShmState},
    },
};
use std::{io, os::fd::AsRawFd, path::Path, sync::Arc, time::Instant};

#[cfg(target_os = "android")]
mod android;
mod gl;
mod hw;

const BACKGROUND: u32 = rgba(30, 34, 46);
/// The same colour for the GPU renderer.
pub const BACKGROUND_RGB: [f32; 3] = [30.0 / 255.0, 34.0 / 255.0, 46.0 / 255.0];

/// One pixel in memory order R, G, B, A (little endian), which is what Android's RGBA_8888 expects.
const fn rgba(r: u8, g: u8, b: u8) -> u32 {
    u32::from_le_bytes([r, g, b, 255])
}

struct Window {
    toplevel: ToplevelSurface,
    /// Size in the compositor's logical coordinates (buffer pixels / scale).
    width: usize,
    height: usize,
    /// Buffer size in pixels, and the scale the client drew it at (wl_surface.set_buffer_scale).
    px_width: usize,
    px_height: usize,
    scale: usize,
    pixels: Vec<u32>,
    /// Instead of `pixels`: a hardware buffer the client drew into, sampled by the GPU in place.
    hw: Option<hw::HwFrame>,
    /// Identifies the window for a renderer; `generation` changes whenever `pixels` does.
    id: u64,
    generation: u64,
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
    pub hw: Option<(*mut std::ffi::c_void, bool)>,
}

impl Window {
    fn has_content(&self) -> bool {
        !self.pixels.is_empty() || self.hw.is_some()
    }
}

struct State {
    compositor: CompositorState,
    xdg: XdgShellState,
    shm: ShmState,
    seat_state: SeatState<State>,
    seat: Seat<State>,
    pointer: PointerHandle<State>,
    windows: Vec<Window>,
    frame_callbacks: Vec<wl_callback::WlCallback>,
    size: (usize, usize),
    pointer_pos: (f64, f64),
    dirty: bool,
    next_window_id: u64,
    /// Ask every new window to fill the screen (for a desktop running as one window).
    fullscreen: bool,
}

#[derive(Default)]
struct ClientState(CompositorClientState);
impl ClientData for ClientState {
    fn initialized(&self, _: ClientId) {}
    fn disconnected(&self, _: ClientId, _: DisconnectReason) {}
}

pub struct Server {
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
        // The keymap is compiled here, so the keyboard layout files must be readable by this process
        // (point XKB_CONFIG_ROOT at the installed system's /usr/share/X11/xkb before calling).
        seat.add_keyboard(XkbConfig::default(), 400, 30)
            .map_err(|e| io::Error::other(format!("keyboard layout unavailable ({e}); install xkeyboard-config")))?;
        let state = State {
            compositor: CompositorState::new::<State>(&dh),
            xdg: XdgShellState::new::<State>(&dh),
            shm: ShmState::new::<State>(&dh, vec![]),
            seat_state,
            seat,
            pointer,
            windows: Vec::new(),
            frame_callbacks: Vec::new(),
            size: (width, height),
            pointer_pos: (width as f64 / 2.0, height as f64 / 2.0),
            dirty: true,
            next_window_id: 1,
            fullscreen: false,
        };
        let output = Output::new(
            "box-0".into(),
            PhysicalProperties { size: (0, 0).into(), subpixel: Subpixel::Unknown, make: "Box".into(), model: "Android".into() },
        );
        output.create_global::<State>(&dh);
        let mode = Mode { size: (physical_w as i32, physical_h as i32).into(), refresh: 60_000 };
        output.change_current_state(Some(mode), Some(Transform::Normal), Some(Scale::Integer(scale as i32)), Some((0, 0).into()));
        output.set_preferred(mode);

        // A socket left behind by a killed app would make bind fail.
        let _ = std::fs::remove_file(socket_path);
        let socket = ListeningSocket::bind_absolute(socket_path.to_path_buf()).map_err(io::Error::other)?;
        Ok(Server { display, socket, state, frame: vec![BACKGROUND; width * height], started: Instant::now(), _output: output })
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
        let changed = self.state.dirty || before != self.state.windows.len();
        self.state.dirty = false;
        let time = self.started.elapsed().as_millis() as u32;
        for callback in self.state.frame_callbacks.drain(..) {
            callback.done(time);
        }
        self.display.flush_clients()?;
        Ok(changed)
    }

    /// Windows opened from now on are told to fill the whole screen. Used to run a desktop session
    /// (a compositor of its own) as the only window.
    /// Offers clients buffers allocated by the compositor (box_buffers_v1). Only call when a GPU renderer draws the
    /// scene: those buffers are sampled by the GPU and cannot be drawn by the CPU renderer.
    pub fn enable_hw_buffers(&mut self) {
        hw::create_global(&self.display.handle());
    }

    pub fn set_fullscreen(&mut self, on: bool) {
        self.state.fullscreen = on;
    }

    /// Logical size of the screen (real pixels / scale).
    pub fn logical_size(&self) -> (usize, usize) {
        self.state.size
    }

    /// The windows to draw, bottom to top.
    pub fn scene(&self) -> Vec<SceneWindow<'_>> {
        self.state
            .windows
            .iter()
            .enumerate()
            .filter(|(_, w)| w.has_content())
            .map(|(index, w)| {
                let (x, y) = self.state.origin(index);
                SceneWindow { id: w.id, generation: w.generation, x, y, width: w.width, height: w.height, px_width: w.px_width, px_height: w.px_height, pixels: &w.pixels, hw: w.hw.as_ref().map(|f| (f.ahb.ptr, f.swap)) }
            })
            .collect()
    }

    pub fn window_count(&self) -> usize {
        self.state.windows.iter().filter(|w| w.has_content()).count()
    }

    /// Pointer moved to (x, y) in screen pixels. Sends enter/leave/motion to whichever window is under it.
    pub fn pointer_motion(&mut self, x: f64, y: f64) {
        let (sw, sh) = self.state.size;
        self.state.pointer_pos = (x.clamp(0.0, sw as f64 - 1.0), y.clamp(0.0, sh as f64 - 1.0));
        self.send_pointer_motion();
    }

    fn send_pointer_motion(&mut self) {
        let (x, y) = self.state.pointer_pos;
        let focus = self.state.window_at(x, y);
        let pointer = self.state.pointer.clone();
        let time = self.time();
        pointer.motion(&mut self.state, focus, &MotionEvent { location: (x, y).into(), serial: SERIAL_COUNTER.next_serial(), time });
        pointer.frame(&mut self.state);
    }

    /// `code` is a Linux button code (BTN_LEFT = 0x110, BTN_RIGHT = 0x111, BTN_MIDDLE = 0x112).
    /// Pressing also gives keyboard focus to the window under the pointer.
    pub fn pointer_button(&mut self, code: u32, pressed: bool) {
        let serial = SERIAL_COUNTER.next_serial();
        let pointer = self.state.pointer.clone();
        if pressed {
            let (x, y) = self.state.pointer_pos;
            let target = self.state.window_at(x, y).map(|(surface, _)| surface);
            if let Some(keyboard) = self.state.seat.get_keyboard() {
                keyboard.set_focus(&mut self.state, target, serial);
            }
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
        let index = self.state.windows.iter().rposition(|w| !w.pixels.is_empty())?;
        let (x, y) = self.state.origin(index);
        Some((x, y, self.state.windows[index].width, self.state.windows[index].height))
    }

    fn time(&self) -> u32 {
        self.started.elapsed().as_millis() as u32
    }

    /// Windows are stacked in the order they were opened, each centred (stepped so earlier ones stay visible).
    fn draw(&mut self) {
        let (sw, sh) = self.state.size;
        self.frame.fill(BACKGROUND);
        for (index, win) in self.state.windows.iter().enumerate() {
            if win.pixels.is_empty() {
                continue;
            }
            let (x0, y0) = self.state.origin(index);
            for row in 0..win.height {
                let y = y0 + row as isize;
                if y < 0 || y >= sh as isize {
                    continue;
                }
                let skip = (-x0).max(0) as usize;
                let left = x0.max(0) as usize;
                if skip >= win.width || left >= sw {
                    continue;
                }
                let len = (win.width - skip).min(sw - left);
                let target = y as usize * sw + left;
                if win.scale == 1 {
                    let source = row * win.width + skip;
                    self.frame[target..target + len].copy_from_slice(&win.pixels[source..source + len]);
                } else {
                    // Picture drawn at a higher scale: take every scale-th pixel.
                    let source = row * win.scale * win.px_width;
                    for i in 0..len {
                        self.frame[target + i] = win.pixels[source + (skip + i) * win.scale];
                    }
                }
            }
        }
    }
}

/// Copies a shared-memory buffer into tightly packed, opaque RGBA. None for unsupported or inconsistent buffers.
fn read_shm(buffer: &wl_buffer::WlBuffer) -> Option<(usize, usize, Vec<u32>)> {
    with_buffer_contents(buffer, |ptr, len, data| {
        if !matches!(data.format, wl_shm::Format::Argb8888 | wl_shm::Format::Xrgb8888) {
            return None;
        }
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
            pixels.extend(bytes.chunks_exact(4).map(|p| rgba(p[2], p[1], p[0])));
        }
        Some((width, height, pixels))
    })
    .ok()
    .flatten()
}

impl State {
    /// Top-left corner of window `index` on the screen.
    fn origin(&self, index: usize) -> (isize, isize) {
        let (sw, sh) = self.size;
        let win = &self.windows[index];
        let step = index as isize * 32;
        ((sw as isize - win.width as isize) / 2 + step, (sh as isize - win.height as isize) / 2 + step)
    }

    /// The topmost window under (x, y), with the window's origin (what smithay needs as the focus location).
    fn window_at(&self, x: f64, y: f64) -> Option<(WlSurface, Point<f64, smithay::utils::Logical>)> {
        (0..self.windows.len()).rev().find_map(|index| {
            let win = &self.windows[index];
            let (x0, y0) = self.origin(index);
            let inside = x >= x0 as f64 && y >= y0 as f64 && x < (x0 + win.width as isize) as f64 && y < (y0 + win.height as isize) as f64;
            (inside && win.has_content()).then(|| (win.toplevel.wl_surface().clone(), (x0 as f64, y0 as f64).into()))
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
        let (buffer, callbacks, buffer_scale) = with_states(surface, |states| {
            let mut guard = states.cached_state.get::<SurfaceAttributes>();
            let attributes = guard.current();
            (attributes.buffer.take(), std::mem::take(&mut attributes.frame_callbacks), attributes.buffer_scale.max(1) as usize)
        });
        self.frame_callbacks.extend(callbacks);

        // xdg-shell: the first commit has no buffer, and the client waits for our configure.
        if let Some(toplevel) = self.xdg.toplevel_surfaces().iter().find(|t| t.wl_surface() == surface) {
            if !toplevel.is_initial_configure_sent() {
                toplevel.send_configure();
            }
        }

        let window = self.windows.iter_mut().find(|w| w.toplevel.wl_surface() == surface);
        match buffer {
            Some(BufferAssignment::NewBuffer(buffer)) => {
                if let Some(data) = buffer.data::<hw::BoxBufferData>() {
                    // A hardware buffer: nothing is copied. It stays ours (unreleased) until the window shows another.
                    match window {
                        Some(window) if !data.ahb.ptr.is_null() => {
                            if let Some(old) = window.hw.take() {
                                old.buffer.release();
                            }
                            (window.px_width, window.px_height) = (data.ahb.width, data.ahb.height);
                            window.scale = buffer_scale;
                            (window.width, window.height) = (data.ahb.width / buffer_scale, data.ahb.height / buffer_scale);
                            window.pixels = Vec::new();
                            window.hw = Some(hw::HwFrame { buffer: buffer.clone(), ahb: data.ahb.clone(), swap: data.swap });
                            window.generation += 1;
                            self.dirty = true;
                        }
                        _ => buffer.release(),
                    }
                    return;
                }
                if let (Some(window), Some((width, height, pixels))) = (window, read_shm(&buffer)) {
                    if let Some(old) = window.hw.take() {
                        old.buffer.release();
                    }
                    (window.px_width, window.px_height, window.pixels) = (width, height, pixels);
                    window.scale = buffer_scale;
                    (window.width, window.height) = (width / buffer_scale, height / buffer_scale);
                    window.generation += 1;
                    self.dirty = true;
                }
                buffer.release(); // we copied it, so the client may reuse it
            }
            Some(BufferAssignment::Removed) => {
                if let Some(window) = window {
                    (window.width, window.height, window.px_width, window.px_height) = (0, 0, 0, 0);
                    window.pixels.clear();
                    if let Some(old) = window.hw.take() {
                        old.buffer.release();
                    }
                    window.generation += 1;
                    self.dirty = true;
                }
            }
            None => {}
        }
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
        self.windows.push(Window { toplevel, width: 0, height: 0, px_width: 0, px_height: 0, scale: 1, pixels: Vec::new(), hw: None, id, generation: 0 });
        // New windows get the keyboard, like most desktops. Clicking another window moves it.
        if let Some(keyboard) = self.seat.get_keyboard() {
            keyboard.set_focus(self, Some(surface), SERIAL_COUNTER.next_serial());
        }
    }

    // Popups (menus) arrive with input support.
    fn new_popup(&mut self, _surface: PopupSurface, _positioner: PositionerState) {}
    fn grab(&mut self, _surface: PopupSurface, _seat: wl_seat::WlSeat, _serial: Serial) {}
    fn reposition_request(&mut self, _surface: PopupSurface, _positioner: PositionerState, _token: u32) {}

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
}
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
