//! Native PengVIn hooks for the title's station pickers (world genre mix).
use crate::{Services, backend, services, title::HOOK_GATE};
use pengvin_mod::hooks::{Hooks, Regs};
use std::{
    cell::RefCell,
    sync::{
        Mutex,
        atomic::{AtomicBool, AtomicI32, AtomicU32, AtomicU64, Ordering},
    },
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
static FALLBACK_CAR: AtomicU64 = AtomicU64::new(0);
static FALLBACK_PLACE: AtomicU64 = AtomicU64::new(0);

thread_local! {
    // Capture volatile Win64 argument `rdx` and return address on entry so
    // the matching after-hook never reads clobbered post-call registers.
    static CALLS: RefCell<Vec<(u64, u64)>> = const { RefCell::new(Vec::new()) };
}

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

fn fallback_for(place: bool) -> u64 {
    let primary = if place {
        FALLBACK_PLACE.load(Ordering::Acquire)
    } else {
        FALLBACK_CAR.load(Ordering::Acquire)
    };
    if primary != 0 {
        return primary;
    }
    if place {
        FALLBACK_CAR.load(Ordering::Acquire)
    } else {
        FALLBACK_PLACE.load(Ordering::Acquire)
    }
}

fn record_fallback(place: bool, station: u64) {
    if place {
        FALLBACK_PLACE.store(station, Ordering::Release);
    } else {
        FALLBACK_CAR.store(station, Ordering::Release);
    }
}

fn apply_policy(regs: *mut Regs, who: u64, what: u64, place: bool) {
    if !HOOKED.load(Ordering::Acquire) {
        return;
    }
    let Some(_life) = services::hook_guard() else {
        return;
    };
    let custom = CUSTOM.load(Ordering::Acquire);
    let regs = unsafe { &mut *regs };
    let station = regs.rax;
    if station == 0 {
        return;
    }
    if custom != 0 && station != custom {
        record_fallback(place, station);
    }
    let mode = MODE.load(Ordering::Acquire);
    if mode == MODE_GENRE || custom == 0 {
        return;
    }
    if mode == MODE_NONE {
        if station == custom {
            // Substitute a real stock station instead of 0 (radio off / silence).
            let alt = fallback_for(place);
            if alt != 0 && alt != custom {
                regs.rax = alt;
            }
        }
        return;
    }
    if mode != MODE_ANY {
        return;
    }
    let share = share_for(place);
    if station == custom && share <= 0 {
        let alt = fallback_for(place);
        if alt != 0 && alt != custom {
            regs.rax = alt;
        }
        return;
    }
    if station != custom && share <= 0 {
        return;
    }
    let key = mix64(who.wrapping_mul(31) ^ mix64(what) ^ mix64(station));
    let chosen = roll(key, share);
    if station == custom {
        if !chosen {
            let alt = fallback_for(place);
            if alt != 0 && alt != custom {
                regs.rax = alt;
            }
        }
    } else if chosen {
        regs.rax = custom;
    }
}

unsafe extern "C" fn before_picker(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    CALLS.with(|calls| {
        let mut stack = calls.borrow_mut();
        if stack.len() >= 16 {
            stack.clear();
        }
        stack.push((args.ret, args.rdx));
    });
}

fn pop_picker(regs: *mut Regs) -> (u64, u64) {
    CALLS.with(|calls| calls.borrow_mut().pop()).unwrap_or_else(|| {
        let args = unsafe { &*regs };
        (args.ret, 0)
    })
}

unsafe extern "C" fn after_genre(_user: usize, regs: *mut Regs) {
    let (who, what) = pop_picker(regs);
    apply_policy(regs, who, what, false);
}

unsafe extern "C" fn after_list(_user: usize, regs: *mut Regs) {
    let (who, what) = pop_picker(regs);
    apply_policy(regs, who, what, true);
}

unsafe extern "C" fn after_hash(_user: usize, regs: *mut Regs) {
    let (who, what) = pop_picker(regs);
    if what as u32 != ANY_STATION_HASH {
        return;
    }
    apply_policy(regs, who, what, false);
}

/// Validates all three title picker signatures and installs paired entry/return
/// hooks. A mismatch disables world-mix policy without rejecting the mod.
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
            Some(before_picker),
            Some(after_genre),
            0,
            Some(&HOOK_GATE),
        )
    };
    let list = unsafe {
        hooks.stage_entry(
            base + PICK_LIST_RVA,
            &PICK_LIST_BYTES[..5],
            Some(before_picker),
            Some(after_list),
            0,
            Some(&HOOK_GATE),
        )
    };
    let by_hash = unsafe {
        hooks.stage_entry(
            base + BY_HASH_RVA,
            &BY_HASH_BYTES[..5],
            Some(before_picker),
            Some(after_hash),
            0,
            Some(&HOOK_GATE),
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
    let next_custom = backend::station(pointer);
    let prev_custom = CUSTOM.swap(next_custom, Ordering::AcqRel);
    if next_custom != prev_custom {
        FALLBACK_CAR.store(0, Ordering::Release);
        FALLBACK_PLACE.store(0, Ordering::Release);
    }
}

pub fn shutdown() {
    HOOKED.store(false, Ordering::Release);
    MODE.store(MODE_GENRE, Ordering::Release);
    CUSTOM.store(0, Ordering::Release);
    FALLBACK_CAR.store(0, Ordering::Release);
    FALLBACK_PLACE.store(0, Ordering::Release);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn before_picker_preserves_clobbered_rdx_and_substitutes_fallback_station() {
        HOOKED.store(true, Ordering::Release);
        MODE.store(MODE_NONE, Ordering::Release);
        CUSTOM.store(0xCAFE_0001, Ordering::Release);
        FALLBACK_CAR.store(0, Ordering::Release);
        FALLBACK_PLACE.store(0, Ordering::Release);

        unsafe {
            // 1. Observe a stock station so fallback is learned even when rdx is clobbered.
            let mut stock = Regs::default();
            stock.ret = 0x1000;
            stock.rdx = ANY_STATION_HASH as u64;
            before_picker(0, &mut stock);
            stock.rdx = 0xDEAD_BEEF; // clobbered by callee
            stock.rax = 0x570C_0001;
            after_hash(0, &mut stock);
            assert_eq!(stock.rax, 0x570C_0001);

            // 2. When Custom is returned in MODE_NONE, substitute the stock fallback (not 0).
            let mut rejected = Regs::default();
            rejected.ret = 0x1000;
            rejected.rdx = ANY_STATION_HASH as u64;
            before_picker(0, &mut rejected);
            rejected.rdx = 0x1234_5678; // clobbered by callee
            rejected.rax = 0xCAFE_0001;
            after_hash(0, &mut rejected);
            assert_eq!(rejected.rax, 0x570C_0001);

            // 3. Explicit station hash (not ANY_STATION_HASH) must be untouched.
            let mut explicit = Regs::default();
            explicit.ret = 0x1000;
            explicit.rdx = 0x1122_3344;
            before_picker(0, &mut explicit);
            explicit.rdx = ANY_STATION_HASH as u64; // even if clobbered to ANY_STATION_HASH!
            explicit.rax = 0xCAFE_0001;
            after_hash(0, &mut explicit);
            assert_eq!(explicit.rax, 0xCAFE_0001);
        }

        shutdown();
    }
}
