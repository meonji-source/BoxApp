//! Opens a GTK window with a menu bar, clicks the menu and saves the picture, to check popups are drawn.
//! Usage: popup OUTPUT.ppm CLICK_X_IN_WINDOW CLICK_Y_IN_WINDOW CLIENT [ARGS...]
use std::{env, fs, io::Write, path::PathBuf, process::Command, time::{Duration, Instant}};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = env::args().skip(1);
    let out = PathBuf::from(args.next().ok_or("output")?);
    let (cx, cy): (f64, f64) = (args.next().ok_or("x")?.parse()?, args.next().ok_or("y")?.parse()?);
    let program = args.next().ok_or("client")?;
    let dir = env::temp_dir().join(format!("boxwl-popup-{}", std::process::id()));
    fs::create_dir_all(&dir)?;
    let socket = dir.join("wayland-0");
    let (width, height) = (800, 600);
    let mut server = boxwl::Server::new(&socket, width, height)?;
    let mut client = Command::new(program).args(args).env("WAYLAND_DISPLAY", &socket).env("XDG_RUNTIME_DIR", &dir).spawn()?;
    let last = std::cell::RefCell::new(Vec::new());
    let run = |server: &mut boxwl::Server, ms: u64| -> std::io::Result<()> {
        let end = Instant::now() + Duration::from_millis(ms);
        while Instant::now() < end {
            server.dispatch(5)?;
            if let Some(f) = server.present()? {
                *last.borrow_mut() = f.to_vec();
            }
        }
        Ok(())
    };
    let start = Instant::now();
    while server.window_count() == 0 && start.elapsed() < Duration::from_secs(20) { run(&mut server, 50)?; }
    run(&mut server, 1500)?;
    let rect = server.top_window_rect().ok_or("no window")?;
    let before = server.scene().len();
    server.pointer_motion(rect.0 as f64 + cx, rect.1 as f64 + cy);
    // BOXWL_TAP: like a finger, the button follows the motion at once (no hover first).
    if env::var_os("BOXWL_TAP").is_none() { run(&mut server, 200)?; }
    server.pointer_button(0x110, true);
    run(&mut server, 100)?;
    server.pointer_button(0x110, false);
    run(&mut server, 1000)?;
    let after = server.scene().len();
    println!("window {rect:?}, surfaces before click {before}, after {after}");
    let frame = last.borrow().clone();
    client.kill()?;
    client.wait()?;
    let mut file = fs::File::create(&out)?;
    write!(file, "P6\n{width} {height}\n255\n")?;
    for p in &frame { file.write_all(&[(p & 255) as u8, (p >> 8 & 255) as u8, (p >> 16 & 255) as u8])?; }
    fs::remove_dir_all(&dir)?;
    if after <= before { eprintln!("FAIL: no popup surface appeared"); std::process::exit(1); }
    Ok(())
}
