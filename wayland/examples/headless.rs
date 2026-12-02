//! Runs the compositor without a screen, starts one client against it and saves what would be shown.
//! Usage: headless OUTPUT.ppm CLIENT [ARGS...]
use std::{env, fs, io::Write, path::PathBuf, process::Command, time::{Duration, Instant}};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = env::args().skip(1);
    let out = PathBuf::from(args.next().ok_or("missing output file")?);
    let program = args.next().ok_or("missing client program")?;
    let dir = env::temp_dir().join(format!("boxwl-{}", std::process::id()));
    fs::create_dir_all(&dir)?;
    let socket = dir.join("wayland-0");
    let (width, height) = (640, 480);
    let mut server = boxwl::Server::new(&socket, width, height)?;
    server.set_fullscreen(env::var_os("BOXWL_FULLSCREEN").is_some());
    let mut client = Command::new(program).args(args).env("WAYLAND_DISPLAY", &socket).env("XDG_RUNTIME_DIR", &dir).spawn()?;

    let start = Instant::now();
    let (mut last, mut frames, mut next) = (Vec::new(), 0u32, Instant::now());
    // Run for at least 2 s, and until the window has appeared (slow machines can take several seconds).
    while start.elapsed() < Duration::from_secs(2) || (server.window_count() == 0 && start.elapsed() < Duration::from_secs(20)) {
        server.dispatch(4)?;
        if Instant::now() >= next {
            next += Duration::from_millis(16);
            if let Some(frame) = server.present()? {
                last = frame.to_vec();
                frames += 1;
            }
        }
    }
    let windows = server.window_count();
    let still_running = client.try_wait()?.is_none();
    client.kill()?;
    client.wait()?;
    // After the client is gone its window must disappear.
    // (Up to 6 s: a client run through `docker` keeps going briefly after its launcher is killed.)
    let gone = Instant::now();
    while gone.elapsed() < Duration::from_millis(300) || (server.window_count() > 0 && gone.elapsed() < Duration::from_secs(6)) {
        server.dispatch(10)?;
        server.present()?;
    }
    let left = server.window_count();

    let mut file = fs::File::create(out)?;
    write!(file, "P6 {width} {height} 255\n")?;
    for pixel in &last {
        file.write_all(&pixel.to_le_bytes()[..3])?;
    }
    fs::remove_dir_all(&dir)?;
    println!("frames={frames} windows={windows} client_running={still_running} windows_after_exit={left}");
    let skip_exit_check = env::var_os("BOXWL_SKIP_EXIT_CHECK").is_some();
    if frames < 2 || windows != 1 || !still_running || (left != 0 && !skip_exit_check) {
        std::process::exit(1);
    }
    Ok(())
}
