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
    fn AHardwareBuffer_lock(buffer: *mut c_void, usage: u64, fence: i32, rect: *const c_void, out: *mut *mut c_void) -> i32;
    fn AHardwareBuffer_unlock(buffer: *mut c_void, fence: *mut i32) -> i32;
}

const CPU_WRITE_OFTEN: u64 = 0x30;
// DMA_BUF_IOCTL_SYNC = _IOW('b', 0, struct dma_buf_sync { u64 flags }); flags: READ 1, WRITE 2, START 0, END 4.
const DMA_BUF_IOCTL_SYNC: libc::c_ulong = (1 << 30) | (8 << 16) | (0x62 << 8);
const SYNC_START_READ: u64 = 1;
const SYNC_END_READ: u64 = 4 | 1;

const FORMAT_R8G8B8A8_UNORM: u32 = 1;
// CPU read/write "often" make gralloc choose a plain linear layout, which every driver can import.
const USAGE: u64 = 0x3 | 0x30 | 0x100 | 0x200;

impl Ahb {
    pub fn alloc(width: usize, height: usize) -> Option<Ahb> {
        if width == 0 || height == 0 || width > 16384 || height > 16384 {
            return None;
        }
        if (width as u64) * (height as u64) > super::max_pixels() {
            crate::log(&format!("hardware buffer {width}x{height} refused: over the pixel budget ({} px, BOX_MAX_BUFFER_PIXELS)", super::max_pixels()));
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

    /// Checks what Box relies on about this buffer: its first native-handle fd really is a dma-buf, its size covers
    /// stride x height, and the layout is plain linear, i.e. a byte written through the CPU view (AHardwareBuffer_lock)
    /// shows up at row * stride in a mapping of the dma-buf. A tiled or compressed layout fails the last test.
    pub fn probe_layout(&self) -> Result<(), String> {
        let fd = self.dma_buf().ok_or("the native handle has no fd")?;
        let raw = std::os::fd::AsRawFd::as_raw_fd(&fd);
        let sync = |flags: u64| unsafe { libc::ioctl(raw, DMA_BUF_IOCTL_SYNC as _, &flags as *const u64) };
        if sync(SYNC_START_READ) != 0 {
            return Err("the fd is not a dma-buf (DMA_BUF_IOCTL_SYNC refused)".into());
        }
        sync(SYNC_END_READ);
        let pitch = self.stride_px.checked_mul(4).ok_or("stride overflows")?;
        let need = pitch.checked_mul(self.height).ok_or("size overflows")?;
        let size = unsafe { libc::lseek(raw, 0, libc::SEEK_END) };
        if size < 0 || (size as usize) < need {
            return Err(format!("dma-buf is {size} bytes, {need} needed for stride {} x {} rows", self.stride_px, self.height));
        }
        let rows = [0, 1, 2, 3.min(self.height - 1), self.height - 1];
        let mut cpu: *mut c_void = std::ptr::null_mut();
        // SAFETY: valid buffer; `cpu` receives a mapping that stays valid until unlock.
        if unsafe { AHardwareBuffer_lock(self.ptr, CPU_WRITE_OFTEN, -1, std::ptr::null(), &mut cpu) } != 0 || cpu.is_null() {
            return Err("AHardwareBuffer_lock refused: the CPU cannot see this layout".into());
        }
        for &r in &rows {
            // SAFETY: r * pitch is inside the locked buffer (checked against the dma-buf size above).
            unsafe { *(cpu as *mut u8).add(r * pitch) = 0x10 + r as u8 };
        }
        unsafe { AHardwareBuffer_unlock(self.ptr, std::ptr::null_mut()) };
        // SAFETY: read-only shared mapping of the whole dma-buf, unmapped below.
        let map = unsafe { libc::mmap(std::ptr::null_mut(), size as usize, libc::PROT_READ, libc::MAP_SHARED, raw, 0) };
        if map == libc::MAP_FAILED {
            return Err("mmap of the dma-buf failed".into());
        }
        sync(SYNC_START_READ);
        let bad = rows.iter().find(|&&r| unsafe { *(map as *const u8).add(r * pitch) } != 0x10 + r as u8).copied();
        sync(SYNC_END_READ);
        unsafe { libc::munmap(map, size as usize) };
        match bad {
            None => Ok(()),
            Some(r) => Err(format!("row {r} is not at stride x row in the dma-buf: the layout is not plain linear (tiled or compressed)")),
        }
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
