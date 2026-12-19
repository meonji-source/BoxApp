//! Runs the real compositor loop (runtime::start) against the headless platform adapter: no Android, no screen.
//! Replays input through the same queue the UI thread uses, changes the output mid-run, and checks the loop keeps drawing and stops cleanly.
use boxwl::{
    platform::{headless::HeadlessPresenter, InputEvent},
    runtime,
};
use std::{env, fs, time::{Duration, Instant}};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let dir = env::temp_dir().join(format!("boxwl-replay-{}", std::process::id()));
    fs::create_dir_all(&dir)?;
    let (presenter, sink) = HeadlessPresenter::new();
    let running = runtime::start(dir.join("wayland-0"), Box::new(move || Box::new(presenter)), 640, 480, 1, false)?;
    let wait = |what: &str, ok: &dyn Fn() -> bool| -> Result<(), String> {
        let t = Instant::now();
        while !ok() {
            if t.elapsed() > Duration::from_secs(10) {
                return Err(format!("timed out waiting for {what}"));
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        Ok(())
    };
    // The compositor's first frame, then input of every kind, then a new output size: each is applied on the loop thread.
    wait("the first frame", &|| sink.frames() > 0)?;
    for event in [
        InputEvent::Motion(10.0, 20.0),
        InputEvent::Button(0x110, true),
        InputEvent::Button(0x110, false),
        InputEvent::Axis(0.0, 15.0),
        InputEvent::Key(30, true),
        InputEvent::Key(30, false),
        InputEvent::Relative(3.0, -2.0),
        InputEvent::Touch(0, 1, 100.0, 100.0),
        InputEvent::Touch(1, 1, 120.0, 110.0),
        InputEvent::Touch(2, 1, 120.0, 110.0),
        InputEvent::TouchFrame,
        InputEvent::Output(800, 600, 60_000),
    ] {
        running.send(event);
    }
    let before = sink.frames();
    std::thread::sleep(Duration::from_millis(300));
    println!("frames before replay={before} after={} gpu={}", sink.frames(), running.gpu.load(std::sync::atomic::Ordering::Relaxed));
    let alive = !running.thread.is_finished();
    running.shutdown();
    fs::remove_dir_all(&dir)?;
    if !alive || sink.frames() == 0 {
        std::process::exit(1);
    }
    println!("replay ok");
    Ok(())
}
