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
const RADIO_RVA: usize = 0xab5cdf8; // -> the game's radio object
const RADIO_YOUR_CAR: usize = 0xf90; // in it: the vehicle you are in, driving or not
const EMITTER_OWNER: usize = 0x3e8; // in a radio's emitter: the car or object it belongs to
const ENTITY_TYPE: usize = 0x30;
const ENTITY_FLAGS: usize = 0xe8;
const TYPE_VEHICLE: u8 = 2;
const OWNED_MASK: u32 = 0x380000;
const OWNED_MISSION: u32 = 0x180000; // as IS_ENTITY_A_MISSION_ENTITY reads them
const MISSION_RUNNING_RVA: usize = 0x9e40e38; // 1 while a mission runs (MISC::SET_MISSION_FLAG)
// Where a pick returns to when a script asked for it: the car command, and the same for an object and a place.
const SCRIPT_CAR_RVA: usize = 0x4c0e4e6;
const SCRIPT_OBJECT_RVA: usize = 0x4c0e493;
const SCRIPT_PLACE_RVA: usize = 0x4c0e59f;
const YOUR_CAR_HIDDEN_RVA: usize = 0x1905e26; // your car was on a hidden station: another one for it
const MUD_CLUB_HASH: u32 = 0xfd094486; // radio_mudclub, Thrillbilly Mud Club Radio
const ST_ASSET: usize = 0x360; // a station's asset pointer; its name hash is at asset + 8
// Places with one fixed station (clubs, bars, shops): place_pick, its speakers and interiors (#146/#166).
const PLACE_RVA: usize = 0x7abb80;
const PLACE_BYTES: [u8; 9] = [0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x48];
const SPEAKER_RVA: usize = 0x892b10;
const SPEAKER_BYTES: [u8; 15] = [
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xec, 0xc8, 0x02, 0x00, 0x00,
];
const ROOM_RVA: usize = 0x896770;
const ROOM_BYTES: [u8; 14] = [
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0xc0, 0x02, 0x00, 0x00,
];
const PLACE_FIXED: usize = 0x26;
const PLACE_GENRE: usize = 0x2a;
const PLACE_LIST: usize = 0x2e;
// Where "station by hash" returns to when a script gives a place another station for a while.
const OVERRIDE_STATION_RVA: usize = 0x1976fa6;
const OVERRIDE_PLACE_RVA: usize = 0x4c0597a;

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
static PLACE_MUSIC: AtomicBool = AtomicBool::new(false);
static APP_SOURCE: AtomicBool = AtomicBool::new(false);
static APP_YOURS: AtomicBool = AtomicBool::new(false);
static CUSTOM_ON_WHEEL: AtomicBool = AtomicBool::new(true);
fn custom_pickable() -> bool {
    let on_wheel = CUSTOM_ON_WHEEL.load(Ordering::Relaxed);
    on_wheel && (!APP_SOURCE.load(Ordering::Relaxed) || APP_YOURS.load(Ordering::Relaxed))
}
const EXTRA_MAX: usize = 90;
#[derive(Clone, Copy)]
struct ExtraWorld {
    object: u64,
    hash: u32,
    mode: u32,
    share: i32,
    ready: bool,
}
const EMPTY_EXTRA: ExtraWorld = ExtraWorld {
    object: 0,
    hash: 0,
    mode: MODE_NONE,
    share: -1,
    ready: false,
};
#[derive(Clone, Copy)]
struct ExtraWorlds {
    count: usize,
    items: [ExtraWorld; EXTRA_MAX],
}
static EXTRA: Mutex<ExtraWorlds> = Mutex::new(ExtraWorlds {
    count: 0,
    items: [EMPTY_EXTRA; EXTRA_MAX],
});
fn extras_snapshot() -> ExtraWorlds {
    *EXTRA.lock().unwrap_or_else(|e| e.into_inner())
}
fn custom_ok() -> bool {
    let custom = CUSTOM.load(Ordering::Acquire);
    custom != 0 && custom_pickable()
}
fn ours_ready(station: u64, custom: u64, extras: &ExtraWorlds) -> bool {
    if station == 0 {
        return false;
    }
    if custom != 0 && station == custom {
        return custom_ok();
    }
    extras.items[..extras.count]
        .iter()
        .any(|e| e.object == station && e.ready)
}
fn any_available() -> bool {
    if custom_ok() {
        return true;
    }
    let extras = extras_snapshot();
    extras.items[..extras.count].iter().any(|e| e.ready)
}
const KEEP_MAX: usize = 32;
static KEEP: [AtomicU32; KEEP_MAX] = [const { AtomicU32::new(0) }; KEEP_MAX];
static KEEP_N: AtomicUsize = AtomicUsize::new(0);
static PLACE_ANSWERS: Mutex<Vec<(u64, u64)>> = Mutex::new(Vec::new());
static PLACES_SAID: Mutex<Vec<u64>> = Mutex::new(Vec::new());
static MEMORY: OnceLock<MemoryApi> = OnceLock::new();

