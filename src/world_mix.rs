//! Native PengVIn hooks for the title's station pickers (world genre mix).
use crate::{Services, backend, services, title::HOOK_GATE};
use pengvin_mod::hooks::{Hooks, MemoryApi, Regs};
use std::{
    cell::{Cell, RefCell},
    sync::{
        Mutex, OnceLock,
        atomic::{AtomicBool, AtomicI32, AtomicU32, AtomicU64, AtomicUsize, Ordering},
    },
};

const PICK_GENRE_RVA: usize = 0x195f6c0;
const PICK_LIST_RVA: usize = 0x7af4e0;
const BY_HASH_RVA: usize = 0x9c9040;
const PICK_GENRE_BYTES: [u8; 8] = [0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53];
const PICK_LIST_BYTES: [u8; 8] = [0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41];
const BY_HASH_BYTES: [u8; 9] = [0x56, 0x48, 0x83, 0xec, 0x20, 0x81, 0xfa, 0x68, 0x35];
const ANY_STATION_HASH: u32 = 0xebe23568;

// A car's pick of a station goes through this game function; it is hooked only to learn whose
// radio the pickers are choosing for (upstream world_mix.cpp, PR #137).
const TUNE_RVA: usize = 0x2432680;
const TUNE_BYTES: [u8; 9] = [0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x28];
const RADIO_RVA: usize = 0xab5cdf8;      // -> the game's radio object
const RADIO_YOUR_CAR: usize = 0xf90;     // in it: the vehicle you are in, driving or not
const EMITTER_OWNER: usize = 0x3e8;      // in a radio's emitter: the car or object it belongs to
const ENTITY_TYPE: usize = 0x30;
const ENTITY_FLAGS: usize = 0xe8;
const TYPE_VEHICLE: u8 = 2;
const OWNED_MASK: u32 = 0x380000;
const OWNED_MISSION: u32 = 0x180000;     // as IS_ENTITY_A_MISSION_ENTITY reads them
const MISSION_RUNNING_RVA: usize = 0x9e40e38;   // 1 while a mission runs (MISC::SET_MISSION_FLAG)
// Where a pick returns to when a script asked for it: the car command, and the same for an object and a place.
const SCRIPT_CAR_RVA: usize = 0x4c0e4e6;
const SCRIPT_OBJECT_RVA: usize = 0x4c0e493;
const SCRIPT_PLACE_RVA: usize = 0x4c0e59f;
const YOUR_CAR_HIDDEN_RVA: usize = 0x1905e26;   // your car was on a hidden station: another one for it
const MUD_CLUB_HASH: u32 = 0xfd094486;          // radio_mudclub, Thrillbilly Mud Club Radio
const ST_ASSET: usize = 0x360;                  // a station's asset pointer; its name hash is at asset + 8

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
static BASE: AtomicUsize = AtomicUsize::new(0);
static MEMORY: OnceLock<MemoryApi> = OnceLock::new();

// Whose radio the game is picking or tuning for (the tune hook records it for the pickers on the
// same thread, like upstream's WorldPick). Traffic, parked cars and places keep the world-mix
// chance; your car, a mission's car and a radio a script tunes keep the game's station.
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
struct WorldPick {
    script: bool,  // a mission script tunes this radio
    car: bool,     // a vehicle's radio (else a shop's, a bar's, a radio standing somewhere)
    yours: bool,   // the car you are in, driving or not
    mission: bool, // a mission is running, and a script created this car or took it over
}

impl WorldPick {
    fn stays(self) -> bool {
        self.script || (self.car && (self.yours || self.mission))
    }
}

