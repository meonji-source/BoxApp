//! JNI glue: runs the compositor on its own thread and copies each new frame to an Android Surface.

use crate::{gl::Gl, Server, BACKGROUND_RGB};
use jni::{
    objects::{JClass, JObject, JString},
    sys::{jboolean, jint, jlong},
    JNIEnv,
};
use std::{
    ffi::c_void,
    path::PathBuf,
    sync::{
        atomic::{AtomicBool, AtomicU32, Ordering},
        mpsc::{channel, Receiver, Sender},
        Arc,
    },
    thread::JoinHandle,
    time::{Duration, Instant},
};

#[repr(C)]
struct NativeBuffer {
    width: i32,
    height: i32,
    stride: i32,
    format: i32,
    bits: *mut c_void,
    reserved: [u32; 6],
}

const RGBA_8888: i32 = 1;

#[link(name = "android")]
extern "C" {
    fn ANativeWindow_fromSurface(env: *mut c_void, surface: *mut c_void) -> *mut c_void;
    fn ANativeWindow_release(window: *mut c_void);
    fn ANativeWindow_setBuffersGeometry(window: *mut c_void, width: i32, height: i32, format: i32) -> i32;
    fn ANativeWindow_lock(window: *mut c_void, out: *mut NativeBuffer, dirty: *mut c_void) -> i32;
    fn ANativeWindow_unlockAndPost(window: *mut c_void) -> i32;
}

/// Owns one reference to an ANativeWindow.
struct Window(*mut c_void);
// SAFETY: the window is only used by the compositor thread, and ANativeWindow is reference counted.
unsafe impl Send for Window {}
impl Drop for Window {
    fn drop(&mut self) {
        // SAFETY: we hold the reference taken by ANativeWindow_fromSurface.
        unsafe { ANativeWindow_release(self.0) }
    }
}

impl Window {
    fn show(&self, frame: &[u32], width: usize, height: usize) {
        let mut buffer = NativeBuffer { width: 0, height: 0, stride: 0, format: 0, bits: std::ptr::null_mut(), reserved: [0; 6] };
        // SAFETY: on success `bits` points to `height` rows of `stride` pixels until unlockAndPost,
        // and the copy is clipped to the buffer's own size.
        unsafe {
            if ANativeWindow_lock(self.0, &mut buffer, std::ptr::null_mut()) != 0 {
                return;
            }
            let columns = width.min(buffer.width.max(0) as usize);
            for row in 0..height.min(buffer.height.max(0) as usize) {
                let target = (buffer.bits as *mut u32).add(row * buffer.stride as usize);
                std::ptr::copy_nonoverlapping(frame[row * width..].as_ptr(), target, columns);
            }
            ANativeWindow_unlockAndPost(self.0);
        }
    }
}

/// Input from the UI thread, applied on the compositor thread.
enum Input {
    Motion(f64, f64),
    Button(u32, bool),
    Axis(f64, f64),
    Key(u32, bool),
    Relative(f64, f64),
    /// A touch point: kind 0 = down, 1 = motion, 2 = up, 3 = cancel; the slot is Android's pointer id, kept until the point lifts.
    Touch(u32, u32, f64, f64),
    /// Ends the current batch of touch events (sent once per screen frame, after every point that moved in it).
    TouchFrame,
    /// New resolution (real pixels) and refresh rate (millihertz).
    Output(usize, usize, i32),
}

struct Running {
    stop: Arc<AtomicBool>,
    /// True once the compositor thread is drawing with OpenGL ES (false: the slower CPU fallback).
    gpu: Arc<AtomicBool>,
    /// True while a client (a game) has locked the pointer: the UI should capture the mouse.
    locked: Arc<AtomicBool>,
    thread: JoinHandle<()>,
    input: Sender<Input>,
}

/// Frames per second the compositor drew over the last half-second, updated by the loop and read by the
/// on-screen counter (System Diagnostics > Graphics). Zero while the desktop is still.
static FPS: AtomicU32 = AtomicU32::new(0);