/// The cloned station object the title is currently using for Custom (shared with beat hooks).
pub(crate) fn is_custom_station(station: u64) -> bool {
    station != 0 && station == CUSTOM.load(Ordering::Acquire)
}

// Whose radio the game is picking or tuning for (the tune hook records it for the pickers on the
// same thread, like upstream's WorldPick). Traffic, parked cars and places keep the world-mix
// chance; your car, a mission's car and a radio a script tunes keep the game's station.
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
struct WorldPick {
    script: bool,     // a mission script tunes this radio
    car: bool,        // a vehicle's radio (else a shop's, a bar's, a radio standing somewhere)
    yours: bool,      // the car you are in, driving or not
    mission: bool,    // a mission is running, and a script created this car or took it over
    open_place: bool, // a club/bar/shop whose fixed music place_music=1 may change (no mission running)
}

impl WorldPick {
    fn stays(self) -> bool {
        (self.script && !self.open_place) || (self.car && (self.yours || self.mission))
    }
}

#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
struct InPlace {
    on: bool,
    how: Option<&'static str>,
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
            open_place: false,
        })
    };
    static PLACE_STACK: RefCell<Vec<InPlace>> = const { RefCell::new(Vec::new()) };
    static CURRENT_PLACE: Cell<InPlace> = const {
        Cell::new(InPlace {
            on: false,
            how: None,
        })
    };
    static PLACE_CALLS: RefCell<Vec<(usize, usize)>> = const { RefCell::new(Vec::new()) };
    static SPEAKER_CALLS: RefCell<Vec<u32>> = const { RefCell::new(Vec::new()) };
    static ROOM_CALLS: RefCell<Vec<u32>> = const { RefCell::new(Vec::new()) };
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
            if owner != 0 && rd_u8((owner as usize).wrapping_add(ENTITY_TYPE)) == Some(TYPE_VEHICLE)
            {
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
    let previous = PICK_STACK
        .with(|stack| stack.borrow_mut().pop())
        .unwrap_or_default();
    CURRENT_PICK.with(|current| current.set(previous));
}

fn pick_key(who: u64, what: u64, station: u64) -> u64 {
    mix64(
        who.wrapping_mul(31)
            .wrapping_add(mix64(what))
            .wrapping_add(mix64(station)),
    )
}

