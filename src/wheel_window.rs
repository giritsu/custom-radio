// SPDX-License-Identifier: GPL-3.0-or-later
//! Raise the title's radio wheel list window from 30 to 112 entries (#128), as upstream
//! `wheel_window_hook` does. Without this hook the game's list view mixes slices past 30
//! entries, leaving room for only 7 extra stations.
use crate::{Services, services, title::HOOK_GATE};
use pengvin_mod::hooks::{Hooks, MemoryApi, Regs};
use std::sync::{
    OnceLock,
    atomic::{AtomicBool, AtomicUsize, Ordering},
};

const LIST_WINDOW_RVA: usize = 0x5ba9920;
const LIST_WINDOW_SIG: [u8; 10] = [0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x40];
const RADIO_RVA: usize = 0xab5cdf8;
const O_WHEEL: usize = 0x964;
const LIST_COUNT: usize = 0x128;
const LIST_WINDOW: usize = 0x218;
const WHEEL_WINDOW: u32 = 112;
const WHEEL_NO_HOOK: u32 = 30;
const WHEEL_STATIONS_NO_HOOK: u32 = 7;
const WHEEL_STATIONS_MAX: u32 = 89;

static BASE: AtomicUsize = AtomicUsize::new(0);
static HOOKED: AtomicBool = AtomicBool::new(false);
static MEMORY: OnceLock<MemoryApi> = OnceLock::new();

fn rd_u32(mem: &MemoryApi, addr: usize) -> Option<u32> {
    let mut bytes = [0u8; 4];
    unsafe { (mem.read)(addr, bytes.as_mut_ptr(), bytes.len()) }
        .then_some(u32::from_le_bytes(bytes))
}

fn rd_u64(mem: &MemoryApi, addr: usize) -> Option<u64> {
    let mut bytes = [0u8; 8];
    unsafe { (mem.read)(addr, bytes.as_mut_ptr(), bytes.len()) }
        .then_some(u64::from_le_bytes(bytes))
}

fn wr_u32(mem: &MemoryApi, addr: usize, value: u32) -> bool {
    unsafe { (mem.write)(addr, value.to_le_bytes().as_ptr(), 4) }
}

unsafe extern "C" fn before(_user: usize, regs: *mut Regs) {
    let Some(_life) = services::hook_guard() else {
        return;
    };
    if !HOOKED.load(Ordering::Acquire) {
        return;
    }
    let Some(mem) = MEMORY.get() else { return };
    let base = BASE.load(Ordering::Acquire);
    let regs = unsafe { &mut *regs };
    let view = regs.rcx as usize;
    if base == 0 || view == 0 {
        return;
    }
    let Some(radio) = rd_u64(mem, base + RADIO_RVA).map(|v| v as usize) else {
        return;
    };
    if radio == 0 {
        return;
    }
    let wheel = rd_u32(mem, radio + O_WHEEL).unwrap_or(0);
    if wheel <= WHEEL_NO_HOOK || wheel > WHEEL_WINDOW {
        return;
    }
    if rd_u32(mem, view + LIST_COUNT) != Some(wheel) {
        return;
    }
    if rd_u32(mem, view + LIST_WINDOW) == Some(WHEEL_NO_HOOK) {
        let _ = wr_u32(mem, view + LIST_WINDOW, WHEEL_WINDOW);
    }
    if regs.r8 as u32 == WHEEL_NO_HOOK {
        regs.r8 = WHEEL_WINDOW as u64;
    }
}

pub fn stage(s: &Services, hooks: &Hooks) -> bool {
    let base = s.host.base;
    let _ = MEMORY.set(s.memory);
    BASE.store(base, Ordering::Release);
    let installed = if s.matches(LIST_WINDOW_RVA, &LIST_WINDOW_SIG) {
        unsafe {
            hooks.stage_entry(
                base + LIST_WINDOW_RVA,
                &LIST_WINDOW_SIG,
                Some(before),
                None,
                0,
                Some(&HOOK_GATE),
            )
        }
    } else {
        s.host.log(
            "Custom Radio: wheel window signature unavailable; keeping the 30-entry wheel (7 extra stations)",
        );
        false
    };
    HOOKED.store(installed, Ordering::Release);
    if installed {
        s.host.log(
            "Custom Radio: radio wheel window raised to 112 entries (up to 89 extra stations)",
        );
    } else if s.matches(LIST_WINDOW_RVA, &LIST_WINDOW_SIG) {
        s.host.log(
            "Custom Radio: wheel window hook unavailable; keeping the 30-entry wheel (7 extra stations)",
        );
    }
    true
}

pub fn room() -> u32 {
    if HOOKED.load(Ordering::Acquire) {
        WHEEL_STATIONS_MAX
    } else {
        WHEEL_STATIONS_NO_HOOK
    }
}

pub fn shutdown() {
    HOOKED.store(false, Ordering::Release);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn without_the_title_hook_only_seven_extra_stations_fit() {
        assert_eq!(room(), 7);
    }
}
