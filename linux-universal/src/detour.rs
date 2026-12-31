//! Self-contained Linux x86-64 memory scanner (`/proc/self/maps` + `/proc/self/mem`) and
//! near-page inline detour engine (zero external dependencies).

use std::ffi::{CStr, c_char, c_int, c_void};
use std::fs::{File, OpenOptions};
use std::io::Read;
use std::os::unix::fs::FileExt;
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering, fence};

const PAGE_SIZE: usize = 0x1000;
const PROT_READ: c_int = 1;
const PROT_WRITE: c_int = 2;
const PROT_EXEC: c_int = 4;
const MAP_PRIVATE: c_int = 0x02;
const MAP_ANONYMOUS: c_int = 0x20;
const MAP_FAILED: *mut c_void = usize::MAX as *mut c_void;

#[repr(C)]
struct DlInfo {
    dli_fname: *const c_char,
    dli_fbase: *mut c_void,
    dli_sname: *const c_char,
    dli_saddr: *mut c_void,
}

unsafe extern "C" {
    fn mmap(
        addr: *mut c_void,
        length: usize,
        prot: c_int,
        flags: c_int,
        fd: c_int,
        offset: isize,
    ) -> *mut c_void;
    fn munmap(addr: *mut c_void, length: usize) -> c_int;
    fn mprotect(addr: *mut c_void, len: usize, prot: c_int) -> c_int;
    fn dladdr(addr: *const c_void, info: *mut DlInfo) -> c_int;
}

/// Returns the parent directory of the shared library containing `symbol_addr`.
pub fn self_module_dir(symbol_addr: *const c_void) -> Option<PathBuf> {
    let mut info = DlInfo {
        dli_fname: std::ptr::null(),
        dli_fbase: std::ptr::null_mut(),
        dli_sname: std::ptr::null(),
        dli_saddr: std::ptr::null_mut(),
    };
    if unsafe { dladdr(symbol_addr, &raw mut info) } == 0 || info.dli_fname.is_null() {
        return None;
    }
    let cstr = unsafe { CStr::from_ptr(info.dli_fname) };
    let path = PathBuf::from(cstr.to_str().ok()?);
    path.parent().map(PathBuf::from)
}

#[derive(Clone, Copy, Debug)]
pub struct MapRegion {
    pub start: usize,
    pub end: usize,
    pub readable: bool,
}

/// Parses `/proc/self/maps` into sorted memory regions.
pub fn parse_proc_maps(text: &str) -> Vec<MapRegion> {
    let mut out = Vec::new();
    for line in text.lines() {
        let mut parts = line.split_whitespace();
        let Some(range) = parts.next() else {
            continue;
        };
        let Some(perms) = parts.next() else {
            continue;
        };
        let Some((start_s, end_s)) = range.split_once('-') else {
            continue;
        };
        let (Ok(start), Ok(end)) = (
            usize::from_str_radix(start_s, 16),
            usize::from_str_radix(end_s, 16),
        ) else {
            continue;
        };
        if end <= start {
            continue;
        }
        out.push(MapRegion {
            start,
            end,
            readable: perms.starts_with('r'),
        });
    }
    out
}

pub fn read_self_maps() -> Option<Vec<MapRegion>> {
    let mut text = String::new();
    File::open("/proc/self/maps")
        .ok()?
        .read_to_string(&mut text)
        .ok()?;
    Some(parse_proc_maps(&text))
}

/// Fault-safe read from the current process via `/proc/self/mem` (`pread` returns an I/O error
/// instead of `SIGSEGV` if a mapping changes concurrently).
pub fn safe_read(mem: &File, addr: usize, buf: &mut [u8]) -> bool {
    mem.read_exact_at(buf, addr as u64).is_ok()
}

/// Scans `/proc/self/maps` for a mapped Windows PE64 image matching `expected_timestamp` and
/// `expected_image_size`.
pub fn find_pe_image_base(expected_timestamp: u32, expected_image_size: u32) -> Option<usize> {
    let regions = read_self_maps()?;
    let mem = OpenOptions::new().read(true).open("/proc/self/mem").ok()?;
    let mut header = [0u8; 0x1000];

    for region in regions {
        if !region.readable || region.end - region.start < 0x200 {
            continue;
        }
        let read_len = header.len().min(region.end - region.start);
        let slice = &mut header[..read_len];
        if !safe_read(&mem, region.start, slice) {
            continue;
        }
        if matches_pe_header(slice, expected_timestamp, expected_image_size) {
            return Some(region.start);
        }
    }
    None
}

