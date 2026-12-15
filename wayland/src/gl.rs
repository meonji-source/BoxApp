//! Draws the compositor's windows with OpenGL ES 2 onto an Android window, at the screen's real resolution.
//! Each client frame is uploaded once into a texture; the GPU scales and places it.
//! Plain FFI to libEGL / libGLESv2 (both part of Android), so there is nothing extra to ship.
#![cfg_attr(not(target_os = "android"), allow(dead_code))]

use crate::SceneWindow;
use std::{collections::HashMap, ffi::{c_char, c_void, CString}, ptr};

type Ptr = *mut c_void;

const EGL_NONE: i32 = 0x3038;
const EGL_RED_SIZE: i32 = 0x3024;
const EGL_GREEN_SIZE: i32 = 0x3023;
const EGL_BLUE_SIZE: i32 = 0x3022;
const EGL_ALPHA_SIZE: i32 = 0x3021;
const EGL_SURFACE_TYPE: i32 = 0x3033;
const EGL_WINDOW_BIT: i32 = 0x0004;
const EGL_RENDERABLE_TYPE: i32 = 0x3040;
const EGL_OPENGL_ES2_BIT: i32 = 0x0004;
const EGL_CONTEXT_CLIENT_VERSION: i32 = 0x3098;
const EGL_WIDTH: i32 = 0x3057;
const EGL_HEIGHT: i32 = 0x3056;

const GL_COLOR_BUFFER_BIT: u32 = 0x4000;
const GL_VERTEX_SHADER: u32 = 0x8B31;
const GL_FRAGMENT_SHADER: u32 = 0x8B30;
const GL_COMPILE_STATUS: u32 = 0x8B81;
const GL_LINK_STATUS: u32 = 0x8B82;
const GL_TEXTURE_2D: u32 = 0x0DE1;
const GL_TEXTURE_MIN_FILTER: u32 = 0x2801;
const GL_TEXTURE_MAG_FILTER: u32 = 0x2800;
const GL_TEXTURE_WRAP_S: u32 = 0x2802;
const GL_TEXTURE_WRAP_T: u32 = 0x2803;
const GL_LINEAR: i32 = 0x2601;
const GL_CLAMP_TO_EDGE: i32 = 0x812F;
const GL_RGBA: u32 = 0x1908;
const GL_UNSIGNED_BYTE: u32 = 0x1401;
const GL_FLOAT: u32 = 0x1406;
const GL_TRIANGLE_STRIP: u32 = 5;
const GL_BLEND: u32 = 0x0BE2;
const GL_ONE: u32 = 1;
const GL_ONE_MINUS_SRC_ALPHA: u32 = 0x0303;
const GL_UNPACK_ALIGNMENT: u32 = 0x0CF5;

#[cfg_attr(target_os = "android", link(name = "EGL"))]
extern "C" {
    fn eglGetDisplay(native: Ptr) -> Ptr;
    fn eglInitialize(display: Ptr, major: *mut i32, minor: *mut i32) -> u32;
    fn eglChooseConfig(display: Ptr, attribs: *const i32, configs: *mut Ptr, size: i32, count: *mut i32) -> u32;
    fn eglCreateWindowSurface(display: Ptr, config: Ptr, window: Ptr, attribs: *const i32) -> Ptr;
    fn eglCreateContext(display: Ptr, config: Ptr, share: Ptr, attribs: *const i32) -> Ptr;
    fn eglMakeCurrent(display: Ptr, draw: Ptr, read: Ptr, context: Ptr) -> u32;
    fn eglSwapBuffers(display: Ptr, surface: Ptr) -> u32;
    fn eglQuerySurface(display: Ptr, surface: Ptr, attribute: i32, value: *mut i32) -> u32;
    fn eglDestroySurface(display: Ptr, surface: Ptr) -> u32;
    fn eglDestroyContext(display: Ptr, context: Ptr) -> u32;
    fn eglTerminate(display: Ptr) -> u32;
    fn eglGetProcAddress(name: *const c_char) -> *const c_void;
}

const EGL_NATIVE_BUFFER_ANDROID: u32 = 0x3140;
const EGL_IMAGE_PRESERVED_KHR: i32 = 0x30D2;
const EGL_TRUE: i32 = 1;
type GetNativeClientBuffer = unsafe extern "C" fn(Ptr) -> Ptr;
type CreateImage = unsafe extern "C" fn(Ptr, Ptr, u32, Ptr, *const i32) -> Ptr;
type DestroyImage = unsafe extern "C" fn(Ptr, Ptr) -> u32;
type ImageTarget = unsafe extern "C" fn(u32, Ptr);

/// The extension entry points for showing hardware buffers without copying them.
struct HwExt {
    client_buffer: GetNativeClientBuffer,
    create: CreateImage,
    destroy: DestroyImage,
    target: ImageTarget,
}

