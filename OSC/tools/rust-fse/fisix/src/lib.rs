#![no_std]
//! `fisix` — safe-ish bindings to the FisixOS .fse API table.
//!
//! This is the missing piece that stopped Rust code compiling
//! into a real .fse: the API table in `boot/fse.h` (API v3) as
//! a Rust `#[repr(C)]` struct, in exactly the same field order,
//! plus small wrappers so app code never touches raw pointers
//! or has to NUL-terminate strings by hand.
//!
//! No `std`, no `alloc`, no heap. Everything is stack buffers.
//! A program using this crate still needs `#![no_main]` and a
//! `fse_main` entry point (see `apps/hello/src/main.rs`).

/// The raw API table, field-for-field as in `boot/fse.h`.
/// Do not reorder fields — v1 programs rely on the first three
/// never moving, v2/v3 only append.
#[repr(C)]
pub struct FisixApi {
    pub print: extern "C" fn(*const u8),
    pub print_u64: extern "C" fn(u64),
    pub print_newline: extern "C" fn(),
    pub read_key: extern "C" fn() -> i32,
    pub file_read: extern "C" fn(*const u8, *mut u8, u32) -> i32,
    pub file_write: extern "C" fn(*const u8, *const u8, u32) -> i32,
    pub dir_list: extern "C" fn(*const u8, *mut u8, u32) -> i32,
    pub file_delete: extern "C" fn(*const u8) -> i32,
    pub file_rename: extern "C" fn(*const u8, *const u8) -> i32,
    pub file_mkdir: extern "C" fn(*const u8) -> i32,
    pub file_exists: extern "C" fn(*const u8) -> i32,
    pub file_size: extern "C" fn(*const u8) -> i32,
    pub get_time: extern "C" fn(*mut u32, *mut u32, *mut u32, *mut u32, *mut u32, *mut u32),
    pub clear_screen: extern "C" fn(),
    pub sleep_ms: extern "C" fn(u32),
    pub poll_key: extern "C" fn() -> i32,
}

/// A borrowed handle to the API table passed to `fse_main`.
#[derive(Clone, Copy)]
pub struct Api {
    raw: *const FisixApi,
}

impl Api {
    /// Wrap the raw pointer the loader hands to `fse_main`.
    /// # Safety: `api` must be the valid table the loader passed.
    pub unsafe fn new(api: *const FisixApi) -> Self {
        Api { raw: api }
    }

    fn table(&self) -> &FisixApi {
        // The loader always passes a valid table; if it didn't,
        // there is no safe recovery in a freestanding .fse anyway.
        unsafe { &*self.raw }
    }

    /// Print a string, in 127-byte chunks, NUL-terminated.
    pub fn print(&self, s: &str) {
        let bytes = s.as_bytes();
        let mut i = 0;
        while i < bytes.len() {
            let mut buf = [0u8; 128];
            let n = core::cmp::min(127, bytes.len() - i);
            buf[..n].copy_from_slice(&bytes[i..i + n]);
            buf[n] = 0;
            (self.table().print)(buf.as_ptr());
            i += n;
        }
    }

    pub fn print_u64(&self, v: u64) {
        (self.table().print_u64)(v);
    }

    pub fn newline(&self) {
        (self.table().print_newline)();
    }

    /// Print a signed integer (print_u64 only does unsigned).
    pub fn print_i64(&self, v: i64) {
        if v < 0 {
            self.print("-");
            // i64::MIN would overflow on negation; clamp it.
            let m = if v == i64::MIN { (i64::MAX as u64) + 1 } else { (-v) as u64 };
            self.print_u64(m);
        } else {
            self.print_u64(v as u64);
        }
    }

    /// Blocking single-key read, like the old `read_key`.
    pub fn read_key(&self) -> i32 {
        (self.table().read_key)()
    }

    /// Non-blocking key poll (API v3): key code, or -1 if none.
    /// This is what makes real-time games possible.
    pub fn poll_key(&self) -> i32 {
        (self.table().poll_key)()
    }

    pub fn sleep_ms(&self, ms: u32) {
        (self.table().sleep_ms)(ms);
    }

    pub fn clear_screen(&self) {
        (self.table().clear_screen)();
    }
}

/// Freestanding memory helpers. LLVM lowers `copy_from_slice` and
/// friends to calls to these, and a freestanding .fse has no libc
/// to provide them. On x86_64 LLVM happened to inline the copies,
/// so the missing symbols only showed up when the aarch64 target
/// was added. Simple byte loops: correctness over speed, the
/// .fse has no other caller for these.
#[no_mangle]
pub unsafe extern "C" fn memcpy(dst: *mut u8, src: *const u8, n: usize) -> *mut u8 {
    let mut i = 0;
    while i < n {
        *dst.add(i) = *src.add(i);
        i += 1;
    }
    dst
}

#[no_mangle]
pub unsafe extern "C" fn memmove(dst: *mut u8, src: *const u8, n: usize) -> *mut u8 {
    if (dst as usize) < (src as usize) || (dst as usize) >= (src as usize) + n {
        memcpy(dst, src, n)
    } else {
        // Overlapping, copy backwards.
        let mut i = n;
        while i > 0 {
            i -= 1;
            *dst.add(i) = *src.add(i);
        }
        dst
    }
}

#[no_mangle]
pub unsafe extern "C" fn memset(dst: *mut u8, v: i32, n: usize) -> *mut u8 {
    let mut i = 0;
    while i < n {
        *dst.add(i) = v as u8;
        i += 1;
    }
    dst
}

#[panic_handler]
fn panic(_info: &core::panic::PanicInfo) -> ! {
    // No std, no exit syscall in .fse v1: park forever.
    // A real program should avoid panicking at all.
    loop {
        core::hint::spin_loop();
    }
}
