//! The Android adapter: JNI entry points for the UI thread, and a presenter that draws into the activity's Surface.

pub mod buffers;

use crate::{
    gl::Gl,
    platform::{HwBuffers, InputEvent as Input, Presenter},
    runtime::{self, Running, FPS},
    Server, BACKGROUND_RGB,
};
use jni::{
    objects::{JClass, JObject, JString},
    sys::{jboolean, jint, jlong},
    JNIEnv,
};
use std::{
    ffi::c_void,
    path::PathBuf,
    sync::atomic::Ordering,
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

/// Frames go to an Android Surface: drawn with OpenGL ES when that can be set up, else copied by the CPU at the smaller logical size.
struct AndroidPresenter {
    window: Window,
    gl: Option<Gl>,
}

impl AndroidPresenter {
    fn new(window: Window) -> AndroidPresenter {
        // OpenGL ES must be set up on the thread that draws with it (the compositor thread, where this is called).
        // If that fails, draw on the CPU at the smaller logical size (the old way) and let the system enlarge it.
        let gl = Gl::new(window.0).ok();
        AndroidPresenter { window, gl }
    }
}

impl Presenter for AndroidPresenter {
    fn name(&self) -> &'static str {
        if self.gl.is_some() { "android/gles" } else { "android/cpu" }
    }
    fn is_gpu(&self) -> bool {
        self.gl.is_some()
    }
    fn hw_buffers(&self) -> HwBuffers {
        match self.gl.as_ref() {
            Some(g) if g.has_hw_buffers() => HwBuffers::Sampled,
            Some(_) => HwBuffers::Off("the GPU renderer lacks the buffer image extensions; clients draw into shared memory instead"),
            None => HwBuffers::CpuBlit,
        }
    }
    fn prepare(&mut self, logical: (usize, usize)) {
        if self.gl.is_none() {
            // SAFETY: valid window; the system scales buffers of this size up to the surface.
            unsafe { ANativeWindow_setBuffersGeometry(self.window.0, logical.0 as i32, logical.1 as i32, RGBA_8888) };
        }
    }
    fn present(&mut self, server: &mut Server, logical: (usize, usize)) -> bool {
        match &mut self.gl {
            Some(gl) => {
                if let Ok(true) = server.tick() {
                    gl.draw(server.logical_size(), BACKGROUND_RGB, &server.scene());
                    true
                } else {
                    false
                }
            }
            None => match server.present() {
                Ok(Some(frame)) => {
                    self.window.show(frame, logical.0, logical.1);
                    true
                }
                // A client that went away mid-write must not stop the compositor.
                _ => false,
            },
        }
    }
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
        let window = Window(window);
        runtime::start(PathBuf::from(socket), Box::new(move || Box::new(AndroidPresenter::new(window)) as Box<dyn Presenter>), width as usize, height as usize, scale.max(1) as usize, fullscreen != 0).map_err(|e| e.to_string())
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
