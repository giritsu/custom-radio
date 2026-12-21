//! Native PengVIn after-hooks for the title's station pickers (world genre mix).
use crate::{Services, backend, services::LIFETIME};
use pengvin_mod::hooks::{Hooks, Regs};
use std::sync::{
    Mutex,
    atomic::{AtomicBool, AtomicI32, AtomicU32, AtomicU64, Ordering},
};

const PICK_GENRE_RVA: usize = 0x195f6c0;
const PICK_LIST_RVA: usize = 0x7af4e0;
const BY_HASH_RVA: usize = 0x9c9040;
const PICK_GENRE_BYTES: [u8; 8] = [0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53];
const PICK_LIST_BYTES: [u8; 8] = [0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41];
const BY_HASH_BYTES: [u8; 9] = [0x56, 0x48, 0x83, 0xec, 0x20, 0x81, 0xfa, 0x68, 0x35];
const ANY_STATION_HASH: u32 = 0xebe23568;

const MODE_GENRE: u32 = 0;
const MODE_NONE: u32 = 1;
const MODE_ANY: u32 = 2;

static HOOKED: AtomicBool = AtomicBool::new(false);
static MODE: AtomicU32 = AtomicU32::new(MODE_GENRE);
static SHARE: AtomicI32 = AtomicI32::new(0);
static CAR_SHARE: AtomicI32 = AtomicI32::new(-1);
static PLACE_SHARE: AtomicI32 = AtomicI32::new(-1);
static CUSTOM: AtomicU64 = AtomicU64::new(0);

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct Seen {
    key: u64,
    tick: u64,
    chosen: bool,
}
struct Roller {
    seen: [Seen; 64],
    rng: u64,
}
static ROLLER: Mutex<Roller> = Mutex::new(Roller {
    seen: [Seen {
        key: 0,
        tick: 0,
        chosen: false,
    }; 64],
    rng: 0x5deece66d,
});

fn mix64(mut value: u64) -> u64 {
    value = value.wrapping_add(0x9e3779b97f4a7c15);
    value = (value ^ (value >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
    value = (value ^ (value >> 27)).wrapping_mul(0x94d049bb133111eb);
    value ^ (value >> 31)
}

fn roll(key: u64, share: i32) -> bool {
    let now = backend::now();
    let mut roller = ROLLER.lock().unwrap_or_else(|e| e.into_inner());
    let mut oldest = 0usize;
    for index in 0..roller.seen.len() {
        let seen = &mut roller.seen[index];
        if seen.key == key && seen.tick != 0 && now.saturating_sub(seen.tick) < 2_000_000_000 {
            seen.tick = now;
            return seen.chosen;
        }
        if seen.tick < roller.seen[oldest].tick {
            oldest = index;
        }
    }
    roller.rng = mix64(roller.rng);
    let chosen = (roller.rng % 100) < share.clamp(0, 100) as u64;
    roller.seen[oldest] = Seen {
        key,
        tick: now,
        chosen,
    };
    chosen
}

fn share_for(place: bool) -> i32 {
    let value = if place {
        PLACE_SHARE.load(Ordering::Relaxed)
    } else {
        CAR_SHARE.load(Ordering::Relaxed)
    };
    if value < 0 {
        SHARE.load(Ordering::Relaxed)
    } else {
        value
    }
}

fn apply_policy(regs: *mut Regs, who: u64, what: u64, place: bool) {
    if !HOOKED.load(Ordering::Acquire) || LIFETIME.try_read().is_err() {
        return;
    }
    let mode = MODE.load(Ordering::Acquire);
    if mode == MODE_GENRE {
        return;
    }
    let custom = CUSTOM.load(Ordering::Relaxed);
    if custom == 0 {
        return;
    }
    let regs = unsafe { &mut *regs };
    let station = regs.rax;
    if station == 0 {
        return;
    }
    if mode == MODE_NONE {
        if station == custom {
            regs.rax = 0;
        }
        return;
    }
    if mode != MODE_ANY {
        return;
    }
    let share = share_for(place);
    if station == custom && share <= 0 {
        regs.rax = 0;
        return;
    }
    if station != custom && share <= 0 {
        return;
    }
    let key = mix64(who.wrapping_mul(31) ^ mix64(what) ^ mix64(station));
    let chosen = roll(key, share);
    if station == custom {
        if !chosen {
            regs.rax = 0;
        }
    } else if chosen {
        regs.rax = custom;
    }
}

unsafe extern "C" fn after_genre(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    apply_policy(regs, args.ret, args.rdx, false);
}

unsafe extern "C" fn after_list(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    apply_policy(regs, args.ret, args.rdx, true);
}

unsafe extern "C" fn after_hash(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    if args.rdx as u32 != ANY_STATION_HASH {
        return;
    }
    apply_policy(regs, args.ret, args.rdx, false);
}

/// Validates all three title picker signatures and installs return-only
/// after-hooks. A mismatch disables world-mix policy without rejecting the mod.
pub fn stage(services: &Services, hooks: &Hooks) -> bool {
    if !services.matches(PICK_GENRE_RVA, &PICK_GENRE_BYTES[..5])
        || !services.matches(PICK_LIST_RVA, &PICK_LIST_BYTES[..5])
        || !services.matches(BY_HASH_RVA, &BY_HASH_BYTES[..5])
    {
        services.host.log(
            "Custom Radio: world station-picker signatures unavailable; world genre/share hooks stay off",
        );
        return true;
    }
    let base = services.host.base;
    let genre = unsafe {
        hooks.stage_entry(
            base + PICK_GENRE_RVA,
            &PICK_GENRE_BYTES[..5],
            None,
            Some(after_genre),
            0,
            None,
        )
    };
    let list = unsafe {
        hooks.stage_entry(
            base + PICK_LIST_RVA,
            &PICK_LIST_BYTES[..5],
            None,
            Some(after_list),
            0,
            None,
        )
    };
    let by_hash = unsafe {
        hooks.stage_entry(
            base + BY_HASH_RVA,
            &BY_HASH_BYTES[..5],
            None,
            Some(after_hash),
            0,
            None,
        )
    };
    if genre && list && by_hash {
        HOOKED.store(true, Ordering::Release);
        services
            .host
            .log("Custom Radio: world station-picker hooks installed");
    } else {
        HOOKED.store(false, Ordering::Release);
        services.host.log(
            "Custom Radio: world station-picker hook installation failed; policy falls back to genre only",
        );
    }
    true
}

/// Refreshes live policy from the already-fetched native playback snapshot.
/// Safe to call from the script tick while game threads execute the after-hooks.
pub fn sync_playback(runtime: *mut std::ffi::c_void, playback: &backend::PlaybackInfo) {
    let pointer = runtime as usize;
    let mode = if playback.world_mode == 1 {
        MODE_NONE
    } else if playback.world_mode == 2 {
        MODE_ANY
    } else {
        MODE_GENRE
    };
    MODE.store(mode, Ordering::Release);
    SHARE.store(playback.world_share.clamp(0, 100), Ordering::Release);
    CAR_SHARE.store(
        if playback.car_share < 0 {
            -1
        } else {
            playback.car_share.min(100)
        },
        Ordering::Release,
    );
    PLACE_SHARE.store(
        if playback.place_share < 0 {
            -1
        } else {
            playback.place_share.min(100)
        },
        Ordering::Release,
    );
    CUSTOM.store(backend::station(pointer), Ordering::Release);
}

pub fn shutdown() {
    HOOKED.store(false, Ordering::Release);
    MODE.store(MODE_GENRE, Ordering::Release);
    CUSTOM.store(0, Ordering::Release);
}
