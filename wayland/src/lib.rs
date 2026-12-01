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

const BACKGROUND: u32 = rgba(30, 34, 46);

/// One pixel in memory order R, G, B, A (little endian), which is what Android's RGBA_8888 expects.
const fn rgba(r: u8, g: u8, b: u8) -> u32 {
    u32::from_le_bytes([r, g, b, 255])
}

struct Window {
    toplevel: ToplevelSurface,
    width: usize,
    height: usize,
    pixels: Vec<u32>,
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
        };
        let output = Output::new(
            "box-0".into(),
            PhysicalProperties { size: (0, 0).into(), subpixel: Subpixel::Unknown, make: "Box".into(), model: "Android".into() },
        );
        output.create_global::<State>(&dh);
        let mode = Mode { size: (width as i32, height as i32).into(), refresh: 60_000 };
        output.change_current_state(Some(mode), Some(Transform::Normal), Some(Scale::Integer(1)), Some((0, 0).into()));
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
        let before = self.state.windows.len();
        self.state.windows.retain(|w| w.toplevel.alive());
        let changed = self.state.dirty || before != self.state.windows.len();
        self.state.dirty = false;
        if changed {
            self.draw();
        }
        let time = self.started.elapsed().as_millis() as u32;
        for callback in self.state.frame_callbacks.drain(..) {
            callback.done(time);
        }
        self.display.flush_clients()?;
        Ok(changed.then_some(self.frame.as_slice()))
    }

    pub fn window_count(&self) -> usize {
        self.state.windows.iter().filter(|w| !w.pixels.is_empty()).count()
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
// Undo the stretch so the client sees positions in its own pixels.
let (mut lx, mut ly) = (x, y);
if let (Some(index), Some((_, origin))) = (self.state.window_index_at(x, y), focus.as_ref()) {
    let (sx, sy) = self.state.scale(index);
    lx = origin.x + (x - origin.x) / sx;
    ly = origin.y + (y - origin.y) / sy;
}
let pointer = self.state.pointer.clone();
let time = self.time();
pointer.motion(&mut self.state, focus, &MotionEvent { location: (lx, ly).into(), serial: SERIAL_COUNTER.next_serial(), time });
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
        let (sx, sy) = self.state.scale(index);
        Some((x, y, (self.state.windows[index].width as f64 * sx) as usize, (self.state.windows[index].height as f64 * sy) as usize))
    }

    fn time(&self) -> u32 {
        self.started.elapsed().as_millis() as u32
    }

    /// Windows are stacked in the order they were opened, each centred (stepped so earlier ones stay visible).
    fn draw(&mut self) {
        let (sw, sh) = self.state.size;
        self.frame.fill(BACKGROUND);
        for (index, win) in self.state.windows.iter().enumerate() {
            let (x0, y0) = self.state.origin(index);
let (sx, sy) = self.state.scale(index);
if (sx, sy) != (1.0, 1.0) {
    // Nearest-neighbour stretch to the whole screen.
    for y in 0..sh {
        let source = (y * win.height / sh).min(win.height - 1) * win.width;
        let target = y * sw;
        for x in 0..sw {
            self.frame[target + x] = win.pixels[source + (x * win.width / sw).min(win.width - 1)];
        }
    }
    continue;
}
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
                let source = row * win.width + skip;
                let target = y as usize * sw + left;
                self.frame[target..target + len].copy_from_slice(&win.pixels[source..source + len]);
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
    /// Fullscreen windows smaller than the screen (fixed-size clients such as weston-flower
/// ignore the size we ask for) are stretched to fill it.
fn scale(&self, index: usize) -> (f64, f64) {
    let (sw, sh) = self.size;
    let win = &self.windows[index];
    let fullscreen = win.toplevel.current_state().states.contains(xdg_toplevel::State::Fullscreen);
    if fullscreen && win.width > 0 && win.height > 0 && (win.width < sw || win.height < sh) {
        (sw as f64 / win.width as f64, sh as f64 / win.height as f64)
    } else {
        (1.0, 1.0)
    }
}

/// Top-left corner of window `index` on the screen.
fn origin(&self, index: usize) -> (isize, isize) {
    if self.scale(index) != (1.0, 1.0) {
        return (0, 0);
    }
    let (sw, sh) = self.size;
    let win = &self.windows[index];
    let step = 0; // was: index as isize * 32
    ((sw as isize - win.width as isize) / 2 + step, (sh as isize - win.height as isize) / 2 + step)
}

/// Index of the topmost window under (x, y).
fn window_index_at(&self, x: f64, y: f64) -> Option<usize> {
    (0..self.windows.len()).rev().find(|&index| {
        let win = &self.windows[index];
        let (x0, y0) = self.origin(index);
        let (sx, sy) = self.scale(index);
        let (w, h) = (win.width as f64 * sx, win.height as f64 * sy);
        x >= x0 as f64 && y >= y0 as f64 && x < x0 as f64 + w && y < y0 as f64 + h && !win.pixels.is_empty()
    })
}

/// The topmost window under (x, y), with the window's origin (what smithay needs as the focus location).
fn window_at(&self, x: f64, y: f64) -> Option<(WlSurface, Point<f64, smithay::utils::Logical>)> {
    let index = self.window_index_at(x, y)?;
    let (x0, y0) = self.origin(index);
    Some((self.windows[index].toplevel.wl_surface().clone(), (x0 as f64, y0 as f64).into()))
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
        let (buffer, callbacks) = with_states(surface, |states| {
            let mut guard = states.cached_state.get::<SurfaceAttributes>();
            let attributes = guard.current();
            (attributes.buffer.take(), std::mem::take(&mut attributes.frame_callbacks))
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
                if let (Some(window), Some((width, height, pixels))) = (window, read_shm(&buffer)) {
                    (window.width, window.height, window.pixels) = (width, height, pixels);
                    self.dirty = true;
                }
                buffer.release(); // we copied it, so the client may reuse it
            }
            Some(BufferAssignment::Removed) => {
                if let Some(window) = window {
                    (window.width, window.height) = (0, 0);
                    window.pixels.clear();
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
    let (sw, sh) = self.size;
    toplevel.with_pending_state(|state| {
        state.states.set(xdg_toplevel::State::Activated);
        state.states.set(xdg_toplevel::State::Fullscreen); // or Maximized
        state.size = Some((sw as i32, sh as i32).into());
    });
    let surface = toplevel.wl_surface().clone();
    self.windows.push(Window { toplevel, width: 0, height: 0, pixels: Vec::new() });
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