/// A hardware buffer as a texture, kept while windows keep showing it.
struct HwTexture {
    image: Ptr,
    id: u32,
    seen: u64,
}

#[cfg_attr(target_os = "android", link(name = "GLESv2"))]
extern "C" {
    fn glViewport(x: i32, y: i32, w: i32, h: i32);
    fn glClearColor(r: f32, g: f32, b: f32, a: f32);
    fn glClear(mask: u32);
    fn glEnable(cap: u32);
    fn glBlendFunc(src: u32, dst: u32);
    fn glCreateShader(kind: u32) -> u32;
    fn glShaderSource(shader: u32, count: i32, source: *const *const c_char, length: *const i32);
    fn glCompileShader(shader: u32);
    fn glGetShaderiv(shader: u32, name: u32, value: *mut i32);
    fn glGetShaderInfoLog(shader: u32, max: i32, length: *mut i32, log: *mut c_char);
    fn glCreateProgram() -> u32;
    fn glAttachShader(program: u32, shader: u32);
    fn glLinkProgram(program: u32);
    fn glGetProgramiv(program: u32, name: u32, value: *mut i32);
    fn glUseProgram(program: u32);
    fn glGetAttribLocation(program: u32, name: *const c_char) -> i32;
    fn glGetUniformLocation(program: u32, name: *const c_char) -> i32;
    fn glUniform4f(location: i32, x: f32, y: f32, z: f32, w: f32);
    fn glUniform1i(location: i32, v: i32);
    fn glUniform1f(location: i32, v: f32);
    fn glGenTextures(n: i32, textures: *mut u32);
    fn glDeleteTextures(n: i32, textures: *const u32);
    fn glBindTexture(target: u32, texture: u32);
    fn glTexParameteri(target: u32, name: u32, value: i32);
    fn glTexImage2D(target: u32, level: i32, internal: i32, w: i32, h: i32, border: i32, format: u32, kind: u32, data: *const c_void);
    fn glTexSubImage2D(target: u32, level: i32, x: i32, y: i32, w: i32, h: i32, format: u32, kind: u32, data: *const c_void);
    fn glPixelStorei(name: u32, value: i32);
    fn glEnableVertexAttribArray(index: u32);
    fn glVertexAttribPointer(index: u32, size: i32, kind: u32, normalized: u8, stride: i32, pointer: *const c_void);
    fn glDrawArrays(mode: u32, first: i32, count: i32);
}

const VERTEX: &str = "attribute vec2 pos; uniform vec4 rect; varying vec2 uv;
void main() { gl_Position = vec4(mix(rect.x, rect.z, pos.x), mix(rect.y, rect.w, pos.y), 0.0, 1.0); uv = pos; }";
// Shared-memory surfaces carry premultiplied alpha (window shadows, translucent terminals); hardware buffers are opaque.
const FRAGMENT: &str = "precision mediump float; varying vec2 uv; uniform sampler2D tex; uniform float swap; uniform float opaque;
void main() { vec4 t = texture2D(tex, uv); vec3 c = swap > 0.5 ? t.bgr : t.rgb; gl_FragColor = vec4(c, opaque > 0.5 ? 1.0 : t.a); }";

struct Texture {
    id: u32,
    width: usize,
    height: usize,
    generation: u64,
}

pub struct Gl {
    display: Ptr,
    surface: Ptr,
    context: Ptr,
    rect: i32,
    swap: i32,
    opaque: i32,
    textures: HashMap<u64, Texture>,
    hw: Option<HwExt>,
    hw_textures: HashMap<u64, HwTexture>,
    frame: u64,
}

impl Gl {
    /// Whether windows can show hardware buffers directly (the extensions are there).
    pub fn has_hw_buffers(&self) -> bool {
        self.hw.is_some()
    }
}

fn load_ext() -> Option<HwExt> {
    // SAFETY: eglGetProcAddress returns the function with the signature of the extension, or null.
    unsafe {
        let get = |n: &std::ffi::CStr| {
            let p = eglGetProcAddress(n.as_ptr());
            (!p.is_null()).then_some(p)
        };
        Some(HwExt {
            client_buffer: std::mem::transmute::<*const c_void, GetNativeClientBuffer>(get(c"eglGetNativeClientBufferANDROID")?),
            create: std::mem::transmute::<*const c_void, CreateImage>(get(c"eglCreateImageKHR")?),
            destroy: std::mem::transmute::<*const c_void, DestroyImage>(get(c"eglDestroyImageKHR")?),
            target: std::mem::transmute::<*const c_void, ImageTarget>(get(c"glEGLImageTargetTexture2DOES")?),
        })
    }
}

