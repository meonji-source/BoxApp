use super::*;
use std::os::fd::FromRawFd;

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

#[link(name = "android")]
extern "C" {
    fn AHardwareBuffer_allocate(desc: *const Desc, out: *mut *mut c_void) -> i32;
    fn AHardwareBuffer_describe(buffer: *const c_void, desc: *mut Desc);
    fn AHardwareBuffer_release(buffer: *mut c_void);
    fn AHardwareBuffer_sendHandleToUnixSocket(buffer: *const c_void, socket: i32) -> i32;
}

const FORMAT_R8G8B8A8_UNORM: u32 = 1;
// CPU read/write "often" make gralloc choose a plain linear layout, which every driver can import.
const USAGE: u64 = 0x3 | 0x30 | 0x100 | 0x200;

impl Ahb {
    pub fn alloc(width: usize, height: usize) -> Option<Ahb> {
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
        Some(Ahb { ptr, width, height, stride_px: got.stride as usize, serial: super::next_serial() })
    }

    /// The dma-buf behind the buffer. The public API only sends a handle over a socket, so send it to ourselves.
    pub fn dma_buf(&self) -> Option<OwnedFd> {
        let mut sv = [0i32; 2];
        // SAFETY: plain syscalls on descriptors created here.
        unsafe {
            if libc::socketpair(libc::AF_UNIX, libc::SOCK_STREAM | libc::SOCK_CLOEXEC, 0, sv.as_mut_ptr()) != 0 {
                return None;
            }
            let sent = AHardwareBuffer_sendHandleToUnixSocket(self.ptr, sv[0]);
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
}

pub fn release(ptr: *mut c_void) {
    // SAFETY: we own one reference.
    unsafe { AHardwareBuffer_release(ptr) };
}
