// SPDX-License-Identifier: GPL-3.0-or-later
//! Answer the title's audio metadata lookup for our station assets.
//!
//! `_CHANGE_ENTITY_RADIO_STATION` and the front-end resolve a station hash through
//! `0x4E7E0F0(store, hash, 0x36 /* RadioStationSettings */)`. The registry entries we
//! construct are not in the title's metadata store, so that lookup returns null and
//! the wheel treats our stations as missing (it falls back to its "OFF" banner). We
//! hook the lookup and return the same asset pointer each station object carries at
//! `station + 0x360`; every other station and type goes to the title unchanged.
use crate::{
    SERVICES, Services,
    title::{HOOK_GATE, STATION_KEY},
};
use pengvin_mod::hooks::{Hooks, Regs};
use std::{
    cell::RefCell,
    sync::atomic::{AtomicU32, AtomicU64, AtomicUsize, Ordering},
};

const LOOKUP: usize = 0x04e7e0f0;
const TYPE_RADIO_SETTINGS: u32 = 0x36;
pub const MAX_STATIONS: usize = 90;
// push rsi; push rdi; push rbx; sub rsp,20h; xor r9d,r9d; mov edi,r8d; mov rbx,rcx
pub const SIGNATURE: &[u8] = &[
    0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x20, 0x45, 0x31, 0xc9, 0x44, 0x89, 0xc7, 0x48, 0x89, 0xcb,
];
static HASHES: [AtomicU32; MAX_STATIONS] = [const { AtomicU32::new(0) }; MAX_STATIONS];
static SETTINGS: [AtomicUsize; MAX_STATIONS] = [const { AtomicUsize::new(0) }; MAX_STATIONS];
static COUNT: AtomicUsize = AtomicUsize::new(0);
static ANSWERED: AtomicU64 = AtomicU64::new(0);
static OTHER_TYPES: AtomicU64 = AtomicU64::new(0);
thread_local! { static REQUESTS: RefCell<Vec<Option<usize>>> = const { RefCell::new(Vec::new()) }; }

/// Custom's live settings pointer (kept as the single-station shorthand for tests).
#[cfg(test)]
pub fn set_settings(pointer: usize) {
    set_station_entries(&[(STATION_KEY, pointer)]);
}

/// Refreshes the live hash -> RadioStationSettings table from the controller clones.
pub fn set_station_entries(entries: &[(u32, usize)]) {
    let count = entries.len().min(MAX_STATIONS);
    let mut changed = COUNT.load(Ordering::Relaxed) != count;
    if !changed {
        for index in 0..count {
            if HASHES[index].load(Ordering::Relaxed) != entries[index].0
                || SETTINGS[index].load(Ordering::Relaxed) != entries[index].1
            {
                changed = true;
                break;
            }
        }
    }
    if !changed {
        return;
    }
    for index in 0..MAX_STATIONS {
        if index < count {
            HASHES[index].store(entries[index].0, Ordering::Relaxed);
            SETTINGS[index].store(entries[index].1, Ordering::Relaxed);
        } else {
            HASHES[index].store(0, Ordering::Relaxed);
            SETTINGS[index].store(0, Ordering::Relaxed);
        }
    }
    COUNT.store(count, Ordering::Release);
    crate::metadata::invalidate_station_cache();
}

/// True for Custom and every separate wheel station's hash.
pub fn is_custom_hash(hash: u32) -> bool {
    if hash == STATION_KEY {
        return true;
    }
    let count = COUNT.load(Ordering::Acquire);
    for index in 0..count.min(MAX_STATIONS) {
        if HASHES[index].load(Ordering::Relaxed) == hash {
            return true;
        }
    }
    false
}
fn next_count() -> usize {
    COUNT.load(Ordering::Acquire).min(MAX_STATIONS)
}
fn custom_settings(hash: u32) -> Option<usize> {
    let mut found = hash == STATION_KEY && next_count() == 0;
    let mut settings = 0usize;
    for index in 0..next_count() {
        if HASHES[index].load(Ordering::Relaxed) == hash {
            found = true;
            settings = SETTINGS[index].load(Ordering::Relaxed);
            break;
        }
    }
    if !found {
        return None;
    }
    if settings == 0 && hash == STATION_KEY {
        // Keep the legacy single-station fallback for a lookup before clones register.
        settings = SETTINGS[0].load(Ordering::Relaxed);
    }
    Some(settings)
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
        REQUESTS.with(|requests| requests.borrow_mut().push(None));
        return;
    };
    let regs = unsafe { &*regs };
    let hash = regs.rdx as u32;
    let kind = regs.r8 as u32;
    let custom = is_custom_hash(hash);
    let ours = custom && kind == TYPE_RADIO_SETTINGS;
    if custom
        && !ours
        && OTHER_TYPES.fetch_add(1, Ordering::Relaxed) < 4
        && let Some(s) = SERVICES::get()
    {
        s.host.log(&format!(
            "Custom Radio: metadata lookup type {kind:x} for custom hash"
        ));
    }
    REQUESTS.with(|requests| {
        requests
            .borrow_mut()
            .push(ours.then(|| custom_settings(hash).unwrap_or(0)))
    });
}

unsafe extern "C" fn after(_user: usize, regs: *mut Regs) {
    let Some(settings) = REQUESTS.with(|requests| requests.borrow_mut().pop().flatten()) else {
        return;
    };
    if settings == 0 {
        return;
    }
    let Some(_life) = crate::services::hook_guard() else {
        return;
    };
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

    static TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

    fn regs(hash: u32, kind: u32) -> Regs {
        let mut r = Regs::default();
        r.rdx = hash as u64;
        r.r8 = kind as u64;
        r
    }

    #[test]
    fn answers_only_custom_station_settings_and_leaves_other_results() {
        let _guard = TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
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

    #[test]
    fn answers_separate_station_hashes() {
        let _guard = TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        set_station_entries(&[(STATION_KEY, 0x1000), (0xAABBCCDD, 0x2000)]);
        unsafe {
            let mut extra = regs(0xAABBCCDD, TYPE_RADIO_SETTINGS);
            before(0, &mut extra);
            extra.rax = 0;
            after(0, &mut extra);
            assert_eq!(extra.rax, 0x2000);

            let mut custom = regs(STATION_KEY, TYPE_RADIO_SETTINGS);
            before(0, &mut custom);
            custom.rax = 0;
            after(0, &mut custom);
            assert_eq!(custom.rax, 0x1000);
        }
        assert!(is_custom_hash(0xAABBCCDD));
        assert!(!is_custom_hash(0xAABBCCDE));
        set_settings(0);
    }
}