/// Applies queued input; returns a new refresh rate (millihertz) if the output changed.
fn apply(server: &mut Server, queue: &Receiver<Input>) -> Option<i32> {
    let mut refresh = None;
    while let Ok(event) = queue.try_recv() {
        match event {
            Input::Motion(x, y) => server.pointer_motion(x, y),
            Input::Button(code, pressed) => server.pointer_button(code, pressed),
            Input::Axis(dx, dy) => server.pointer_axis(dx, dy),
            Input::Key(code, pressed) => server.key(code, pressed),
            Input::Relative(dx, dy) => server.pointer_relative(dx, dy),
            Input::Touch(kind, slot, x, y) => match kind {
                0 => server.touch_down(x, y, slot),
                1 => server.touch_motion(x, y, slot),
                2 => server.touch_up(slot),
                _ => server.touch_cancel(),
            },
            Input::TouchFrame => server.touch_frame(),
            Input::Output(w, h, mhz) => {
                server.set_output(w, h, mhz);
                refresh = Some(mhz);
            }
        }
    }
    refresh
}

/// `width` x `height` are the surface's real pixels; clients see a screen `scale` times smaller and
/// draw at that scale, so scale-aware programs come out sharp and others are enlarged by the GPU.
fn start(socket: PathBuf, window: Window, width: usize, height: usize, scale: usize, fullscreen: bool) -> std::io::Result<Running> {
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
        // OpenGL ES must be set up on the thread that draws with it. If that fails, draw on the CPU at the
        // smaller logical size (the old way) and let the system enlarge it.
        let mut gl = Gl::new(window.0).ok();
        gpu_flag.store(gl.is_some(), Ordering::Relaxed);
        // Offer the compositor's hardware buffers to every client. With a GPU renderer they are sampled in place, but only
        // when the image extensions are there — without them a hardware frame would draw as nothing at all. Without a GPU
        // renderer the CPU locks each buffer and blits straight from the client's memory. Either way, zero copy.
        if std::env::var_os("BOXWL_NO_HW_BUFFERS").is_none() {
            match gl.as_ref() {
                Some(g) if g.has_hw_buffers() => server.enable_hw_buffers(),
                Some(_) => crate::log("the GPU renderer lacks the buffer image extensions; clients draw into shared memory instead"),
                None => {
                    crate::log("offering hardware buffers without a GPU renderer: frames are locked in place and blitted by the CPU");
                    server.enable_hw_buffers();
                }
            }
        }
        let (logical_w, logical_h) = server.logical_size();
        if gl.is_none() {
            // SAFETY: valid window; the system scales buffers of this size up to the surface.
            unsafe { ANativeWindow_setBuffersGeometry(window.0, logical_w as i32, logical_h as i32, RGBA_8888) };
        }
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
                match &mut gl {
                    Some(gl) => {
                        if let Ok(true) = server.tick() {
                            gl.draw(server.logical_size(), BACKGROUND_RGB, &server.scene());
                            fps_frames += 1;
                        }
                    }
                    None => match server.present() {
                        Ok(Some(frame)) => {
                            window.show(frame, logical_w, logical_h);
                            fps_frames += 1;
                        }
                        Ok(None) => {}
                        // A client that went away mid-write must not stop the compositor.
                        Err(_) => {}
                    },
                }
            }
        }
    });
    Ok(Running { stop, gpu, locked, thread, input })
}

