//! Runs a small Wayland client against the compositor that asks for relative pointer motion and a pointer
//! lock, injects mouse input the way the Android app does, and checks what the client received.
use std::{
    env, fs,
    os::{fd::AsFd, fd::AsRawFd, unix::net::UnixStream},
    path::PathBuf,
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc, Mutex,
    },
    time::{Duration, Instant},
};
use wayland_client::{
    delegate_noop,
    globals::{registry_queue_init, GlobalListContents},
    protocol::{wl_buffer, wl_compositor, wl_pointer, wl_registry, wl_seat, wl_shm, wl_shm_pool, wl_surface},
    Connection, Dispatch, QueueHandle, WEnum,
};
use wayland_protocols::{
    wp::{
        pointer_constraints::zv1::client::{
            zwp_locked_pointer_v1::{self, ZwpLockedPointerV1},
            zwp_pointer_constraints_v1::{Lifetime, ZwpPointerConstraintsV1},
        },
        relative_pointer::zv1::client::{
            zwp_relative_pointer_manager_v1::ZwpRelativePointerManagerV1,
            zwp_relative_pointer_v1::{self, ZwpRelativePointerV1},
        },
    },
    xdg::shell::client::{xdg_surface, xdg_toplevel, xdg_wm_base},
};

type Log = Arc<Mutex<Vec<String>>>;

struct Client {
    log: Log,
    surface: wl_surface::WlSurface,
    buffer: wl_buffer::WlBuffer,
    seat: wl_seat::WlSeat,
    relative_manager: ZwpRelativePointerManagerV1,
    relative: Option<ZwpRelativePointerV1>,
    pointer: Option<wl_pointer::WlPointer>,
    lock: Option<ZwpLockedPointerV1>,
    qh: QueueHandle<Client>,
}

impl Dispatch<wl_registry::WlRegistry, GlobalListContents> for Client {
    fn event(_: &mut Self, _: &wl_registry::WlRegistry, _: wl_registry::Event, _: &GlobalListContents, _: &Connection, _: &QueueHandle<Self>) {}
}
impl Dispatch<xdg_wm_base::XdgWmBase, ()> for Client {
    fn event(_: &mut Self, base: &xdg_wm_base::XdgWmBase, event: xdg_wm_base::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let xdg_wm_base::Event::Ping { serial } = event {
            base.pong(serial);
        }
    }
}
impl Dispatch<xdg_surface::XdgSurface, ()> for Client {
    fn event(state: &mut Self, xdg: &xdg_surface::XdgSurface, event: xdg_surface::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let xdg_surface::Event::Configure { serial } = event {
            xdg.ack_configure(serial);
            state.surface.attach(Some(&state.buffer), 0, 0);
            state.surface.commit();
        }
    }
}
impl Dispatch<wl_seat::WlSeat, ()> for Client {
    fn event(state: &mut Self, seat: &wl_seat::WlSeat, event: wl_seat::Event, _: &(), _: &Connection, qh: &QueueHandle<Self>) {
        if let wl_seat::Event::Capabilities { capabilities: WEnum::Value(caps) } = event {
            if caps.contains(wl_seat::Capability::Pointer) && state.pointer.is_none() {
                let pointer = seat.get_pointer(qh, ());
                state.relative = Some(state.relative_manager.get_relative_pointer(&pointer, qh, ()));
                state.pointer = Some(pointer);
            }
        }
    }
}
impl Dispatch<wl_pointer::WlPointer, ()> for Client {
    fn event(state: &mut Self, _: &wl_pointer::WlPointer, event: wl_pointer::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        let line = match event {
            wl_pointer::Event::Enter { surface_x, surface_y, .. } => format!("enter {surface_x:.1} {surface_y:.1}"),
            wl_pointer::Event::Motion { surface_x, surface_y, .. } => format!("motion {surface_x:.1} {surface_y:.1}"),
            _ => return,
        };
        state.log.lock().unwrap().push(line);
    }
}
impl Dispatch<ZwpRelativePointerV1, ()> for Client {
    fn event(state: &mut Self, _: &ZwpRelativePointerV1, event: zwp_relative_pointer_v1::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let zwp_relative_pointer_v1::Event::RelativeMotion { dx, dy, .. } = event {
            state.log.lock().unwrap().push(format!("relative {dx:.1} {dy:.1}"));
        }
    }
}
impl Dispatch<ZwpLockedPointerV1, ()> for Client {
    fn event(state: &mut Self, _: &ZwpLockedPointerV1, event: zwp_locked_pointer_v1::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        let line = match event {
            zwp_locked_pointer_v1::Event::Locked => "locked",
            zwp_locked_pointer_v1::Event::Unlocked => "unlocked",
            _ => return,
        };
        state.log.lock().unwrap().push(line.into());
    }
}
delegate_noop!(Client: wl_compositor::WlCompositor);
delegate_noop!(Client: ignore wl_shm::WlShm);
delegate_noop!(Client: wl_shm_pool::WlShmPool);
delegate_noop!(Client: ignore wl_buffer::WlBuffer);
delegate_noop!(Client: ignore wl_surface::WlSurface);
delegate_noop!(Client: ignore xdg_toplevel::XdgToplevel);
delegate_noop!(Client: ZwpRelativePointerManagerV1);
delegate_noop!(Client: ZwpPointerConstraintsV1);