fn compile(kind: u32, source: &str) -> Result<u32, String> {
    let text = CString::new(source).map_err(|e| e.to_string())?;
    // SAFETY: plain GL calls on the current context with valid pointers.
    unsafe {
        let shader = glCreateShader(kind);
        glShaderSource(shader, 1, &text.as_ptr(), ptr::null());
        glCompileShader(shader);
        let mut ok = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &mut ok);
        if ok == 0 {
            let mut log = [0 as c_char; 512];
            glGetShaderInfoLog(shader, 512, ptr::null_mut(), log.as_mut_ptr());
            return Err(format!("shader: {}", std::ffi::CStr::from_ptr(log.as_ptr()).to_string_lossy()));
        }
        Ok(shader)
    }
}

impl Gl {
    /// `window` is an ANativeWindow*. Fails (and leaves the window untouched) if OpenGL ES cannot be set up.
    pub fn new(window: Ptr) -> Result<Gl, String> {
        // SAFETY: standard EGL set-up; every returned handle is checked before use.
        unsafe {
            let display = eglGetDisplay(ptr::null_mut());
            if display.is_null() || eglInitialize(display, ptr::null_mut(), ptr::null_mut()) == 0 {
                return Err("EGL: no display".into());
            }
            let config_attribs = [
                EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE,
            ];
            let (mut config, mut count) = (ptr::null_mut(), 0);
            if eglChooseConfig(display, config_attribs.as_ptr(), &mut config, 1, &mut count) == 0 || count < 1 {
                return Err("EGL: no matching configuration".into());
            }
            let surface = eglCreateWindowSurface(display, config, window, ptr::null());
            if surface.is_null() {
                return Err("EGL: cannot use the window".into());
            }
            let context_attribs = [EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE];
            let context = eglCreateContext(display, config, ptr::null_mut(), context_attribs.as_ptr());
            if context.is_null() || eglMakeCurrent(display, surface, surface, context) == 0 {
                eglDestroySurface(display, surface);
                return Err("EGL: no OpenGL ES 2 context".into());
            }
            let mut gl = Gl { display, surface, context, rect: 0, swap: 0, opaque: 0, textures: HashMap::new(), hw: load_ext(), hw_textures: HashMap::new(), frame: 0 };
            let program = glCreateProgram();
            glAttachShader(program, compile(GL_VERTEX_SHADER, VERTEX)?);
            glAttachShader(program, compile(GL_FRAGMENT_SHADER, FRAGMENT)?);
            glLinkProgram(program);
            let mut ok = 0;
            glGetProgramiv(program, GL_LINK_STATUS, &mut ok);
            if ok == 0 {
                return Err("OpenGL: shader link failed".into());
            }
            glUseProgram(program);
            gl.rect = glGetUniformLocation(program, c"rect".as_ptr());
            gl.swap = glGetUniformLocation(program, c"swap".as_ptr());
            gl.opaque = glGetUniformLocation(program, c"opaque".as_ptr());
            glUniform1i(glGetUniformLocation(program, c"tex".as_ptr()), 0);
            // One unit square, drawn as a strip; the vertex shader places it.
            static CORNERS: [f32; 8] = [0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1.0, 1.0];
            let pos = glGetAttribLocation(program, c"pos".as_ptr()) as u32;
            glEnableVertexAttribArray(pos);
            glVertexAttribPointer(pos, 2, GL_FLOAT, 0, 0, CORNERS.as_ptr().cast());
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            Ok(gl)
        }
    }