// The mode applied to one pick, returning the station the game should use.
fn apply_station(station: u64, who: u64, what: u64, place: bool, whose: WorldPick) -> u64 {
    if !HOOKED.load(Ordering::Acquire) {
        return station;
    }
    if station == 0 {
        return station;
    }
    let custom = CUSTOM.load(Ordering::Acquire);
    let extras = extras_snapshot();
    // A game pick of one of our extra station clones: only keep it while that station is the one
    // playing through the shared feed (ready). Otherwise hand the radio a stock station again.
    let extra = extras.items[..extras.count]
        .iter()
        .find(|e| e.object != 0 && e.object == station)
        .copied();
    if let Some(e) = extra {
        if e.ready && e.mode != MODE_NONE {
            return station;
        }
        let alt = fallback_for(place);
        if alt != 0 && alt != station && !is_our_extra(alt, &extras) {
            return alt;
        }
        if custom != 0 && custom_ok() && custom != station {
            return custom;
        }
        return station;
    }
    let is_custom = custom != 0 && station == custom;
    // App-backed sources are one player, yours: other radios may only be handed Custom while
    // your own radio is playing it (PR #150). The same gate applies to hidden Custom.
    if is_custom && !custom_ok() {
        let alt = fallback_for(place);
        if alt != 0 && alt != custom && !is_our_extra(alt, &extras) {
            return alt;
        }
        return station;
    }
    let any_extra_ready = extras.items[..extras.count].iter().any(|e| e.ready);
    if !is_custom && custom == 0 && !any_extra_ready {
        return station;
    }
    if custom != 0 && !is_custom && !is_our_extra(station, &extras) {
        record_fallback(place, station);
    }
    // Your car, a mission's car and radios a script tunes keep the game's station (PR #137).
    if whose.stays() {
        return station;
    }
    let mode = MODE.load(Ordering::Acquire);
    // Thrillbilly Mud Club Radio is the Mud Club race's own broadcast: it stays there too (#132).
    if !is_custom && station_hash(station) == MUD_CLUB_HASH {
        return station;
    }
    if is_custom {
        if mode == MODE_GENRE {
            return station;
        }
        let share = share_for(place);
        if mode == MODE_NONE || share <= 0 {
            if mode == MODE_NONE || mode == MODE_ANY {
                let alt = fallback_for(place);
                if alt != 0 && alt != custom && !is_our_extra(alt, &extras) {
                    return alt;
                }
            }
            return station;
        }
        let key = pick_key(who, what, station);
        let chosen = roll(key, share);
        if !chosen {
            let alt = fallback_for(place);
            if alt != 0 && alt != custom && !is_our_extra(alt, &extras) {
                return alt;
            }
        }
        return station;
    }
    // A stock station: Custom (world mode any) and any ready extra station with world mode any
    // get their own roll. Custom keeps its original roll key so its behaviour is unchanged.
    let custom_share = share_for(place);
    if mode == MODE_ANY
        && custom_ok()
        && custom_share > 0
        && roll(pick_key(who, what, station), custom_share)
    {
        return custom;
    }
    for e in extras.items[..extras.count].iter() {
        if !e.ready
            || e.mode != MODE_ANY
            || e.share <= 0
            || e.object == 0
            || e.object == station
            || e.object == custom
        {
            continue;
        }
        let key = pick_key(who, what, station) ^ mix64(e.hash as u64);
        if roll(key, e.share) {
            return e.object;
        }
    }
    station
}

fn is_our_extra(station: u64, extras: &ExtraWorlds) -> bool {
    station != 0
        && extras.items[..extras.count]
            .iter()
            .any(|e| e.object == station)
}

fn apply_policy(regs: *mut Regs, who: u64, what: u64, place: bool, whose: WorldPick) {
    if !HOOKED.load(Ordering::Acquire) {
        return;
    }
    let Some(_life) = services::hook_guard() else {
        return;
    };
    let regs = unsafe { &mut *regs };
    regs.rax = apply_station(regs.rax, who, what, place, whose);
}

// A place may play what the mod picks although the game fixed its music: place_music=1 and no mission running.
fn places_open() -> bool {
    if !PLACE_MUSIC.load(Ordering::Relaxed) {
        return false;
    }
    let base = BASE.load(Ordering::Acquire);
    if base == 0 {
        return false;
    }
    rd_u8(base.wrapping_add(MISSION_RUNNING_RVA)) == Some(0)
}

fn kept(hash: u32) -> bool {
    if hash == 0 {
        return false;
    }
    let count = KEEP_N.load(Ordering::Acquire).min(KEEP_MAX);
    for index in 0..count {
        if KEEP[index].load(Ordering::Relaxed) == hash {
            return true;
        }
    }
    false
}

// One line per place and answer, so radio.log tells how each club and shop gets its music.
fn say_place(how: &str, id: u64, was: u32, now: u32, picked: bool) {
    if !crate::entry::logging_enabled() {
        return;
    }
    let key = mix64(
        id.wrapping_mul(31)
            .wrapping_add(mix64(((was as u64) << 32) | now as u64)),
    ) | 1;
    {
        let mut said = PLACES_SAID.lock().unwrap_or_else(|e| e.into_inner());
        if said.contains(&key) || said.len() >= 256 {
            return;
        }
        said.push(key);
    }
    let Some(s) = services::get() else { return };
    if picked {
        s.host
            .log(&format!("places: {how} {id:08X}: plays station {now:08X}"));
    } else if was == now {
        s.host
            .log(&format!("places: {how} {id:08X}: station {was:08X} stays"));
    } else {
        s.host.log(&format!(
            "places: {how} {id:08X}: station {was:08X} -> {now:08X}"
        ));
    }
}

