//! Drags a GTK window by its title bar and checks that it moved.
use std::{env, fs, process::Command, time::{Duration, Instant}};
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let dir = env::temp_dir().join(format!("boxwl-drag-{}", std::process::id()));
    fs::create_dir_all(&dir)?;
    let socket = dir.join("wayland-0");
    let mut server = boxwl::Server::new(&socket, 800, 600)?;
    let mut client = Command::new("gtk3-demo").args(["--run", "combobox"]).env("WAYLAND_DISPLAY", &socket).env("XDG_RUNTIME_DIR", &dir).spawn()?;
    let run = |server: &mut boxwl::Server, ms: u64| -> std::io::Result<()> {
        let end = Instant::now() + Duration::from_millis(ms);
        while Instant::now() < end { server.dispatch(5)?; server.present()?; }
        Ok(())
    };
    let start = Instant::now();
    while server.window_count() == 0 && start.elapsed() < Duration::from_secs(20) { run(&mut server, 50)?; }
    run(&mut server, 1500)?;
    let before = server.top_window_rect().ok_or("no window")?;
    // The title bar is about 30 px below the top of the window (the shadow is above it).
    let (x, y) = (before.0 as f64 + 200.0, before.1 as f64 + 40.0);
    server.pointer_motion(x, y);
    run(&mut server, 200)?;
    server.pointer_button(0x110, true);
    for i in 1..=10 { server.pointer_motion(x - 10.0 * i as f64, y + 5.0 * i as f64); run(&mut server, 30)?; }
    server.pointer_button(0x110, false);
    run(&mut server, 300)?;
    let after = server.top_window_rect().ok_or("no window")?;
    client.kill()?; client.wait()?;
    println!("before {before:?} after {after:?}");
    if after.0 != before.0 - 100 || after.1 != before.1 + 50 { eprintln!("FAIL: window did not follow the drag"); std::process::exit(1); }
    println!("PASS");
    Ok(())
}
