//! Starts weston-eventdemo (it prints every input event it receives) against the compositor, injects
//! pointer and keyboard input, and checks that the client saw it.
use std::{env, fs, io::Read, path::PathBuf, process::{Command, Stdio}, time::{Duration, Instant}};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let dir = env::temp_dir().join(format!("boxwl-input-{}", std::process::id()));
    fs::create_dir_all(&dir)?;
    let socket: PathBuf = dir.join("wayland-0");
    let mut server = boxwl::Server::new(&socket, 640, 480)?;
    let mut client = Command::new("stdbuf")
        .args(["-oL", "-eL", "weston-eventdemo"])
        .env("WAYLAND_DISPLAY", &socket)
        .env("XDG_RUNTIME_DIR", &dir)
        .stdout(Stdio::piped())
        .stderr(Stdio::inherit())
        .spawn()?;
    let mut out = client.stdout.take().unwrap();
    // Read the client's output without blocking the compositor loop.
    let reader = std::thread::spawn(move || { let mut s = String::new(); let _ = out.read_to_string(&mut s); s });

    let run = |server: &mut boxwl::Server, ms: u64| -> std::io::Result<()> {
        let end = Instant::now() + Duration::from_millis(ms);
        while Instant::now() < end {
            server.dispatch(5)?;
            server.present()?;
        }
        Ok(())
    };
    let start = Instant::now();
    while server.window_count() == 0 && start.elapsed() < Duration::from_secs(20) { run(&mut server, 50)?; }
    run(&mut server, 300)?;
    if server.window_count() != 1 { eprintln!("no window"); std::process::exit(1); }

    let rect = server.top_window_rect().ok_or("no window rectangle")?;
    server.pointer_motion(320.0, 240.0);     // inside the centred window
    run(&mut server, 100)?;
    server.pointer_motion(330.0, 245.0);
    run(&mut server, 100)?;
    server.pointer_button(0x110, true);      // BTN_LEFT
    server.pointer_button(0x110, false);
    server.pointer_axis(0.0, 15.0);
    run(&mut server, 100)?;
    server.key(30, true);                    // KEY_A
    server.key(30, false);
    server.key(42, true);                    // KEY_LEFTSHIFT
    server.key(30, true);
    server.key(30, false);
    server.key(42, false);
    run(&mut server, 300)?;
    server.pointer_motion(5.0, 5.0);         // outside every window: leave
    run(&mut server, 200)?;

    client.kill()?;
    client.wait()?;
    let log = reader.join().unwrap();
    fs::remove_dir_all(&dir)?;
    print!("{log}");
    // The second motion was at screen (330, 245); the client must see it relative to its own window.
    let want_motion = format!("x: {:.6}, y: {:.6}", 330.0 - rect.0 as f64, 245.0 - rect.1 as f64);
    let checks = [
        ("pointer position relative to the window", log.contains(&want_motion)),
        ("left button pressed", log.contains("button: 272, state: pressed")),
        ("left button released", log.contains("button: 272, state: released")),
        ("scroll", log.contains("axis: vertical, value: 15.000000")),
        ("key a pressed", log.contains("key: 30, unicode: 97, state: pressed")),
        ("shift+a gives A with Shift set", log.contains("key: 30, unicode: 65, state: pressed, modifiers: 0x1")),
    ];
    let mut failed = false;
    for (name, ok) in checks {
        println!("{} {name}", if ok { "PASS" } else { "FAIL" });
        failed |= !ok;
    }
    if failed { std::process::exit(1); }
    Ok(())
}