// A place's own station (fixed by the game's data or by a script), and what it plays instead.
// The answer is kept for the session (#166): the game asks a speaker or an interior again and
// again, and a fresh roll each time could hand it another station.
fn place_pick(station: u64, who: u64, what: u64) -> u64 {
    if station == 0 || !places_open() || kept(station_hash(station)) {
        return station;
    }
    let Some(_life) = services::hook_guard() else {
        return station;
    };
    if !any_available() {
        return station;
    }
    let key = pick_key(who, what, station) | 1;
    {
        let mut answers = PLACE_ANSWERS.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(position) = answers.iter().position(|(k, _)| *k == key) {
            let was = answers[position].1;
            let custom = CUSTOM.load(Ordering::Acquire);
            let extras = extras_snapshot();
            let good = was == station || ours_ready(was, custom, &extras);
            if good {
                return was;
            }
            answers.swap_remove(position);
        }
    }
    let whose = WorldPick {
        open_place: true,
        ..WorldPick::default()
    };
    let now = apply_station(station, who, what, true, whose);
    let chosen = if now == 0 { station } else { now };
    {
        let mut answers = PLACE_ANSWERS.lock().unwrap_or_else(|e| e.into_inner());
        if answers.len() >= 512 {
            answers.remove(0);
        }
        answers.push((key, chosen));
    }
    chosen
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
    CALLS
        .with(|calls| calls.borrow_mut().pop())
        .unwrap_or_else(|| {
            let args = unsafe { &*regs };
            (args.ret, 0)
        })
}

fn enter_place() {
    let before = CURRENT_PLACE.with(|place| place.get());
    PLACE_STACK.with(|stack| {
        let mut stack = stack.borrow_mut();
        if stack.len() >= 16 {
            stack.clear();
        }
        stack.push(before);
    });
    CURRENT_PLACE.with(|place| {
        place.set(InPlace {
            on: true,
            how: None,
        })
    });
}

fn leave_place() -> InPlace {
    let done = CURRENT_PLACE.with(|place| place.get());
    let before = PLACE_STACK
        .with(|stack| stack.borrow_mut().pop())
        .unwrap_or_default();
    CURRENT_PLACE.with(|place| place.set(before));
    done
}

fn note_place_picker(how: &'static str) -> InPlace {
    CURRENT_PLACE.with(|place| {
        let current = place.get();
        if current.on && current.how.is_none() {
            let updated = InPlace {
                on: true,
                how: Some(how),
            };
            place.set(updated);
            updated
        } else {
            current
        }
    })
}

// Did the place command ask for this override (kOverridePlace, one call further up)? Scan the
// caller's stack for its return address; a miss only leaves the script's station in place.
fn override_of_a_place(regs: *mut Regs) -> bool {
    let base = BASE.load(Ordering::Acquire);
    if base == 0 {
        return false;
    }
    let target = (base as u64).wrapping_add(OVERRIDE_PLACE_RVA as u64);
    let rsp = unsafe { (*regs).rsp } as usize;
    if rsp < 0x10000 {
        return false;
    }
    for offset in (0..8192usize).step_by(8) {
        if let Some(value) = rd_u64(rsp.wrapping_add(offset)) {
            if value == target {
                return true;
            }
        }
    }
    false
}

unsafe extern "C" fn before_place(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    PLACE_CALLS.with(|calls| {
        let mut calls = calls.borrow_mut();
        if calls.len() >= 16 {
            calls.clear();
        }
        calls.push((args.rcx as usize, args.rdx as usize));
    });
    enter_place();
}

