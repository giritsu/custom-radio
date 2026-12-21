// SPDX-License-Identifier: GPL-3.0-or-later
// Modified for Custom Radio on 2026-12-12.
//! Register and release the four native Settings callbacks and UI slots.

use std::sync::atomic::AtomicUsize;
pub(crate) fn detour(
    target: usize,
    _entry: &[u8],
    hook: usize,
    original: &AtomicUsize,
) -> Result<(), String> {
    crate::prepare(target, hook, original)
}

/// Reads a pointer-sized slot at `addr`.
///
/// # Safety
/// `addr` must be readable (inside the mapped executable).
pub(crate) unsafe fn read_slot(addr: usize) -> usize {
    unsafe { std::ptr::read_volatile(addr as *const usize) }
}

/// Writes a pointer-sized slot at `addr` (read-only pages are unprotected for the write).
///
/// # Safety
/// `addr` must be a pointer slot inside the mapped executable, written before other threads use it.
pub(crate) unsafe fn write_slot(addr: usize, value: usize) -> Result<(), String> {
    use windows_sys::Win32::System::Memory::{
        PAGE_PROTECTION_FLAGS, PAGE_READWRITE, VirtualProtect,
    };
    let mut old: PAGE_PROTECTION_FLAGS = 0;
    let size = std::mem::size_of::<usize>();
    if unsafe { VirtualProtect(addr as *const _, size, PAGE_READWRITE, &mut old) } == 0 {
        return Err(format!("VirtualProtect failed at {addr:#x}"));
    }
    let mut slots = SLOTS.lock().unwrap_or_else(|e| e.into_inner());
    let current = unsafe { read_slot(addr) };
    // Record only the first replacement of each of the four UI slots.
    if let Some(i) = slots.iter().position(|(p, _, _)| *p == addr) {
        if slots[i].1 == value {
            slots.remove(i);
        }
    } else {
        slots.push((addr, current, value));
    }
    unsafe { std::ptr::write_volatile(addr as *mut usize, value) };
    let mut ignored: PAGE_PROTECTION_FLAGS = 0;
    unsafe { VirtualProtect(addr as *const _, size, old, &mut ignored) };
    Ok(())
}

static SLOTS: std::sync::Mutex<Vec<(usize, usize, usize)>> = std::sync::Mutex::new(Vec::new());
pub(crate) fn restore() {
    let slots = std::mem::take(&mut *SLOTS.lock().unwrap_or_else(|e| e.into_inner()));
    for (addr, old, ours) in slots.into_iter().rev() {
        if unsafe { read_slot(addr) } == ours {
            let _ = unsafe { write_slot(addr, old) };
        }
    }
    SLOTS.lock().unwrap_or_else(|e| e.into_inner()).clear();
}