fn client(socket: PathBuf, dir: PathBuf, log: Log, want_lock: Arc<AtomicBool>, drop_lock: Arc<AtomicBool>, quit: Arc<AtomicBool>) -> Result<(), Box<dyn std::error::Error>> {
    let conn = Connection::from_socket(UnixStream::connect(socket)?)?;
    let (globals, mut queue) = registry_queue_init::<Client>(&conn)?;
    let qh = queue.handle();
    let compositor: wl_compositor::WlCompositor = globals.bind(&qh, 1..=4, ())?;
    let shm: wl_shm::WlShm = globals.bind(&qh, 1..=1, ())?;
    let wm: xdg_wm_base::XdgWmBase = globals.bind(&qh, 1..=1, ())?;
    let seat: wl_seat::WlSeat = globals.bind(&qh, 1..=5, ())?;
    let relative_manager: ZwpRelativePointerManagerV1 = globals.bind(&qh, 1..=1, ())?;
    let constraints: ZwpPointerConstraintsV1 = globals.bind(&qh, 1..=1, ())?;

    // A 200x150 black window backed by a file.
    let (w, h) = (200, 150);
    let file = fs::OpenOptions::new().read(true).write(true).create(true).truncate(true).open(dir.join("shm"))?;
    file.set_len((w * h * 4) as u64)?;
    let pool = shm.create_pool(file.as_fd(), w * h * 4, &qh, ());
    let buffer = pool.create_buffer(0, w, h, w * 4, wl_shm::Format::Xrgb8888, &qh, ());
    let surface = compositor.create_surface(&qh, ());
    let xdg = wm.get_xdg_surface(&surface, &qh, ());
    let _toplevel = xdg.get_toplevel(&qh, ());
    surface.commit();

    let mut state = Client { log, surface: surface.clone(), buffer, seat, relative_manager, relative: None, pointer: None, lock: None, qh: qh.clone() };
    while !quit.load(Ordering::Relaxed) {
        queue.dispatch_pending(&mut state)?;
        if want_lock.swap(false, Ordering::Relaxed) {
            if let Some(pointer) = &state.pointer {
                state.lock = Some(constraints.lock_pointer(&surface, pointer, None, Lifetime::Persistent, &state.qh, ()));
            }
        }
        if drop_lock.swap(false, Ordering::Relaxed) {
            if let Some(lock) = state.lock.take() {
                lock.destroy();
            }
        }
        queue.flush()?;
        if let Some(guard) = queue.prepare_read() {
            let mut fd = libc_pollfd(guard.connection_fd().as_raw_fd());
            // SAFETY: one valid pollfd for the duration of the call.
            let ready = unsafe { poll(&mut fd, 1, 10) };
            if ready > 0 {
                match guard.read() {
                    Err(wayland_client::backend::WaylandError::Io(e)) if e.kind() == std::io::ErrorKind::WouldBlock => {}
                    other => {
                        other?;
                    }
                }
            }
        }
    }
    let _ = &state.seat;
    Ok(())
}