pub fn matches_pe_header(bytes: &[u8], expected_timestamp: u32, expected_image_size: u32) -> bool {
    if bytes.len() < 0x100 || &bytes[0..2] != b"MZ" {
        return false;
    }
    let e_lfanew = u32::from_le_bytes(bytes[0x3C..0x40].try_into().unwrap()) as usize;
    // PE signature (4) + COFF header (20) + OptionalHeader through SizeOfImage (offset 0x38 + 4)
    if e_lfanew > bytes.len().saturating_sub(4 + 20 + 0x3C) {
        return false;
    }
    if &bytes[e_lfanew..e_lfanew + 4] != b"PE\0\0" {
        return false;
    }
    let timestamp = u32::from_le_bytes(bytes[e_lfanew + 8..e_lfanew + 12].try_into().unwrap());
    let opt = e_lfanew + 24;
    let magic = u16::from_le_bytes(bytes[opt..opt + 2].try_into().unwrap());
    if magic != 0x20B {
        // Not PE32+ (x86-64)
        return false;
    }
    let size_of_image = u32::from_le_bytes(bytes[opt + 0x38..opt + 0x3C].try_into().unwrap());
    timestamp == expected_timestamp && size_of_image == expected_image_size
}

/// Allocates one RW page within ±1.5 GiB of `[range_start, range_end)` so a 5-byte `rel32` jump
/// from any hooked function in that range can reach it.
fn alloc_near_page(range_start: usize, range_end: usize) -> Option<*mut u8> {
    const MAX_REACH: usize = 0x5FFF_0000; // ~1.5 GiB (well within ±2 GiB rel32)
    let regions = read_self_maps()?;

    let min_addr = range_end.saturating_sub(MAX_REACH).max(0x10_0000);
    let max_addr = range_start.saturating_add(MAX_REACH).min(0x7FFF_FFFF_0000);
    if min_addr >= max_addr {
        return None;
    }

    let mut candidates = Vec::new();
    let mut cursor = min_addr & !(PAGE_SIZE - 1);

    for region in regions {
        if region.end <= cursor {
            continue;
        }
        if region.start > cursor && region.start - cursor >= PAGE_SIZE {
            let cand = cursor;
            if cand + PAGE_SIZE <= max_addr {
                candidates.push(cand);
            }
        }
        let next = (region.end + PAGE_SIZE - 1) & !(PAGE_SIZE - 1);
        if next > cursor {
            cursor = next;
        }
        if cursor >= max_addr {
            break;
        }
    }
    if cursor + PAGE_SIZE <= max_addr {
        candidates.push(cursor);
    }

    for cand in candidates {
        let ptr = unsafe {
            mmap(
                cand as *mut c_void,
                PAGE_SIZE,
                PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS,
                -1,
                0,
            )
        };
        if ptr == MAP_FAILED {
            continue;
        }
        let addr = ptr as usize;
        let in_reach_start = addr.abs_diff(range_start) <= 0x7000_0000;
        let in_reach_end = addr.abs_diff(range_end) <= 0x7000_0000;
        if in_reach_start && in_reach_end {
            return Some(ptr.cast::<u8>());
        }
        unsafe {
            let _ = munmap(ptr, PAGE_SIZE);
        }
    }
    None
}

fn page_protect(addr: usize, len: usize, prot: c_int) -> bool {
    let page_start = addr & !(PAGE_SIZE - 1);
    let page_end = (addr + len + PAGE_SIZE - 1) & !(PAGE_SIZE - 1);
    unsafe { mprotect(page_start as *mut c_void, page_end - page_start, prot) == 0 }
}

fn write_abs_jump(dst: &mut [u8], target: usize) {
    // ff 25 00 00 00 00 <u64 target>  (jmp qword ptr [rip + 0])
    dst[0..6].copy_from_slice(&[0xFF, 0x25, 0x00, 0x00, 0x00, 0x00]);
    dst[6..14].copy_from_slice(&(target as u64).to_le_bytes());
}

pub struct InstalledHook {
    pub target: usize,
    pub original_bytes: Vec<u8>,
}

pub struct DetourArena {
    page: *mut u8,
    cursor: usize,
    installed: Vec<InstalledHook>,
}

unsafe impl Send for DetourArena {}

