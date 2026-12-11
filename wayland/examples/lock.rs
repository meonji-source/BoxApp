//! A client locks the pointer on its window; the compositor must activate the lock when the pointer is over the window
//! and then deliver relative motion instead of moving the pointer.
use std::{
    env, fs, os::fd::AsFd, os::unix::net::UnixStream, path::PathBuf, sync::{Arc, Mutex}, time::{Duration, Instant},
};
use wayland_client::{
    delegate_noop,
    globals::{registry_queue_init, GlobalListContents},
    protocol::{wl_buffer, wl_compositor, wl_registry, wl_seat, wl_shm, wl_shm_pool, wl_surface, wl_pointer},
    Connection, Dispatch, QueueHandle,
};
use wayland_protocols::{
    wp::{
        pointer_constraints::zv1::client::{zwp_locked_pointer_v1, zwp_pointer_constraints_v1},
        relative_pointer::zv1::client::{zwp_relative_pointer_manager_v1, zwp_relative_pointer_v1},
    },
    xdg::shell::client::{xdg_surface, xdg_toplevel, xdg_wm_base},
};

#[derive(Default)]
struct Seen {
    locked: bool,
    unlocked: bool,
    relative: Vec<(f64, f64)>,
    absolute_motion: u32,
}

struct App {
    seen: Arc<Mutex<Seen>>,
    configured: bool,
}

