//! The compositor loop, independent of the platform: one thread that applies queued input, dispatches clients, and asks the `Presenter`
//! for a frame once per refresh. `platform::android` and `platform::headless` differ only in the presenter they pass.

use crate::{
    platform::{HwBuffers, InputEvent, PresenterFactory},
    Server,
};
use std::{
    path::PathBuf,
    sync::{
        atomic::{AtomicBool, AtomicU32, Ordering},
        mpsc::{channel, Receiver, Sender},
        Arc,
    },
    thread::JoinHandle,
    time::{Duration, Instant},
};

pub struct Running {
    pub stop: Arc<AtomicBool>,
    /// True once the compositor thread is drawing with the GPU (false: the slower CPU fallback).
    pub gpu: Arc<AtomicBool>,
    /// True while a client (a game) has locked the pointer: the UI should capture the mouse.
    pub locked: Arc<AtomicBool>,
    pub thread: JoinHandle<()>,
    pub input: Sender<InputEvent>,
}

impl Running {
    pub fn send(&self, event: InputEvent) {
        let _ = self.input.send(event);
    }
    /// Stops the loop and waits for the thread.
    pub fn shutdown(self) {
        self.stop.store(true, Ordering::Relaxed);
        let _ = self.thread.join();
    }
}

/// Frames per second the compositor drew over the last half-second, updated by the loop and read by the
/// on-screen counter (System Diagnostics > Graphics). Zero while the desktop is still.
pub static FPS: AtomicU32 = AtomicU32::new(0);

/// Applies queued input; returns a new refresh rate (millihertz) if the output changed.
fn apply(server: &mut Server, queue: &Receiver<InputEvent>) -> Option<i32> {
    let mut refresh = None;
    while let Ok(event) = queue.try_recv() {
        match event {
            InputEvent::Motion(x, y) => server.pointer_motion(x, y),
            InputEvent::Button(code, pressed) => server.pointer_button(code, pressed),
            InputEvent::Axis(dx, dy) => server.pointer_axis(dx, dy),
            InputEvent::Key(code, pressed) => server.key(code, pressed),
            InputEvent::Relative(dx, dy) => server.pointer_relative(dx, dy),
            InputEvent::Touch(kind, slot, x, y) => match kind {
                0 => server.touch_down(x, y, slot),
                1 => server.touch_motion(x, y, slot),
                2 => server.touch_up(slot),
                _ => server.touch_cancel(),
            },
            InputEvent::TouchFrame => server.touch_frame(),
            InputEvent::Output(w, h, mhz) => {
                server.set_output(w, h, mhz);
                refresh = Some(mhz);
            }
        }
    }
    refresh
}

/// `width` x `height` are the surface's real pixels; clients see a screen `scale` times smaller and
/// draw at that scale, so scale-aware programs come out sharp and others are enlarged by the GPU.
pub fn start(socket: PathBuf, make_presenter: PresenterFactory, width: usize, height: usize, scale: usize, fullscreen: bool) -> std::io::Result<Running> {
    // Bind before returning, so the client can connect as soon as it is launched.
    let _ = std::fs::remove_file(socket.with_file_name("box-wl.log"));
    let _ = std::fs::remove_file(crate::SHARED_LOG);
    crate::set_log(socket.with_file_name("box-wl.log"));
    let mut server = Server::with_scale(&socket, width, height, scale)?;
    server.set_fullscreen(fullscreen);
    // No marker of our own at the pointer: the desktop (KWin) draws its cursor, and Android's pointer is hidden.
    // (A red ring used to show where the compositor thought the pointer was, from when a finger left no cursor at all.)
    server.show_pointer(false);
    let stop = Arc::new(AtomicBool::new(false));
    let stopped = stop.clone();
    let gpu = Arc::new(AtomicBool::new(false));
    let gpu_flag = gpu.clone();
    let locked = Arc::new(AtomicBool::new(false));
    let locked_flag = locked.clone();
    let (input, queue) = channel();
    let thread = std::thread::spawn(move || {
        // The presenter is built here: OpenGL ES must be set up on the thread that draws with it.
        let mut presenter = make_presenter();
        gpu_flag.store(presenter.is_gpu(), Ordering::Relaxed);
        // Offer the compositor's hardware buffers to every client. With a GPU renderer they are sampled in place, but only
        // when the image extensions are there — without them a hardware frame would draw as nothing at all. Without a GPU
        // renderer the CPU locks each buffer and blits straight from the client's memory. Either way, zero copy.
        if std::env::var_os("BOXWL_NO_HW_BUFFERS").is_none() {
            match presenter.hw_buffers() {
                HwBuffers::Sampled => server.enable_hw_buffers(),
                HwBuffers::CpuBlit => {
                    crate::log("offering hardware buffers without a GPU renderer: frames are locked in place and blitted by the CPU");
                    server.enable_hw_buffers();
                }
                HwBuffers::Off(why) => {
                    if !why.is_empty() {
                        crate::log(why);
                    }
                }
            }
        }
        let (logical_w, logical_h) = server.logical_size();
        presenter.prepare((logical_w, logical_h));
        let mut frame_time = Duration::from_millis(16);
        let mut next = Instant::now();
        let mut last_turn = Instant::now();
        let mut reported = Instant::now();
        let mut stats = Instant::now();
        let mut fps_at = Instant::now();
        let mut fps_frames = 0u64;
        FPS.store(0, Ordering::Relaxed);
        while !stopped.load(Ordering::Relaxed) {
            let gap = last_turn.elapsed();
            last_turn = Instant::now();
            if gap.as_millis() > 40 && reported.elapsed().as_millis() > 200 {
                reported = Instant::now();
                crate::log(&format!("loop stalled for {}ms between turns", gap.as_millis()));
            }
            if stats.elapsed().as_secs() >= 5 {
                crate::log(&crate::metrics::report(stats.elapsed().as_secs_f64()));
                stats = Instant::now();
                server.evict_leaked();
                let fds = std::fs::read_dir("/proc/self/fd").map(|d| d.count()).unwrap_or(0);
                let rss = std::fs::read_to_string("/proc/self/statm").ok().and_then(|s| s.split_whitespace().nth(1).and_then(|p| p.parse::<u64>().ok())).unwrap_or(0) * 4 / 1024;
                crate::log(&format!("stats: {fds} open fds, {} hardware buffers, {rss} MB resident", crate::live_hw_buffers()));
            }
            if fps_at.elapsed() >= Duration::from_millis(500) {
                let secs = fps_at.elapsed().as_secs_f32();
                FPS.store((fps_frames as f32 / secs).round() as u32, Ordering::Relaxed);
                fps_frames = 0;
                fps_at = Instant::now();
            }
            if let Some(mhz) = apply(&mut server, &queue) {
                frame_time = Duration::from_micros((1_000_000_000u64 / mhz.max(1000) as u64).max(4000));
            }
            locked_flag.store(server.pointer_locked(), Ordering::Relaxed);
            let wait = next.saturating_duration_since(Instant::now()).as_millis() as i32;
            if let Err(e) = server.dispatch(wait.min(8)) {
                crate::log(&format!("dispatch failed, compositor stops: {e}"));
                break;
            }
            if Instant::now() >= next {
                next = Instant::now() + frame_time;
                if presenter.present(&mut server, (logical_w, logical_h)) {
                    fps_frames += 1;
                }
            }
        }
    });
    Ok(Running { stop, gpu, locked, thread, input })
}

