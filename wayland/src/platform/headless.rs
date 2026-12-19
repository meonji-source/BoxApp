//! The platform adapter without a device: frames go to memory, and whoever holds the `Running` handle is the input.
//! Lets the compositor loop, input queue and output changes run in CI and in tests, with no Android and no screen.

use super::{HwBuffers, Presenter};
use crate::Server;
use std::sync::{
    atomic::{AtomicU64, Ordering},
    Arc, Mutex,
};

/// What a headless presenter received. Shared, so a test can read it while the loop runs.
#[derive(Default)]
pub struct Sink {
    pub frames: AtomicU64,
    /// The last frame shown (0x00RRGGBB / 0xAARRGGBB pixels, row by row) and its size.
    pub last: Mutex<(Vec<u32>, usize, usize)>,
}

impl Sink {
    pub fn frames(&self) -> u64 {
        self.frames.load(Ordering::Relaxed)
    }
}

pub struct HeadlessPresenter {
    pub sink: Arc<Sink>,
}

impl HeadlessPresenter {
    pub fn new() -> (HeadlessPresenter, Arc<Sink>) {
        let sink = Arc::new(Sink::default());
        (HeadlessPresenter { sink: sink.clone() }, sink)
    }
}

impl Presenter for HeadlessPresenter {
    fn name(&self) -> &'static str { "headless" }
    fn is_gpu(&self) -> bool { false }
    fn hw_buffers(&self) -> HwBuffers { HwBuffers::Off("") }
    fn prepare(&mut self, _: (usize, usize)) {}
    fn present(&mut self, server: &mut Server, logical: (usize, usize)) -> bool {
        match server.present() {
            Ok(Some(frame)) => {
                *self.sink.last.lock().unwrap() = (frame.to_vec(), logical.0, logical.1);
                self.sink.frames.fetch_add(1, Ordering::Relaxed);
                true
            }
            _ => false,
        }
    }
}