impl DetourArena {
    pub fn new(range_start: usize, range_end: usize) -> Option<Self> {
        let page = alloc_near_page(range_start, range_end)?;
        Some(Self {
            page,
            cursor: 0,
            installed: Vec::new(),
        })
    }

    /// Stages a detour stub + original trampoline into the near arena (still RW) without patching
    /// `target` yet. Verifies `expected` bytes at `target` first.
    pub fn stage(
        &mut self,
        target: usize,
        expected: &[u8],
        detour: usize,
        orig_slot: &AtomicUsize,
    ) -> Result<usize, String> {
        if expected.len() < 5 || expected.len() > 32 {
            return Err("expected prologue length must be 5..=32".to_owned());
        }
        let current = unsafe { std::slice::from_raw_parts(target as *const u8, expected.len()) };
        if current != expected {
            return Err(format!(
                "prologue mismatch at {target:#x} (found {:02x?}, expected {:02x?})",
                current, expected
            ));
        }

        // Align cursor to 16 bytes for clean instruction fetch.
        self.cursor = (self.cursor + 15) & !15;
        let relay_len = 14;
        let tramp_len = expected.len() + 14;
        if self.cursor + relay_len + 2 + tramp_len > PAGE_SIZE {
            return Err("detour arena exhausted".to_owned());
        }

        let relay_addr = self.page as usize + self.cursor;
        let relay_slice =
            unsafe { std::slice::from_raw_parts_mut(self.page.add(self.cursor), relay_len) };
        write_abs_jump(relay_slice, detour);
        self.cursor += relay_len;

        self.cursor = (self.cursor + 15) & !15;
        let tramp_addr = self.page as usize + self.cursor;
        let tramp_slice =
            unsafe { std::slice::from_raw_parts_mut(self.page.add(self.cursor), tramp_len) };
        tramp_slice[..expected.len()].copy_from_slice(expected);
        write_abs_jump(&mut tramp_slice[expected.len()..], target + expected.len());
        self.cursor += tramp_len;

        // Publish original trampoline before the jump at `target` goes live.
        orig_slot.store(tramp_addr, Ordering::SeqCst);
        Ok(relay_addr)
    }

    /// Seals the near arena as RX and atomically writes the 5-byte relative jumps for every staged
    /// hook.
    pub fn seal_and_activate(&mut self, patches: &[(usize, &[u8], usize)]) -> Result<(), String> {
        if !page_protect(self.page as usize, PAGE_SIZE, PROT_READ | PROT_EXEC) {
            return Err("failed to seal detour arena as RX".to_owned());
        }
        fence(Ordering::SeqCst);

        for &(target, expected, relay_addr) in patches {
            let rel = (relay_addr as isize) - ((target + 5) as isize);
            let rel32 = i32::try_from(rel)
                .map_err(|_| format!("relay out of rel32 range for {target:#x} (delta={rel:#x})"))?;

            let mut patch = vec![0x90u8; expected.len()];
            patch[0] = 0xE9;
            patch[1..5].copy_from_slice(&rel32.to_le_bytes());

            if !page_protect(target, expected.len(), PROT_READ | PROT_WRITE | PROT_EXEC) {
                self.restore_all();
                return Err(format!("mprotect RWX failed at {target:#x}"));
            }
            unsafe {
                std::ptr::copy_nonoverlapping(patch.as_ptr(), target as *mut u8, patch.len());
            }
            fence(Ordering::SeqCst);
            let _ = page_protect(target, expected.len(), PROT_READ | PROT_EXEC);

            self.installed.push(InstalledHook {
                target,
                original_bytes: expected.to_vec(),
            });
        }
        Ok(())
    }

