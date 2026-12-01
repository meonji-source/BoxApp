//! Box's Wayland compositor. Step 1: software (wl_shm) clients only, no input.
//! This file has no Android code, so it can be run and tested on any Linux machine.

use smithay::{
    delegate_compositor, delegate_output, delegate_seat, delegate_shm, delegate_xdg_shell,
    input::{SeatHandler, SeatState},
    output::{Mode, Output, PhysicalProperties, Scale, Subpixel},
    reexports::{
        wayland_protocols::xdg::shell::server::xdg_toplevel,
        wayland_server::{
            backend::{ClientData, ClientId, DisconnectReason},
            protocol::{wl_buffer, wl_callback, wl_seat, wl_shm, wl_surface::WlSurface},
            Client, Display, ListeningSocket,
        },
    },
    utils::{Serial, Transform},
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
    seat: SeatState<State>,
    windows: Vec<Window>,
    frame_callbacks: Vec<wl_callback::WlCallback>,
    size: (usize, usize),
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
        let state = State {
            compositor: CompositorState::new::<State>(&dh),
            xdg: XdgShellState::new::<State>(&dh),
            shm: ShmState::new::<State>(&dh, vec![]),
            seat: SeatState::new(),
            windows: Vec::new(),
            frame_callbacks: Vec::new(),
            size: (width, height),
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

    /// Windows are stacked in the order they were opened, each centred (stepped so earlier ones stay visible).
    fn draw(&mut self) {
        let (sw, sh) = self.state.size;
        self.frame.fill(BACKGROUND);
        for (index, win) in self.state.windows.iter().enumerate() {
            let step = index as isize * 32;
            let x0 = (sw as isize - win.width as isize) / 2 + step;
            let y0 = (sh as isize - win.height as isize) / 2 + step;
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
        toplevel.with_pending_state(|state| {
            state.states.set(xdg_toplevel::State::Activated);
        });
        self.windows.push(Window { toplevel, width: 0, height: 0, pixels: Vec::new() });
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
        &mut self.seat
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
