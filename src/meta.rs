// SPDX-License-Identifier: GPL-3.0-or-later
//! Answer the title's audio metadata lookup for Custom Radio's station asset.
//!
//! `_CHANGE_ENTITY_RADIO_STATION` and the front-end resolve a station hash through
//! `0x4E7E0F0(store, hash, 0x36 /* RadioStationSettings */)`. The registry entry we
//! construct is not in the title's metadata store, so that lookup returns null and
//! the wheel treats our station as missing (it falls back to its "OFF" banner). We
//! hook the lookup and return the same asset pointer our station object carries at
//! `station + 0x360`; every other station and type goes to the title unchanged.
use crate::{
    SERVICES, Services,
    title::{HOOK_GATE, STATION_KEY},
};
use pengvin_mod::hooks::{Hooks, Regs};
use std::{
    cell::RefCell,
    sync::atomic::{AtomicU64, AtomicUsize, Ordering},
};

const LOOKUP: usize = 0x04e7e0f0;
const TYPE_RADIO_SETTINGS: u32 = 0x36;
// push rsi; push rdi; push rbx; sub rsp,20h; xor r9d,r9d; mov edi,r8d; mov rbx,rcx
pub const SIGNATURE: &[u8] = &[
    0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x20, 0x45, 0x31, 0xc9, 0x44, 0x89, 0xc7, 0x48, 0x89, 0xcb,
];
static SETTINGS: AtomicUsize = AtomicUsize::new(0);
static ANSWERED: AtomicU64 = AtomicU64::new(0);
static OTHER_TYPES: AtomicU64 = AtomicU64::new(0);
thread_local! { static REQUESTS: RefCell<Vec<bool>> = const { RefCell::new(Vec::new()) }; }

pub fn set_settings(pointer: usize) {
    SETTINGS.store(pointer, Ordering::Release);
}

pub fn validate(s: &Services) -> bool {
    s.matches(LOOKUP, SIGNATURE)
}

pub fn stage(s: &Services, hooks: &Hooks) -> bool {
    unsafe {
        // push rsi; push rdi; push rbx; sub rsp,20h (whole instructions).
        hooks.stage_entry(
            s.host.base + LOOKUP,
            &SIGNATURE[..7],
            Some(before),
            Some(after),
            0,
            Some(&HOOK_GATE),
        )
    }
}

unsafe extern "C" fn before(_user: usize, regs: *mut Regs) {
    let Some(_life) = crate::services::hook_guard() else {
        REQUESTS.with(|requests| requests.borrow_mut().push(false));
        return;
    };
    let regs = unsafe { &*regs };
    let hash = regs.rdx as u32;
    let kind = regs.r8 as u32;
    let ours = hash == STATION_KEY && kind == TYPE_RADIO_SETTINGS;
    if hash == STATION_KEY
        && !ours
        && OTHER_TYPES.fetch_add(1, Ordering::Relaxed) < 4
        && let Some(s) = SERVICES::get()
    {
        s.host.log(&format!(
            "Custom Radio: metadata lookup type {kind:x} for custom hash"
        ));
    }
    REQUESTS.with(|requests| requests.borrow_mut().push(ours));
}

unsafe extern "C" fn after(_user: usize, regs: *mut Regs) {
    let ours = REQUESTS.with(|requests| requests.borrow_mut().pop().unwrap_or(false));
    if !ours {
        return;
    }
    let Some(_life) = crate::services::hook_guard() else {
        return;
    };
    let settings = SETTINGS.load(Ordering::Acquire);
    if settings == 0 {
        return;
    }
    let regs = unsafe { &mut *regs };
    if regs.rax == 0 {
        regs.rax = settings as u64;
        if ANSWERED.fetch_add(1, Ordering::Relaxed) == 0
            && let Some(s) = SERVICES::get()
        {
            s.host.log(&format!(
                "Custom Radio: metadata lookup for station answered from {settings:x}"
            ));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use pengvin_mod::hooks::Regs;

    fn regs(hash: u32, kind: u32) -> Regs {
        let mut r = Regs::default();
        r.rdx = hash as u64;
        r.r8 = kind as u64;
        r
    }

    #[test]
    fn answers_only_custom_station_settings_and_leaves_other_results() {
        set_settings(0x123456);
        unsafe {
            let mut ours = regs(STATION_KEY, TYPE_RADIO_SETTINGS);
            before(0, &mut ours);
            ours.rax = 0;
            after(0, &mut ours);
            assert_eq!(ours.rax, 0x123456);

            let mut other_station = regs(STATION_KEY ^ 1, TYPE_RADIO_SETTINGS);
            before(0, &mut other_station);
            other_station.rax = 0;
            after(0, &mut other_station);
            assert_eq!(other_station.rax, 0);

            let mut other_type = regs(STATION_KEY, TYPE_RADIO_SETTINGS + 1);
            before(0, &mut other_type);
            other_type.rax = 0;
            after(0, &mut other_type);
            assert_eq!(other_type.rax, 0);

            let mut found = regs(STATION_KEY, TYPE_RADIO_SETTINGS);
            before(0, &mut found);
            found.rax = 0xabc;
            after(0, &mut found);
            assert_eq!(found.rax, 0xabc);
        }
        set_settings(0);
    }
}