thread_local! {
    // Capture volatile Win64 argument `rdx` and return address on entry so
    // the matching after-hook never reads clobbered post-call registers.
    static CALLS: RefCell<Vec<(u64, u64)>> = const { RefCell::new(Vec::new()) };
    static PICK_STACK: RefCell<Vec<WorldPick>> = const { RefCell::new(Vec::new()) };
    static CURRENT_PICK: Cell<WorldPick> = const {
        Cell::new(WorldPick {
            script: false,
            car: false,
            yours: false,
            mission: false,
        })
    };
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

fn rd(addr: usize, out: &mut [u8]) -> bool {
    match MEMORY.get() {
        Some(memory) => unsafe { (memory.read)(addr, out.as_mut_ptr(), out.len()) },
        None => false,
    }
}

fn rd_u8(addr: usize) -> Option<u8> {
    let mut bytes = [0u8; 1];
    rd(addr, &mut bytes).then_some(bytes[0])
}

fn rd_u32(addr: usize) -> Option<u32> {
    let mut bytes = [0u8; 4];
    rd(addr, &mut bytes).then_some(u32::from_le_bytes(bytes))
}

fn rd_u64(addr: usize) -> Option<u64> {
    let mut bytes = [0u8; 8];
    rd(addr, &mut bytes).then_some(u64::from_le_bytes(bytes))
}

// A station's name hash (the same route as controller.cpp's stationHash).
fn station_hash(station: u64) -> u32 {
    if station == 0 {
        return 0;
    }
    let Some(asset) = rd_u64((station as usize).wrapping_add(ST_ASSET)) else {
        return 0;
    };
    if asset == 0 {
        0
    } else {
        rd_u32((asset as usize).wrapping_add(8)).unwrap_or(0)
    }
}

fn current_pick() -> WorldPick {
    CURRENT_PICK.with(|pick| pick.get())
}

// Runs at entry to the car's station-tune function: remember whose radio it is for the pickers
// that run inside it (same thread), then restore the previous context after the call returns.
unsafe extern "C" fn before_tune(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    let base = BASE.load(Ordering::Acquire);
    let mut pick = WorldPick::default();
    if HOOKED.load(Ordering::Acquire) && base != 0 {
        pick.script = args.ret.wrapping_sub(base as u64) == SCRIPT_CAR_RVA as u64;
        let emitter = args.rcx as usize;
        if let Some(owner) = rd_u64(emitter.wrapping_add(EMITTER_OWNER)) {
            if owner != 0 && rd_u8((owner as usize).wrapping_add(ENTITY_TYPE)) == Some(TYPE_VEHICLE) {
                pick.car = true;
                if let Some(radio) = rd_u64(base.wrapping_add(RADIO_RVA)) {
                    pick.yours = radio != 0
                        && rd_u64((radio as usize).wrapping_add(RADIO_YOUR_CAR)) == Some(owner);
                }
                if let Some(flags) = rd_u32((owner as usize).wrapping_add(ENTITY_FLAGS)) {
                    pick.mission = (flags & OWNED_MASK) == OWNED_MISSION
                        && rd_u8(base.wrapping_add(MISSION_RUNNING_RVA))
                            .is_some_and(|running| running != 0);
                }
            }
        }
    }
    PICK_STACK.with(|stack| {
        let mut stack = stack.borrow_mut();
        if stack.len() >= 16 {
            stack.clear();
        }
        stack.push(current_pick());
    });
    CURRENT_PICK.with(|current| current.set(pick));
}

unsafe extern "C" fn after_tune(_user: usize, _regs: *mut Regs) {
    let previous = PICK_STACK.with(|stack| stack.borrow_mut().pop()).unwrap_or_default();
    CURRENT_PICK.with(|current| current.set(previous));
}

fn apply_policy(regs: *mut Regs, who: u64, what: u64, place: bool, whose: WorldPick) {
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
    // Your car, a mission's car and radios a script tunes keep the game's station (PR #137).
    if whose.stays() {
        return;
    }
    // Thrillbilly Mud Club Radio is the Mud Club race's own broadcast: it stays there too (#132).
    if station != custom && station_hash(station) == MUD_CLUB_HASH {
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
    apply_policy(regs, who, what, false, current_pick());
}

unsafe extern "C" fn after_list(_user: usize, regs: *mut Regs) {
    let (who, what) = pop_picker(regs);
    let mut whose = current_pick();
    let base = BASE.load(Ordering::Acquire);
    if base != 0 {
        let from = who.wrapping_sub(base as u64);
        if from == SCRIPT_OBJECT_RVA as u64 || from == SCRIPT_PLACE_RVA as u64 {
            whose.script = true;   // a script tunes a thing, person or place: the game's station stays
        }
        if from == YOUR_CAR_HIDDEN_RVA as u64 {
            whose.car = true;
            whose.yours = true;
        }
    }
    // A car picking from a station list uses car_share, not place_share (PR #137).
    apply_policy(regs, who, what, !whose.car, whose);
}

unsafe extern "C" fn after_hash(_user: usize, regs: *mut Regs) {
    let (who, what) = pop_picker(regs);
    if what as u32 != ANY_STATION_HASH {
        return;
    }
    apply_policy(regs, who, what, false, current_pick());
}

/// Validates all three title picker signatures and installs paired entry/return
/// hooks. A mismatch disables world-mix policy without rejecting the mod.
pub fn stage(services: &Services, hooks: &Hooks) -> bool {
    let base = services.host.base;
    let _ = MEMORY.set(services.memory);
    BASE.store(base, Ordering::Release);
    if !services.matches(PICK_GENRE_RVA, &PICK_GENRE_BYTES[..5])
        || !services.matches(PICK_LIST_RVA, &PICK_LIST_BYTES[..5])
        || !services.matches(BY_HASH_RVA, &BY_HASH_BYTES[..5])
        || !services.matches(TUNE_RVA, &TUNE_BYTES)
    {
        services.host.log(
            "Custom Radio: world station-picker signatures unavailable; world genre/share hooks stay off",
        );
        return true;
    }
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
    let tune = unsafe {
        hooks.stage_entry(
            base + TUNE_RVA,
            &TUNE_BYTES[..5],
            Some(before_tune),
            Some(after_tune),
            0,
            Some(&HOOK_GATE),
        )
    };
    if genre && list && by_hash && tune {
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
    BASE.store(0, Ordering::Release);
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

        // 4. Your car, a mission car and a script-tuned radio keep the game's station; traffic does not.
        MODE.store(MODE_ANY, Ordering::Release);
        SHARE.store(100, Ordering::Release);
        CAR_SHARE.store(-1, Ordering::Release);
        PLACE_SHARE.store(-1, Ordering::Release);
        let mut regs = Regs::default();
        regs.rax = 0x570C_0001;
        apply_policy(&mut regs as *mut Regs, 0x1000, 0x2000, false, WorldPick { script: true, ..WorldPick::default() });
        assert_eq!(regs.rax, 0x570C_0001);
        apply_policy(&mut regs as *mut Regs, 0x1000, 0x2000, false, WorldPick { car: true, yours: true, ..WorldPick::default() });
        assert_eq!(regs.rax, 0x570C_0001);
        apply_policy(&mut regs as *mut Regs, 0x1000, 0x2000, false, WorldPick { car: true, mission: true, ..WorldPick::default() });
        assert_eq!(regs.rax, 0x570C_0001);

        // 5. Mud Club's own broadcast stays for ordinary traffic; another station rolls to Custom.
        assert!(MEMORY
            .set(MemoryApi {
                read: fake_read,
                write: fake_write,
                is_readable: fake_readable,
                find_pattern: fake_pattern,
                call_win64: fake_call,
                title_tls_block: fake_tls,
                win32_tid: fake_tid,
            })
            .is_ok());
        regs.rax = 0x1000_0000;   // station hash MUD_CLUB_HASH
        apply_policy(&mut regs as *mut Regs, 0x1000, 0x2000, false, WorldPick { car: true, ..WorldPick::default() });
        assert_eq!(regs.rax, 0x1000_0000);
        regs.rax = 0x1100_0000;   // station hash 0x12345678
        apply_policy(&mut regs as *mut Regs, 0x1000, 0x2000, false, WorldPick { car: true, ..WorldPick::default() });
        assert_eq!(regs.rax, 0xCAFE_0001);

        shutdown();
    }

    unsafe extern "C" fn fake_read(addr: usize, out: *mut u8, len: usize) -> bool {
        let value: u64 = match (addr, len) {
            (0x1000_0360, 8) => 0x2000_0000,          // asset pointer of the Mud Club station
            (0x2000_0008, 4) => MUD_CLUB_HASH as u64,
            (0x1100_0360, 8) => 0x2100_0000,          // asset pointer of an ordinary station
            (0x2100_0008, 4) => 0x1234_5678,
            _ => return false,
        };
        let bytes = value.to_le_bytes();
        unsafe { std::ptr::copy_nonoverlapping(bytes.as_ptr(), out, len) };
        true
    }
    unsafe extern "C" fn fake_write(_addr: usize, _data: *const u8, _len: usize) -> bool {
        false
    }
    extern "C" fn fake_readable(_addr: usize, _len: usize) -> bool {
        false
    }
    unsafe extern "C" fn fake_pattern(_start: usize, _len: usize, _pattern: pengvin_mod::Utf8) -> usize {
        0
    }
    unsafe extern "C" fn fake_call(
        _func: usize,
        _args: *const u64,
        _count: usize,
        _out: *mut u64,
        _signal: *mut u32,
    ) -> bool {
        false
    }
    extern "C" fn fake_tls() -> usize {
        0
    }
    extern "C" fn fake_tid() -> u32 {
        0
    }

    #[test]
    fn world_pick_stays_only_for_own_mission_or_script_radios() {
        assert!(!WorldPick { car: true, ..WorldPick::default() }.stays());
        assert!(!WorldPick { mission: true, ..WorldPick::default() }.stays());
        assert!(WorldPick { car: true, yours: true, ..WorldPick::default() }.stays());
        assert!(WorldPick { car: true, mission: true, ..WorldPick::default() }.stays());
        assert!(WorldPick { script: true, ..WorldPick::default() }.stays());
    }
}
