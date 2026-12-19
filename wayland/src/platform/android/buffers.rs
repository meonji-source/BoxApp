use crate::platform::{BufferBackend, RawBuffer};
use std::{ffi::c_void, os::fd::{FromRawFd, OwnedFd}};

#[repr(C)]
#[derive(Default)]
struct Desc {
    width: u32,
    height: u32,
    layers: u32,
    format: u32,
    usage: u64,
    stride: u32,
    rfu0: u32,
    rfu1: u64,
}

#[repr(C)]
#[derive(Default)]
struct Rect {
    left: i32,
    top: i32,
    width: i32,
    height: i32,
}

#[link(name = "android")]
extern "C" {
    fn AHardwareBuffer_allocate(desc: *const Desc, out: *mut *mut c_void) -> i32;
    fn AHardwareBuffer_describe(buffer: *const c_void, desc: *mut Desc);
    fn AHardwareBuffer_release(buffer: *mut c_void);
    fn AHardwareBuffer_sendHandleToUnixSocket(buffer: *const c_void, socket: i32) -> i32;
    fn AHardwareBuffer_lock(buffer: *mut c_void, usage: u64, fence_fd: i32, rect: *const Rect, out: *mut *mut c_void) -> i32;
    fn AHardwareBuffer_unlock(buffer: *mut c_void, fence: *mut i32) -> i32;
}

const FORMAT_R8G8B8A8_UNORM: u32 = 1;
// CPU read/write "often" make gralloc choose a plain linear layout, which every driver can import.
const USAGE: u64 = 0x3 | 0x30 | 0x100 | 0x200;

pub struct AndroidBuffers;

impl BufferBackend for AndroidBuffers {
    fn name(&self) -> &'static str {
        "AHardwareBuffer"
    }

    fn alloc(&self, width: usize, height: usize) -> Option<RawBuffer> {
        if width == 0 || height == 0 || width > 16384 || height > 16384 {
            return None;
        }
        let desc = Desc { width: width as u32, height: height as u32, layers: 1, format: FORMAT_R8G8B8A8_UNORM, usage: USAGE, ..Default::default() };
        let mut ptr = std::ptr::null_mut();
        // SAFETY: valid descriptor and out pointer.
        if unsafe { AHardwareBuffer_allocate(&desc, &mut ptr) } != 0 || ptr.is_null() {
            return None;
        }
        let mut got = Desc::default();
        // SAFETY: `ptr` is the buffer just allocated.
        unsafe { AHardwareBuffer_describe(ptr, &mut got) };
        Some(RawBuffer { handle: ptr, stride_px: got.stride as usize })
    }

    /// Locks the whole buffer for CPU reads. The client's pixels stay where they were drawn: no copy.
    fn lock(&self, handle: *mut c_void) -> Option<(*const u8, usize)> {
        let mut out = std::ptr::null_mut();
        let mut got = Desc::default();
        // SAFETY: valid descriptor pointers; a null rect locks the whole buffer. The fence is unknown
        // (the protocol carries no fence), so none is waited on.
        if unsafe { AHardwareBuffer_lock(handle, USAGE, -1, std::ptr::null(), &mut out) } != 0 || out.is_null() {
            return None;
        }
        // SAFETY: `handle` is the buffer just locked.
        unsafe { AHardwareBuffer_describe(handle, &mut got) };
        Some((out as *const u8, got.stride as usize))
    }

    /// The dma-buf behind the buffer. The public API only sends a handle over a socket, so send it to ourselves.
    fn dma_buf(&self, handle: *mut c_void) -> Option<OwnedFd> {
        let mut sv = [0i32; 2];
        // SAFETY: plain syscalls on descriptors created here.
        unsafe {
            if libc::socketpair(libc::AF_UNIX, libc::SOCK_STREAM | libc::SOCK_CLOEXEC, 0, sv.as_mut_ptr()) != 0 {
                return None;
            }
            let sent = AHardwareBuffer_sendHandleToUnixSocket(handle, sv[0]);
            libc::close(sv[0]);
            let mut fds: Vec<OwnedFd> = Vec::new();
            if sent == 0 {
                for first in [true, false] {
                    let mut data = [0u8; 512];
                    let mut iov = libc::iovec { iov_base: data.as_mut_ptr().cast(), iov_len: data.len() };
                    let mut ctl = [0u8; 256];
                    let mut msg: libc::msghdr = std::mem::zeroed();
                    msg.msg_iov = &mut iov;
                    msg.msg_iovlen = 1;
                    msg.msg_control = ctl.as_mut_ptr().cast();
                    msg.msg_controllen = ctl.len() as _;
                    let n = libc::recvmsg(sv[1], &mut msg, if first { 0 } else { libc::MSG_DONTWAIT });
                    if n <= 0 {
                        break;
                    }
                    let mut c = libc::CMSG_FIRSTHDR(&msg);
                    while !c.is_null() {
                        if (*c).cmsg_level == libc::SOL_SOCKET && (*c).cmsg_type == libc::SCM_RIGHTS {
                            let count = ((*c).cmsg_len as usize - libc::CMSG_LEN(0) as usize) / 4;
                            let p = libc::CMSG_DATA(c) as *const i32;
                            for i in 0..count {
                                fds.push(OwnedFd::from_raw_fd(*p.add(i)));
                            }
                        }
                        c = libc::CMSG_NXTHDR(&msg, c);
                    }
                }
            }
            libc::close(sv[1]);
            // The first descriptor of the handle is the buffer's dma-buf.
            (!fds.is_empty()).then(|| fds.remove(0))
        }
    }

    fn unlock(&self, handle: *mut c_void) {
        // SAFETY: the buffer is locked and we hold the lock. A null fence pointer discards any implicit fence.
        let mut fence = 0i32;
        unsafe { AHardwareBuffer_unlock(handle, &mut fence) };
    }

    fn release(&self, handle: *mut c_void) {
        // SAFETY: we own one reference.
        unsafe { AHardwareBuffer_release(handle) };
    }
}