unsafe extern "C" fn after_place(_user: usize, regs: *mut Regs) {
    let _ = regs;
    let done = leave_place();
    let (out_ptr, settings) = PLACE_CALLS
        .with(|calls| calls.borrow_mut().pop())
        .unwrap_or((0, 0));
    if out_ptr == 0 {
        return;
    }
    let Some(st) = rd_u64(out_ptr) else { return };
    if st == 0 {
        return;
    }
    let was = station_hash(st);
    if let Some(how) = done.how {
        let offset = if how == "list" {
            PLACE_LIST
        } else {
            PLACE_GENRE
        };
        let id = rd_u32(settings.wrapping_add(offset)).unwrap_or(0) as u64;
        say_place(how, id, was, was, true);
        return;
    }
    let id = rd_u32(settings.wrapping_add(PLACE_FIXED)).unwrap_or(0) as u64;
    let now = place_pick(st, PLACE_RVA as u64, settings as u64);
    if now != st {
        if let Some(memory) = MEMORY.get() {
            let bytes = now.to_le_bytes();
            unsafe { (memory.write)(out_ptr, bytes.as_ptr(), 8) };
        }
    }
    say_place("fixed station", id, was, station_hash(now), false);
}

fn speaker_after(regs: *mut Regs, done: InPlace, id: u32, rva: usize, named: &str, picked: &str) {
    let regs = unsafe { &mut *regs };
    let st = regs.rax;
    if st == 0 {
        return;
    }
    let was = station_hash(st);
    if done.how.is_some() {
        say_place(picked, id as u64, was, was, true);
        return;
    }
    let now = place_pick(st, rva as u64, id as u64);
    say_place(named, id as u64, was, station_hash(now), false);
    regs.rax = now;
}

unsafe extern "C" fn before_speaker(_user: usize, regs: *mut Regs) {
    let id = unsafe { (*regs).rdx as u32 };
    SPEAKER_CALLS.with(|calls| {
        let mut calls = calls.borrow_mut();
        if calls.len() >= 16 {
            calls.clear();
        }
        calls.push(id);
    });
    enter_place();
}

unsafe extern "C" fn after_speaker(_user: usize, regs: *mut Regs) {
    let done = leave_place();
    let id = SPEAKER_CALLS
        .with(|calls| calls.borrow_mut().pop())
        .unwrap_or(0);
    speaker_after(
        regs,
        done,
        id,
        SPEAKER_RVA,
        "speaker",
        "speaker with a list",
    );
}

unsafe extern "C" fn before_room(_user: usize, regs: *mut Regs) {
    let id = unsafe { (*regs).rdx as u32 };
    ROOM_CALLS.with(|calls| {
        let mut calls = calls.borrow_mut();
        if calls.len() >= 16 {
            calls.clear();
        }
        calls.push(id);
    });
    enter_place();
}

unsafe extern "C" fn after_room(_user: usize, regs: *mut Regs) {
    let done = leave_place();
    let id = ROOM_CALLS
        .with(|calls| calls.borrow_mut().pop())
        .unwrap_or(0);
    speaker_after(regs, done, id, ROOM_RVA, "interior", "interior with a list");
}

unsafe extern "C" fn after_genre(_user: usize, regs: *mut Regs) {
    let (who, what) = pop_picker(regs);
    let in_place = note_place_picker("genre");
    apply_policy(regs, who, what, in_place.on, current_pick());
}

unsafe extern "C" fn after_list(_user: usize, regs: *mut Regs) {
    let (who, what) = pop_picker(regs);
    let in_place = note_place_picker("list");
    let mut whose = current_pick();
    let base = BASE.load(Ordering::Acquire);
    if base != 0 {
        let from = who.wrapping_sub(base as u64);
        if from == SCRIPT_PLACE_RVA as u64 {
            let st = unsafe { (*regs).rax };
            if st != 0 {
                let now = place_pick(st, SCRIPT_PLACE_RVA as u64, what);
                if now != st {
                    unsafe { (*regs).rax = now };
                }
                say_place(
                    "tuned by a script, list",
                    mix64(what),
                    station_hash(st),
                    station_hash(now),
                    false,
                );
            }
            return;
        }
        if from == SCRIPT_OBJECT_RVA as u64 {
            whose.script = true; // a script tunes a thing or a person: the game's station stays
        }
        if from == YOUR_CAR_HIDDEN_RVA as u64 {
            whose.car = true;
            whose.yours = true;
        }
    }
    // A car picking from a station list uses car_share, not place_share (PR #137).
    apply_policy(regs, who, what, in_place.on || !whose.car, whose);
}