    pub fn restore_all(&mut self) {
        for hook in self.installed.drain(..) {
            if page_protect(
                hook.target,
                hook.original_bytes.len(),
                PROT_READ | PROT_WRITE | PROT_EXEC,
            ) {
                unsafe {
                    std::ptr::copy_nonoverlapping(
                        hook.original_bytes.as_ptr(),
                        hook.target as *mut u8,
                        hook.original_bytes.len(),
                    );
                }
                fence(Ordering::SeqCst);
                let _ = page_protect(hook.target, hook.original_bytes.len(), PROT_READ | PROT_EXEC);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_proc_maps_lines() {
        let sample = "\
140000000-14b06d000 r-xp 00000000 00:00 0 [game]\n\
7f0000000000-7f0000001000 ---p 00000000 00:00 0\n";
        let regions = parse_proc_maps(sample);
        assert_eq!(regions.len(), 2);
        assert_eq!(regions[0].start, 0x1_4000_0000);
        assert!(regions[0].readable);
        assert!(!regions[1].readable);
    }

    #[test]
    fn validates_pe64_fingerprint() {
        let mut pe = vec![0u8; 0x200];
        pe[0..2].copy_from_slice(b"MZ");
        pe[0x3C..0x40].copy_from_slice(&0x80u32.to_le_bytes());
        pe[0x80..0x84].copy_from_slice(b"PE\0\0");
        pe[0x88..0x8C].copy_from_slice(&0x6AF7_83D4u32.to_le_bytes());
        pe[0x98..0x9A].copy_from_slice(&0x020Bu16.to_le_bytes());
        pe[0x98 + 0x38..0x98 + 0x3C].copy_from_slice(&0x0B06_D000u32.to_le_bytes());

        assert!(matches_pe_header(&pe, 0x6AF7_83D4, 0x0B06_D000));
        assert!(!matches_pe_header(&pe, 0x1234_5678, 0x0B06_D000));
        assert!(!matches_pe_header(&pe, 0x6AF7_83D4, 0x0100_0000));
    }

    #[test]
    fn live_win64_detour_round_trip_and_restore() {
        // Synthetic Win64 function with the exact 6-byte prologue `56 57 48 83 ec 38`:
        //   push rsi; push rdi; sub rsp, 0x38
        //   mov rax, [rcx]; add rax, 10; mov [rcx], rax
        //   add rsp, 0x38; pop rdi; pop rsi; ret
        let fn_bytes: &[u8] = &[
            0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, // prologue (6 bytes)
            0x48, 0x8B, 0x01, // mov rax, [rcx]
            0x48, 0x83, 0xC0, 0x0A, // add rax, 10
            0x48, 0x89, 0x01, // mov [rcx], rax
            0x48, 0x83, 0xC4, 0x38, 0x5F, 0x5E, 0xC3, // epilogue
        ];

        let code_ptr = unsafe {
            mmap(
                std::ptr::null_mut(),
                PAGE_SIZE,
                PROT_READ | PROT_WRITE | PROT_EXEC,
                MAP_PRIVATE | MAP_ANONYMOUS,
                -1,
                0,
            )
        };
        assert_ne!(code_ptr, MAP_FAILED);
        let target = code_ptr as usize;
        unsafe {
            std::ptr::copy_nonoverlapping(fn_bytes.as_ptr(), code_ptr.cast::<u8>(), fn_bytes.len());
        }
        assert!(page_protect(target, PAGE_SIZE, PROT_READ | PROT_EXEC));

        static ORIG: AtomicUsize = AtomicUsize::new(0);
        static HITS: AtomicUsize = AtomicUsize::new(0);

        extern "win64" fn my_detour(val: *mut u64) {
            HITS.fetch_add(1, Ordering::SeqCst);
            unsafe { *val += 100 };
            let orig: unsafe extern "win64" fn(*mut u64) =
                unsafe { std::mem::transmute(ORIG.load(Ordering::Acquire)) };
            unsafe { orig(val) };
        }

        let target_fn: unsafe extern "win64" fn(*mut u64) = unsafe { std::mem::transmute(target) };

        let mut x = 5u64;
        unsafe { target_fn(&raw mut x) };
        assert_eq!(x, 15);
        assert_eq!(HITS.load(Ordering::SeqCst), 0);

        let prologue = &fn_bytes[..6];
        let mut arena = DetourArena::new(target, target + PAGE_SIZE).expect("near arena");
        let relay = arena
            .stage(target, prologue, my_detour as *const () as usize, &ORIG)
            .expect("stage");
        arena
            .seal_and_activate(&[(target, prologue, relay)])
            .expect("activate");

        let mut y = 5u64;
        unsafe { target_fn(&raw mut y) };
        assert_eq!(y, 115);
        assert_eq!(HITS.load(Ordering::SeqCst), 1);

        arena.restore_all();
        let mut z = 5u64;
        unsafe { target_fn(&raw mut z) };
        assert_eq!(z, 15);
        assert_eq!(HITS.load(Ordering::SeqCst), 1);

        unsafe {
            let _ = munmap(code_ptr, PAGE_SIZE);
        }
    }
}