#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeStart<'local>(
    mut env: JNIEnv<'local>,
    _class: JClass<'local>,
    surface: JObject<'local>,
    socket: JString<'local>,
    xkb_root: JString<'local>,
    width: jint,
    height: jint,
    scale: jint,
    fullscreen: jboolean,
) -> jlong {
    let result = (|| -> Result<Running, String> {
        let socket: String = env.get_string(&socket).map_err(|e| e.to_string())?.into();
        let xkb_root: String = env.get_string(&xkb_root).map_err(|e| e.to_string())?.into();
        // The compositor compiles keymaps itself, from the layout files inside the installed system.
        std::env::set_var("XKB_CONFIG_ROOT", xkb_root);
        if width <= 0 || height <= 0 {
            return Err("the surface has no size".into());
        }
        // SAFETY: `env` and `surface` are the live JNI arguments of this call.
        let window = unsafe { ANativeWindow_fromSurface(env.get_raw().cast(), surface.as_raw().cast()) };
        if window.is_null() {
            return Err("no native window".into());
        }
        start(PathBuf::from(socket), Window(window), width as usize, height as usize, scale.max(1) as usize, fullscreen != 0).map_err(|e| e.to_string())
    })();
    match result {
        Ok(running) => Box::into_raw(Box::new(running)) as jlong,
        Err(message) => {
            let _ = env.throw_new("java/io/IOException", message);
            0
        }
    }
}

/// The frames-per-second rate the compositor drew over the last half-second, for the on-screen counter.
#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeFps<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, _handle: jlong) -> jint {
    FPS.load(Ordering::Relaxed) as jint
}

#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeStop<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong) {
    if handle != 0 {
        // SAFETY: `handle` came from nativeStart and the activity passes it here exactly once.
        let running = unsafe { Box::from_raw(handle as *mut Running) };
        running.stop.store(true, Ordering::Relaxed);
        let _ = running.thread.join();
    }
}

fn send(handle: jlong, event: Input) {
    if handle != 0 {
        // SAFETY: `handle` came from nativeStart and stays valid until nativeStop, which runs on this same (UI) thread.
        let running = unsafe { &*(handle as *const Running) };
        let _ = running.input.send(event);
    }
}

/// Change the screen's resolution (real pixels) and refresh rate (Hz) while the desktop runs.
#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeSetOutput<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong, width: jint, height: jint, hz: f32) {
    if width > 0 && height > 0 {
        send(handle, Input::Output(width as usize, height as usize, (hz * 1000.0) as i32));
    }
}

#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeMotion<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong, x: f32, y: f32) {
    send(handle, Input::Motion(x as f64, y as f64));
}

#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeButton<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong, code: jint, pressed: jboolean) {
    send(handle, Input::Button(code as u32, pressed != 0));
}

#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeAxis<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong, dx: f32, dy: f32) {
    send(handle, Input::Axis(dx as f64, dy as f64));
}

#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeKey<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong, code: jint, pressed: jboolean) {
    send(handle, Input::Key(code as u32, pressed != 0));
}

#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeRelative<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong, dx: f32, dy: f32) {
    send(handle, Input::Relative(dx as f64, dy as f64));
}

/// A touch point: `kind` 0 = down, 1 = motion, 2 = up, 3 = cancel (all points); `slot` is Android's pointer id.
#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeTouch<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong, kind: jint, slot: jint, x: f32, y: f32) {
    send(handle, Input::Touch(kind as u32, slot as u32, x as f64, y as f64));
}

/// Ends the current batch of touch events; sent once per screen frame, after every point that moved in it.
#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeTouchFrame<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong) {
    send(handle, Input::TouchFrame);
}

/// Whether a client has locked the pointer (the UI then captures the mouse and sends relative motion).
#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeLocked<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong) -> jboolean {
    if handle == 0 {
        return 0;
    }
    // SAFETY: as in nativeRenderer.
    let running = unsafe { &*(handle as *const Running) };
    running.locked.load(Ordering::Relaxed) as jboolean
}

/// Whether the compositor is drawing with OpenGL ES (the GPU) rather than the CPU fallback.
#[no_mangle]
pub extern "system" fn Java_dev_box_WaylandActivity_nativeRenderer<'local>(_env: JNIEnv<'local>, _class: JClass<'local>, handle: jlong) -> jboolean {
    if handle == 0 {
        return 0;
    }
    // SAFETY: `handle` came from nativeStart and stays valid until nativeStop, which runs on this same (UI) thread.
    let running = unsafe { &*(handle as *const Running) };
    running.gpu.load(Ordering::Relaxed) as jboolean
}