unsafe extern "C" fn after_hash(_user: usize, regs: *mut Regs) {
    let (who, what) = pop_picker(regs);
    let hash = what & 0xffff_ffff;
    let st = unsafe { (*regs).rax };
    let base = BASE.load(Ordering::Acquire);
    if st != 0
        && hash != ANY_STATION_HASH as u64
        && base != 0
        && who.wrapping_sub(base as u64) == OVERRIDE_STATION_RVA as u64
        && override_of_a_place(regs)
    {
        let now = place_pick(st, OVERRIDE_PLACE_RVA as u64, hash);
        say_place(
            "another station by a script",
            hash,
            station_hash(st),
            station_hash(now),
            false,
        );
        unsafe { (*regs).rax = now };
        return;
    }
    if hash != ANY_STATION_HASH as u64 {
        return;
    }
    apply_policy(regs, who, hash, false, current_pick());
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
        let place_ok = if services.matches(PLACE_RVA, &PLACE_BYTES) {
            unsafe {
                hooks.stage_entry(
                    base + PLACE_RVA,
                    &PLACE_BYTES[..5],
                    Some(before_place),
                    Some(after_place),
                    0,
                    Some(&HOOK_GATE),
                )
            }
        } else {
            false
        };
        let speaker_ok = if services.matches(SPEAKER_RVA, &SPEAKER_BYTES) {
            unsafe {
                hooks.stage_entry(
                    base + SPEAKER_RVA,
                    &SPEAKER_BYTES[..5],
                    Some(before_speaker),
                    Some(after_speaker),
                    0,
                    Some(&HOOK_GATE),
                )
            }
        } else {
            false
        };
        let room_ok = if services.matches(ROOM_RVA, &ROOM_BYTES) {
            unsafe {
                hooks.stage_entry(
                    base + ROOM_RVA,
                    &ROOM_BYTES[..5],
                    Some(before_room),
                    Some(after_room),
                    0,
                    Some(&HOOK_GATE),
                )
            }
        } else {
            false
        };
        if place_ok || speaker_ok || room_ok {
            services.host.log(&format!(
                "Custom Radio: place music hooks (places {}, speakers {}, interiors {})",
                if place_ok { "ready" } else { "unavailable" },
                if speaker_ok { "ready" } else { "unavailable" },
                if room_ok { "ready" } else { "unavailable" },
            ));
        } else {
            services.host.log(
                "Custom Radio: place music hooks unavailable; clubs and shops keep their stations",
            );
        }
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
    PLACE_MUSIC.store(playback.place_music != 0, Ordering::Release);
    APP_SOURCE.store(playback.app_source != 0, Ordering::Release);
    APP_YOURS.store(playback.app_yours != 0, Ordering::Release);
    CUSTOM_ON_WHEEL.store(playback.show_custom != 0, Ordering::Release);
    {
        let mut extras = EXTRA.lock().unwrap_or_else(|e| e.into_inner());
        extras.count = (playback.extra_count as usize).min(EXTRA_MAX);
        for index in 0..EXTRA_MAX {
            extras.items[index] = ExtraWorld {
                object: playback.extra_objects[index],
                hash: playback.extra_hashes[index],
                mode: playback.extra_world_modes[index],
                share: playback.extra_world_shares[index],
                ready: playback.extra_world_ready[index] != 0,
            };
        }
    }
    let end = playback
        .place_keep
        .iter()
        .position(|&byte| byte == 0)
        .unwrap_or(playback.place_keep.len());
    if let Ok(text) = std::str::from_utf8(&playback.place_keep[..end]) {
        let mut count = 0usize;
        for token in text.split(|c: char| c == ',' || c.is_whitespace()) {
            if token.is_empty() {
                continue;
            }
            let hex = token
                .strip_prefix("0x")
                .or_else(|| token.strip_prefix("0X"))
                .unwrap_or(token);
            if let Ok(value) = u32::from_str_radix(hex, 16) {
                if value != 0 && count < KEEP_MAX {
                    KEEP[count].store(value, Ordering::Relaxed);
                    count += 1;
                }
            }
        }
        KEEP_N.store(count, Ordering::Release);
    }
    let next_custom = backend::station(pointer);
    let prev_custom = CUSTOM.swap(next_custom, Ordering::AcqRel);
    if next_custom != prev_custom {
        FALLBACK_CAR.store(0, Ordering::Release);
        FALLBACK_PLACE.store(0, Ordering::Release);
        PLACE_ANSWERS
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .clear();
    }
}