#[repr(C)]
struct PollFd {
    fd: i32,
    events: i16,
    revents: i16,
}
fn libc_pollfd(fd: i32) -> PollFd {
    PollFd { fd, events: 1, revents: 0 } // POLLIN
}
extern "C" {
    fn poll(fds: *mut PollFd, n: u64, timeout: i32) -> i32;
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let dir = env::temp_dir().join(format!("boxwl-relative-{}", std::process::id()));
    fs::create_dir_all(&dir)?;
    let socket: PathBuf = dir.join("wayland-0");
    let mut server = boxwl::Server::new(&socket, 640, 480)?;
    let log: Log = Arc::default();
    let (want_lock, drop_lock, quit) = (Arc::new(AtomicBool::new(false)), Arc::new(AtomicBool::new(false)), Arc::new(AtomicBool::new(false)));
    let thread = {
        let (socket, dir, log) = (socket.clone(), dir.clone(), log.clone());
        let (a, b, c) = (want_lock.clone(), drop_lock.clone(), quit.clone());
        std::thread::spawn(move || client(socket, dir, log, a, b, c).map_err(|e| e.to_string()))
    };
    let run = |server: &mut boxwl::Server, ms: u64| -> std::io::Result<()> {
        let end = Instant::now() + Duration::from_millis(ms);
        while Instant::now() < end {
            server.dispatch(5)?;
            server.present()?;
        }
        Ok(())
    };
    let start = Instant::now();
    while server.window_count() == 0 && start.elapsed() < Duration::from_secs(10) {
        run(&mut server, 50)?;
    }
    run(&mut server, 200)?;
    if server.window_count() != 1 {
        eprintln!("no window");
        std::process::exit(1);
    }
    let count = |prefix: &str| log.lock().unwrap().iter().filter(|l| l.starts_with(prefix)).count();
    let last = |prefix: &str| log.lock().unwrap().iter().rev().find(|l| l.starts_with(prefix)).cloned().unwrap_or_default();
    let mut failures = Vec::new();
    let mut check = |name: &str, ok: bool| {
        println!("{} {name}", if ok { "ok  " } else { "FAIL" });
        if !ok {
            failures.push(name.to_string());
        }
    };

    // 1. Absolute motion, as before: motion events, and no relative events (they would make a nested wlroots move twice).
    server.pointer_motion(320.0, 240.0);
    run(&mut server, 100)?;
    server.pointer_motion(330.0, 245.0);
    run(&mut server, 100)?;
    check("absolute: pointer entered and moved", count("enter") == 1 && count("motion") == 1);
    check("absolute: no relative events", count("relative") == 0);

    // 2. A captured mouse: relative events only, and the cursor still moves.
    server.set_captured(true);
    let (motions, before) = (count("motion"), server.pointer_position());
    server.pointer_relative(10.0, 5.0);
    run(&mut server, 100)?;
    check("captured: relative event received", last("relative") == "relative 10.0 5.0");
    check("captured: no absolute motion event", count("motion") == motions);
    check("captured: cursor moved", server.pointer_position() == (before.0 + 10.0, before.1 + 5.0));

    // 3. A pointer lock: relative events keep coming, the cursor stays.
    want_lock.store(true, Ordering::Relaxed);
    run(&mut server, 200)?;
    check("lock: client was told it is locked", count("locked") == 1);
    let locked_at = server.pointer_position();
    server.pointer_relative(3.0, 4.0);
    run(&mut server, 100)?;
    check("lock: relative event received", last("relative") == "relative 3.0 4.0");
    check("lock: cursor stayed", server.pointer_position() == locked_at);

    // 4. Absolute motion while locked (no capture, e.g. a mouse the system did not capture) becomes relative motion.
    server.set_captured(false);
    server.pointer_motion(400.0, 300.0);
    server.pointer_motion(405.0, 303.0);
    run(&mut server, 100)?;
    check("lock: absolute motion turned into relative", last("relative") == "relative 5.0 3.0");
    check("lock: cursor stayed (absolute input)", server.pointer_position() == locked_at);

    // 5. Releasing the lock gives the cursor back.
    drop_lock.store(true, Ordering::Relaxed);
    run(&mut server, 200)?;
    server.set_captured(true);
    server.pointer_relative(2.0, 2.0);
    run(&mut server, 100)?;
    check("unlocked: cursor moves again", server.pointer_position() == (locked_at.0 + 2.0, locked_at.1 + 2.0));

    quit.store(true, Ordering::Relaxed);
    let result = thread.join().map_err(|_| "client thread panicked")?;
    fs::remove_dir_all(&dir)?;
    if let Err(e) = result {
        eprintln!("client error: {e}");
        std::process::exit(1);
    }
    println!("client log: {:?}", log.lock().unwrap());
    if !failures.is_empty() {
        eprintln!("failed: {}", failures.join(", "));
        std::process::exit(1);
    }
    println!("pointer lock and relative motion work");
    Ok(())
}