    /// Draws one frame: `scene` is in logical coordinates of size `logical`, scaled to fill the window.
    pub fn draw(&mut self, logical: (usize, usize), background: [f32; 3], scene: &[SceneWindow]) {
        let started = std::time::Instant::now();
        // SAFETY: the context made current in `new` is only used on this thread.
        unsafe {
            let (mut w, mut h) = (0, 0);
            eglQuerySurface(self.display, self.surface, EGL_WIDTH, &mut w);
            eglQuerySurface(self.display, self.surface, EGL_HEIGHT, &mut h);
            glViewport(0, 0, w, h);
            glClearColor(background[0], background[1], background[2], 1.0);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

            let live: Vec<u64> = scene.iter().map(|s| s.id).collect();
            self.textures.retain(|id, texture| {
                let keep = live.contains(id);
                if !keep {
                    glDeleteTextures(1, &texture.id);
                }
                keep
            });

            self.frame += 1;
            for window in scene {
                if let (Some((ahb, swap, serial, alpha)), Some(ext)) = (window.hw, self.hw.as_ref()) {
                    let frame = self.frame;
                    let display = self.display;
                    let entry = self.hw_textures.entry(serial).or_insert_with(|| {
                        let attribs = [EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE];
                        let image = (ext.create)(display, ptr::null_mut(), EGL_NATIVE_BUFFER_ANDROID, (ext.client_buffer)(ahb), attribs.as_ptr());
                        let mut id = 0;
                        glGenTextures(1, &mut id);
                        glBindTexture(GL_TEXTURE_2D, id);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                        if !image.is_null() {
                            (ext.target)(GL_TEXTURE_2D, image);
                        } else {
                            crate::log(&format!("hardware buffer {serial} could not be imported as an EGLImage; trying again next frame"));
                        }
                        HwTexture { image, id, seen: frame }
                    });
                    entry.seen = frame;
                    glBindTexture(GL_TEXTURE_2D, entry.id);
                    glUniform1f(self.swap, if swap { 1.0 } else { 0.0 });
                    glUniform1f(self.opaque, if alpha { 0.0 } else { 1.0 });
                    let (lw, lh) = (logical.0 as f32, logical.1 as f32);
                    glUniform4f(self.rect, window.x as f32 / lw * 2.0 - 1.0, 1.0 - window.y as f32 / lh * 2.0, (window.x as f32 + window.width as f32) / lw * 2.0 - 1.0, 1.0 - (window.y as f32 + window.height as f32) / lh * 2.0);
                    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                    continue;
                }
                if window.pixels.len() < window.px_width * window.px_height || window.px_width == 0 || window.px_height == 0 {
                    continue; // nothing to upload; never hand the driver a short buffer
                }
                glUniform1f(self.swap, 0.0);
                glUniform1f(self.opaque, 0.0);
                let texture = self.textures.entry(window.id).or_insert_with(|| {
                    let mut id = 0;
                    glGenTextures(1, &mut id);
                    glBindTexture(GL_TEXTURE_2D, id);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    Texture { id, width: 0, height: 0, generation: u64::MAX }
                });
                glBindTexture(GL_TEXTURE_2D, texture.id);
                if texture.generation != window.generation {
                    let data = window.pixels.as_ptr().cast();
                    if texture.width == window.px_width && texture.height == window.px_height {
                        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, window.px_width as i32, window.px_height as i32, GL_RGBA, GL_UNSIGNED_BYTE, data);
                    } else {
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA as i32, window.px_width as i32, window.px_height as i32, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
                        (texture.width, texture.height) = (window.px_width, window.px_height);
                    }
                    texture.generation = window.generation;
                }
                let (lw, lh) = (logical.0 as f32, logical.1 as f32);
                let left = window.x as f32 / lw * 2.0 - 1.0;
                let right = (window.x as f32 + window.width as f32) / lw * 2.0 - 1.0;
                let top = 1.0 - window.y as f32 / lh * 2.0;
                let bottom = 1.0 - (window.y as f32 + window.height as f32) / lh * 2.0;
                glUniform4f(self.rect, left, top, right, bottom);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
            // Forget buffers no window shows any more.
            if let Some(ext) = self.hw.as_ref() {
                let frame = self.frame;
                let display = self.display;
                self.hw_textures.retain(|_, t| {
                    // KWin cycles through a few buffers; importing one is slow, so keep each for a while after it was last shown.
                    // An entry whose import failed is dropped at once so the next frame tries again.
                    let keep = frame - t.seen < 300 && !t.image.is_null();
                    if !keep {
                        glDeleteTextures(1, &t.id);
                        if !t.image.is_null() {
                            (ext.destroy)(display, t.image);
                        }
                    }
                    keep
                });
            }
            let submitted = started.elapsed();
            eglSwapBuffers(self.display, self.surface);
            let total = started.elapsed();
            {
                use std::sync::atomic::Ordering::Relaxed;
                let m = &crate::metrics::DRAWS;
                m.fetch_add(1, Relaxed);
                crate::metrics::DRAW_US.fetch_add(total.as_micros() as u64, Relaxed);
                crate::metrics::SWAP_US.fetch_add((total - submitted).as_micros() as u64, Relaxed);
                crate::metrics::DRAW_MAX_US.fetch_max(total.as_micros() as u64, Relaxed);
            }
            if total.as_millis() > 25 {
                crate::log(&format!("slow draw: {}ms to submit, {}ms in eglSwapBuffers, {} windows ({} hardware)", submitted.as_millis(), (total - submitted).as_millis(), scene.len(), scene.iter().filter(|w| w.hw.is_some()).count()));
            }
        }
    }
}

impl Drop for Gl {
    fn drop(&mut self) {
        // SAFETY: handles from `new`; the textures die with the context.
        unsafe {
            eglMakeCurrent(self.display, ptr::null_mut(), ptr::null_mut(), ptr::null_mut());
            eglDestroySurface(self.display, self.surface);
            eglDestroyContext(self.display, self.context);
            eglTerminate(self.display);
        }
    }
}