pub fn shutdown() {
    HOOKED.store(false, Ordering::Release);
    MODE.store(MODE_GENRE, Ordering::Release);
    CUSTOM.store(0, Ordering::Release);
    FALLBACK_CAR.store(0, Ordering::Release);
    FALLBACK_PLACE.store(0, Ordering::Release);
    BASE.store(0, Ordering::Release);
    PLACE_MUSIC.store(false, Ordering::Release);
    APP_SOURCE.store(false, Ordering::Release);
    APP_YOURS.store(false, Ordering::Release);
    CUSTOM_ON_WHEEL.store(true, Ordering::Release);
    if let Ok(mut extras) = EXTRA.lock() {
        extras.count = 0;
        extras.items = [EMPTY_EXTRA; EXTRA_MAX];
    }
    KEEP_N.store(0, Ordering::Release);
    PLACE_ANSWERS
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .clear();
    PLACES_SAID
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .clear();
}

#[cfg(test)]
mod tests {
    use super::*;

    static TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

    #[test]
    fn before_picker_preserves_clobbered_rdx_and_substitutes_fallback_station() {
        let _guard = TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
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
        apply_policy(
            &mut regs as *mut Regs,
            0x1000,
            0x2000,
            false,
            WorldPick {
                script: true,
                ..WorldPick::default()
            },
        );
        assert_eq!(regs.rax, 0x570C_0001);
        apply_policy(
            &mut regs as *mut Regs,
            0x1000,
            0x2000,
            false,
            WorldPick {
                car: true,
                yours: true,
                ..WorldPick::default()
            },
        );
        assert_eq!(regs.rax, 0x570C_0001);
        apply_policy(
            &mut regs as *mut Regs,
            0x1000,
            0x2000,
            false,
            WorldPick {
                car: true,
                mission: true,
                ..WorldPick::default()
            },
        );
        assert_eq!(regs.rax, 0x570C_0001);

        // 5. Mud Club's own broadcast stays for ordinary traffic; another station rolls to Custom.
        assert!(
            MEMORY
                .set(MemoryApi {
                    read: fake_read,
                    write: fake_write,
                    is_readable: fake_readable,
                    find_pattern: fake_pattern,
                    call_win64: fake_call,
                    title_tls_block: fake_tls,
                    win32_tid: fake_tid,
                })
                .is_ok()
        );
        regs.rax = 0x1000_0000; // station hash MUD_CLUB_HASH
        apply_policy(
            &mut regs as *mut Regs,
            0x1000,
            0x2000,
            false,
            WorldPick {
                car: true,
                ..WorldPick::default()
            },
        );
        assert_eq!(regs.rax, 0x1000_0000);
        regs.rax = 0x1100_0000; // station hash 0x12345678
        apply_policy(
            &mut regs as *mut Regs,
            0x1000,
            0x2000,
            false,
            WorldPick {
                car: true,
                ..WorldPick::default()
            },
        );
        assert_eq!(regs.rax, 0xCAFE_0001);

        // 6. Place music (#146/#166): a fixed place follows world_genre=any and keeps its answer.
        MODE.store(MODE_ANY, Ordering::Release);
        SHARE.store(100, Ordering::Release);
        PLACE_SHARE.store(-1, Ordering::Release);
        BASE.store(0x10_0000, Ordering::Release);
        PLACE_MUSIC.store(true, Ordering::Release);
        KEEP_N.store(0, Ordering::Release);
        MISSION_RUNNING.store(false, Ordering::SeqCst);
        PLACE_ANSWERS
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .clear();
        assert_eq!(
            place_pick(0x1100_0000, PLACE_RVA as u64, 0x2222),
            0xCAFE_0001
        );
        // With the answer cached, the place keeps it even if the general mode changed meanwhile.
        MODE.store(MODE_GENRE, Ordering::Release);
        assert_eq!(
            place_pick(0x1100_0000, PLACE_RVA as u64, 0x2222),
            0xCAFE_0001
        );
        PLACE_ANSWERS
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .clear();
        assert_eq!(
            place_pick(0x1100_0000, PLACE_RVA as u64, 0x2222),
            0x1100_0000
        );
        // Kept stations stay; missions keep their own music; place_music=0 leaves places alone.
        MODE.store(MODE_ANY, Ordering::Release);
        KEEP[0].store(0x1234_5678, Ordering::Relaxed);
        KEEP_N.store(1, Ordering::Release);
        assert_eq!(
            place_pick(0x1100_0000, PLACE_RVA as u64, 0x3333),
            0x1100_0000
        );
        KEEP_N.store(0, Ordering::Release);
        MISSION_RUNNING.store(true, Ordering::SeqCst);
        assert_eq!(
            place_pick(0x1100_0000, PLACE_RVA as u64, 0x3333),
            0x1100_0000
        );
        MISSION_RUNNING.store(false, Ordering::SeqCst);
        PLACE_MUSIC.store(false, Ordering::Release);
        assert_eq!(
            place_pick(0x1100_0000, PLACE_RVA as u64, 0x3333),
            0x1100_0000
        );

        shutdown();
    }