impl Dispatch<wl_registry::WlRegistry, GlobalListContents> for App {
    fn event(_: &mut Self, _: &wl_registry::WlRegistry, _: wl_registry::Event, _: &GlobalListContents, _: &Connection, _: &QueueHandle<Self>) {}
}
impl Dispatch<xdg_wm_base::XdgWmBase, ()> for App {
    fn event(_: &mut Self, base: &xdg_wm_base::XdgWmBase, event: xdg_wm_base::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let xdg_wm_base::Event::Ping { serial } = event { base.pong(serial); }
    }
}
impl Dispatch<xdg_surface::XdgSurface, ()> for App {
    fn event(app: &mut Self, surface: &xdg_surface::XdgSurface, event: xdg_surface::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let xdg_surface::Event::Configure { serial } = event { surface.ack_configure(serial); app.configured = true; }
    }
}
impl Dispatch<xdg_toplevel::XdgToplevel, ()> for App {
    fn event(_: &mut Self, _: &xdg_toplevel::XdgToplevel, _: xdg_toplevel::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {}
}
impl Dispatch<wl_pointer::WlPointer, ()> for App {
    fn event(app: &mut Self, _: &wl_pointer::WlPointer, event: wl_pointer::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let wl_pointer::Event::Motion { .. } = event { app.seen.lock().unwrap().absolute_motion += 1; }
    }
}
impl Dispatch<zwp_locked_pointer_v1::ZwpLockedPointerV1, ()> for App {
    fn event(app: &mut Self, _: &zwp_locked_pointer_v1::ZwpLockedPointerV1, event: zwp_locked_pointer_v1::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        let mut seen = app.seen.lock().unwrap();
        match event {
            zwp_locked_pointer_v1::Event::Locked => seen.locked = true,
            zwp_locked_pointer_v1::Event::Unlocked => seen.unlocked = true,
            _ => {}
        }
    }
}
impl Dispatch<zwp_relative_pointer_v1::ZwpRelativePointerV1, ()> for App {
    fn event(app: &mut Self, _: &zwp_relative_pointer_v1::ZwpRelativePointerV1, event: zwp_relative_pointer_v1::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let zwp_relative_pointer_v1::Event::RelativeMotion { dx, dy, .. } = event { app.seen.lock().unwrap().relative.push((dx, dy)); }
    }
}
delegate_noop!(App: ignore wl_compositor::WlCompositor);
delegate_noop!(App: ignore wl_surface::WlSurface);
delegate_noop!(App: ignore wl_shm::WlShm);
delegate_noop!(App: ignore wl_shm_pool::WlShmPool);
delegate_noop!(App: ignore wl_buffer::WlBuffer);
delegate_noop!(App: ignore wl_seat::WlSeat);
delegate_noop!(App: ignore zwp_pointer_constraints_v1::ZwpPointerConstraintsV1);
delegate_noop!(App: ignore zwp_relative_pointer_manager_v1::ZwpRelativePointerManagerV1);

fn client(socket: PathBuf, seen: Arc<Mutex<Seen>>, stop: Arc<Mutex<bool>>) -> Result<(), Box<dyn std::error::Error>> {
    let conn = Connection::from_socket(UnixStream::connect(socket)?)?;
    let (globals, mut queue) = registry_queue_init::<App>(&conn)?;
    let qh = queue.handle();
    let compositor: wl_compositor::WlCompositor = globals.bind(&qh, 1..=4, ())?;
    let shm: wl_shm::WlShm = globals.bind(&qh, 1..=1, ())?;
    let wm: xdg_wm_base::XdgWmBase = globals.bind(&qh, 1..=1, ())?;
    let seat: wl_seat::WlSeat = globals.bind(&qh, 1..=5, ())?;
    let constraints: zwp_pointer_constraints_v1::ZwpPointerConstraintsV1 = globals.bind(&qh, 1..=1, ())?;
    let relative: zwp_relative_pointer_manager_v1::ZwpRelativePointerManagerV1 = globals.bind(&qh, 1..=1, ())?;
    let pointer = seat.get_pointer(&qh, ());
    let _relative_pointer = relative.get_relative_pointer(&pointer, &qh, ());
    let mut app = App { seen: seen.clone(), configured: false };

    let surface = compositor.create_surface(&qh, ());
    let xdg = wm.get_xdg_surface(&surface, &qh, ());
    let toplevel = xdg.get_toplevel(&qh, ());
    toplevel.set_title("lock test".into());
    surface.commit();
    while !app.configured { queue.blocking_dispatch(&mut app)?; }
    let (w, h) = (200i32, 150i32);
    let file = tempfile_fd(w * h * 4)?;
    let pool = shm.create_pool(file.as_fd(), w * h * 4, &qh, ());
    let buffer = pool.create_buffer(0, w, h, w * 4, wl_shm::Format::Argb8888, &qh, ());
    surface.attach(Some(&buffer), 0, 0);
    surface.commit();
    let _lock = constraints.lock_pointer(&surface, &pointer, None, zwp_pointer_constraints_v1::Lifetime::Persistent, &qh, ());
    surface.commit();
    conn.flush()?;
    while !*stop.lock().unwrap() {
        queue.dispatch_pending(&mut app)?;
        queue.flush()?;
        if let Some(guard) = queue.prepare_read() {
            let _ = guard.read();
        }
        std::thread::sleep(Duration::from_millis(5));
    }
    Ok(())
}

fn tempfile_fd(size: i32) -> std::io::Result<fs::File> {
    let path = env::temp_dir().join(format!("boxwl-lock-shm-{}", std::process::id()));
    let file = fs::OpenOptions::new().read(true).write(true).create(true).truncate(true).open(&path)?;
    file.set_len(size as u64)?;
    let _ = fs::remove_file(path);
    Ok(file)
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let dir = env::temp_dir().join(format!("boxwl-lock-{}", std::process::id()));
    fs::create_dir_all(&dir)?;
    let socket: PathBuf = dir.join("wayland-0");
    let mut server = boxwl::Server::new(&socket, 640, 480)?;
    let seen = Arc::new(Mutex::new(Seen::default()));
    let stop = Arc::new(Mutex::new(false));
    let thread = {
        let (socket, seen, stop) = (socket.clone(), seen.clone(), stop.clone());
        std::thread::spawn(move || client(socket, seen, stop).map_err(|e| e.to_string()))
    };
    let run = |server: &mut boxwl::Server, ms: u64| -> std::io::Result<()> {
        let end = Instant::now() + Duration::from_millis(ms);
        while Instant::now() < end { server.dispatch(5)?; server.present()?; }
        Ok(())
    };
    let start = Instant::now();
    while server.window_count() == 0 && start.elapsed() < Duration::from_secs(10) { run(&mut server, 50)?; }
    run(&mut server, 200)?;
    let mut failures = Vec::new();
    if server.window_count() != 1 { failures.push("no window".to_string()); }
    let rect = server.top_window_rect().unwrap_or((0, 0, 0, 0));
    let (cx, cy) = (rect.0 as f64 + 50.0, rect.1 as f64 + 50.0);
    if server.pointer_locked() { failures.push("locked before the pointer entered the window".into()); }
    server.pointer_motion(5.0, 5.0);          // outside: no lock yet
    run(&mut server, 100)?;
    if server.pointer_locked() { failures.push("locked with the pointer outside the window".into()); }
    server.pointer_motion(cx, cy);            // over the window: the lock activates
    run(&mut server, 300)?;
    if !server.pointer_locked() { failures.push("lock not active with the pointer over the window".into()); }
    if !seen.lock().unwrap().locked { failures.push("client never got the 'locked' event".into()); }
    let before = seen.lock().unwrap().absolute_motion;
    server.pointer_motion(cx + 40.0, cy + 30.0);   // ignored while locked
    server.pointer_relative(7.0, -3.0);
    server.pointer_relative(2.0, 4.0);
    run(&mut server, 300)?;
    let s = seen.lock().unwrap();
    if s.absolute_motion != before { failures.push("pointer moved while locked".into()); }
    if !s.relative.contains(&(7.0, -3.0)) || !s.relative.contains(&(2.0, 4.0)) { failures.push(format!("relative motion missing: {:?}", s.relative)); }
    drop(s);
    *stop.lock().unwrap() = true;
    let _ = thread.join();
    fs::remove_dir_all(&dir)?;
    if failures.is_empty() { println!("pointer lock: ok"); Ok(()) } else { for f in &failures { eprintln!("FAIL: {f}"); } std::process::exit(1) }
}