    static MISSION_RUNNING: AtomicBool = AtomicBool::new(false);

    unsafe extern "C" fn fake_read(addr: usize, out: *mut u8, len: usize) -> bool {
        let value: u64 = match (addr, len) {
            (0x1000_0360, 8) => 0x2000_0000, // asset pointer of the Mud Club station
            (0x2000_0008, 4) => MUD_CLUB_HASH as u64,
            (0x1100_0360, 8) => 0x2100_0000, // asset pointer of an ordinary station
            (0x2100_0008, 4) => 0x1234_5678,
            (a, 1) if a == 0x10_0000 + MISSION_RUNNING_RVA => {
                u64::from(MISSION_RUNNING.load(Ordering::SeqCst))
            }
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
    unsafe extern "C" fn fake_pattern(
        _start: usize,
        _len: usize,
        _pattern: pengvin_mod::Utf8,
    ) -> usize {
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
    fn app_station_is_only_offered_to_world_radios_while_listening() {
        let _guard = TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        HOOKED.store(true, Ordering::Release);
        CUSTOM.store(0xCAFE_0001, Ordering::Release);
        MODE.store(MODE_ANY, Ordering::Release);
        SHARE.store(100, Ordering::Release);
        CAR_SHARE.store(-1, Ordering::Release);
        PLACE_SHARE.store(-1, Ordering::Release);
        APP_SOURCE.store(true, Ordering::Release);
        APP_YOURS.store(false, Ordering::Release);
        let stock = 0x1100_0000u64;
        assert_eq!(
            apply_station(stock, 11, 22, false, WorldPick::default()),
            stock
        );
        APP_YOURS.store(true, Ordering::Release);
        assert_eq!(
            apply_station(stock, 33, 44, false, WorldPick::default()),
            0xCAFE_0001
        );
        APP_SOURCE.store(false, Ordering::Release);
        APP_YOURS.store(false, Ordering::Release);
        assert_eq!(
            apply_station(stock, 55, 66, false, WorldPick::default()),
            0xCAFE_0001
        );
        shutdown();
    }

    #[test]
    fn world_pick_stays_only_for_own_mission_or_script_radios() {
        assert!(
            !WorldPick {
                car: true,
                ..WorldPick::default()
            }
            .stays()
        );
        assert!(
            !WorldPick {
                mission: true,
                ..WorldPick::default()
            }
            .stays()
        );
        assert!(
            WorldPick {
                car: true,
                yours: true,
                ..WorldPick::default()
            }
            .stays()
        );
        assert!(
            WorldPick {
                car: true,
                mission: true,
                ..WorldPick::default()
            }
            .stays()
        );
        assert!(
            WorldPick {
                script: true,
                ..WorldPick::default()
            }
            .stays()
        );
        // A place opened by place_music may change even when a script tuned it.
        assert!(
            !WorldPick {
                script: true,
                open_place: true,
                ..WorldPick::default()
            }
            .stays()
        );
    }
}
