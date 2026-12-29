// SPDX-License-Identifier: GPL-3.0-or-later
//! Club lights and dancers follow Custom's music (#146).
//!
//! The game answers a track player's beat from marks stored with its songs and chooses a club's
//! light show and dancers' moves by the song's calm/normal/wild parts. Custom's player carries the
//! copied-from song's marks and parts, which mean nothing for your music. These optional hooks
//! replace them for Custom's player only: the beat and part come from `game_audio.cpp`'s beat
//! tracker and loudness part finder, fed from the music written into the game's audio ring.

use crate::{SERVICES, Services, title::HOOK_GATE};
use pengvin_mod::hooks::{Hooks, MemoryApi, Regs};
use std::{
    cell::RefCell,
    sync::{
        OnceLock,
        atomic::{AtomicBool, AtomicU64, Ordering},
    },
};

const PLAYER_VT_RVA: usize = 0x61da120;
const BEAT_RVA: usize = 0x4aefe0;
const BEAT_BYTES: [u8; 12] = [
    0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0xcb,
];
const UPDATE_RVA: usize = 0x126f60;
const UPDATE_BYTES: [u8; 11] = [
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x30,
];
const PART_RVA: usize = 0x317510;
const PART_BYTES: [u8; 11] = [
    0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x01, 0x48, 0x89, 0xce,
];
const ENERGY_RVA: usize = 0x1775b50;
const ENERGY_BYTES: [u8; 14] = [
    0x56, 0x57, 0x48, 0x83, 0xec, 0x28, 0x89, 0xd6, 0x8b, 0x51, 0x54, 0x83, 0xfa, 0x05,
];
const PARTFROM_RVA: usize = 0x8dc370;
const PARTFROM_BYTES: [u8; 9] = [0x56, 0x57, 0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0x01];
const GATE_RVA: usize = 0x4af040;
const GATE_PREFIX: [u8; 4] = [0xc5, 0xfa, 0x10, 0x05];

const MAX_STATIONS: usize = 90;
static MEMORY: OnceLock<MemoryApi> = OnceLock::new();
static BASE: AtomicU64 = AtomicU64::new(0);
static ENABLED: AtomicBool = AtomicBool::new(false);
static STATIONS: [AtomicU64; MAX_STATIONS] = [const { AtomicU64::new(0) }; MAX_STATIONS];
static STATION_COUNT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
static BPM_LOGGED: AtomicU64 = AtomicU64::new(0); // bit pattern of the last logged bpm
static LOGS: AtomicU64 = AtomicU64::new(0);

#[repr(C)]
#[derive(Clone, Copy)]
struct Part {
    from: i32,
    to: i32,
    kind: u32,
}

static PARTS: [Part; 4] = [
    Part {
        from: 0,
        to: i32::MAX,
        kind: 1,
    },
    Part {
        from: 1,
        to: i32::MAX,
        kind: 1,
    },
    Part {
        from: 2,
        to: i32::MAX,
        kind: 2,
    },
    Part {
        from: 3,
        to: i32::MAX,
        kind: 3,
    },
];

struct Beat {
    ok: bool,
    bpm: f32,
    next: f32,
    bar: i32,
}

unsafe extern "C" {
    fn game_feed_beat_now(bpm: *mut f32, next: *mut f32, bar: *mut i32) -> i32;
    fn game_feed_part_now() -> i32;
}

fn rd(addr: usize, out: &mut [u8]) -> bool {
    match MEMORY.get() {
        Some(memory) => unsafe { (memory.read)(addr, out.as_mut_ptr(), out.len()) },
        None => false,
    }
}
fn wr(addr: usize, data: &[u8]) -> bool {
    match MEMORY.get() {
        Some(memory) => unsafe { (memory.write)(addr, data.as_ptr(), data.len()) },
        None => false,
    }
}
fn rd_u32(addr: usize) -> Option<u32> {
    let mut bytes = [0u8; 4];
    rd(addr, &mut bytes).then_some(u32::from_le_bytes(bytes))
}
fn rd_u64(addr: usize) -> Option<u64> {
    let mut bytes = [0u8; 8];
    rd(addr, &mut bytes).then_some(u64::from_le_bytes(bytes))
}
fn wr_u32(addr: usize, value: u32) -> bool {
    wr(addr, &value.to_le_bytes())
}
fn wr_f32(addr: usize, value: f32) -> bool {
    wr(addr, &value.to_bits().to_le_bytes())
}
fn wr_i32(addr: usize, value: i32) -> bool {
    wr(addr, &value.to_le_bytes())
}

fn beat_now() -> Beat {
    let mut bpm = 0f32;
    let mut next = 0f32;
    let mut bar = 0i32;
    let ok = unsafe { game_feed_beat_now(&mut bpm, &mut next, &mut bar) } != 0;
    Beat { ok, bpm, next, bar }
}

fn log_tempo(b: Beat) {
    if !crate::entry::logging_enabled() || !b.ok {
        return;
    }
    let bits = b.bpm.to_bits() as u64;
    let previous = f32::from_bits(BPM_LOGGED.load(Ordering::Relaxed) as u32);
    if b.bpm > 0.0
        && (previous <= 0.0 || b.bpm > previous * 1.03 || b.bpm < previous * 0.97)
        && LOGS.fetch_add(1, Ordering::Relaxed) < 60
    {
        BPM_LOGGED.store(bits, Ordering::Relaxed);
        if let Some(s) = SERVICES::get() {
            s.host.log(&format!(
                "club lights: Custom: {:.1} beats per minute",
                b.bpm
            ));
        }
    }
}

// The track player plays one of our stations: vtable matches the title's player and its slot's
// station object is Custom's clone.
fn is_custom_player(player: u64) -> bool {
    let base = BASE.load(Ordering::Acquire) as usize;
    if player == 0 || base == 0 {
        return false;
    }
    let p = player as usize;
    if rd_u64(p) != Some((base + PLAYER_VT_RVA) as u64) {
        return false;
    }
    let Some(slot) = rd_u64(p.wrapping_add(0x78)) else {
        return false;
    };
    if slot == 0 {
        return false;
    }
    let Some(station) = rd_u64(slot as usize) else {
        return false;
    };
    if crate::world_mix::is_custom_station(station) {
        return true;
    }
    let count = STATION_COUNT.load(Ordering::Acquire).min(MAX_STATIONS);
    for index in 0..count {
        if STATIONS[index].load(Ordering::Relaxed) == station && station != 0 {
            return true;
        }
    }
    false
}
/// Live station clone objects (Custom and separate wheel stations) from the controller.
pub fn sync_stations(entries: &[u64]) {
    let count = entries.len().min(MAX_STATIONS);
    for index in 0..MAX_STATIONS {
        STATIONS[index].store(
            if index < count { entries[index] } else { 0 },
            Ordering::Relaxed,
        );
    }
    STATION_COUNT.store(count, Ordering::Release);
}

fn part_of(player: u64) -> u32 {
    if !ENABLED.load(Ordering::Relaxed) || !is_custom_player(player) {
        return 0;
    }
    unsafe { game_feed_part_now() }.clamp(1, 3) as u32
}

#[derive(Clone, Copy, Default)]
struct BeatCall {
    player: u64,
    next: u64,
    bpm: u64,
    beat: u64,
}
thread_local! {
    static BEAT_CALLS: RefCell<Vec<BeatCall>> = const { RefCell::new(Vec::new()) };
    static UPDATE_CALLS: RefCell<Vec<u64>> = const { RefCell::new(Vec::new()) };
    static PART_CALLS: RefCell<Vec<u64>> = const { RefCell::new(Vec::new()) };
    static ENERGY_CALLS: RefCell<Vec<u64>> = const { RefCell::new(Vec::new()) };
    static PARTFROM_CALLS: RefCell<Vec<u64>> = const { RefCell::new(Vec::new()) };
    static GATE_CALLS: RefCell<Vec<(u32, f32)>> = const { RefCell::new(Vec::new()) };
}

fn push_u64<T>(cell: &'static std::thread::LocalKey<RefCell<Vec<T>>>, value: T) {
    cell.with(|calls| {
        let mut calls = calls.borrow_mut();
        if calls.len() >= 16 {
            calls.clear();
        }
        calls.push(value);
    });
}
fn pop_u64(cell: &'static std::thread::LocalKey<RefCell<Vec<u64>>>) -> u64 {
    cell.with(|calls| calls.borrow_mut().pop().unwrap_or(0))
}

// ---- beat query: uint64 f(player, float* next, float* bpm, int* beat) --------------------
unsafe extern "C" fn beat_before(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    BEAT_CALLS.with(|calls| {
        let mut calls = calls.borrow_mut();
        if calls.len() >= 16 {
            calls.clear();
        }
        calls.push(BeatCall {
            player: args.rcx,
            next: args.rdx,
            bpm: args.r8,
            beat: args.r9,
        });
    });
}
unsafe extern "C" fn beat_after(_user: usize, regs: *mut Regs) {
    let call = BEAT_CALLS
        .with(|calls| calls.borrow_mut().pop())
        .unwrap_or_default();
    let _life = crate::services::hook_guard();
    if _life.is_none() || !ENABLED.load(Ordering::Relaxed) || !is_custom_player(call.player) {
        return;
    }
    let b = beat_now();
    let regs = unsafe { &mut *regs };
    if !b.ok {
        regs.rax = 0;
        return;
    }
    if call.next != 0 {
        wr_f32(call.next as usize, b.next);
    }
    if call.bpm != 0 {
        wr_f32(call.bpm as usize, b.bpm);
    }
    if call.beat != 0 {
        wr_i32(call.beat as usize, b.bar);
    }
    regs.rax = 1;
    log_tempo(b);
}

// ---- player update: dancers read tempo / next beat / beat of bar from the player itself ----
unsafe extern "C" fn update_before(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    push_u64(&UPDATE_CALLS, args.rcx);
}
unsafe extern "C" fn update_after(_user: usize, _regs: *mut Regs) {
    let p = pop_u64(&UPDATE_CALLS);
    let _life = crate::services::hook_guard();
    if _life.is_none() || !ENABLED.load(Ordering::Relaxed) || p == 0 {
        return;
    }
    let base = BASE.load(Ordering::Acquire) as usize;
    let p = p as usize;
    if rd_u64(p) != Some((base + PLAYER_VT_RVA) as u64) {
        return;
    }
    if rd_u32(p.wrapping_add(0x94)) != Some(2) {
        return;
    }
    let marks = rd_u32(p.wrapping_add(0xcc)).unwrap_or(0);
    if !is_custom_player(p as u64) {
        if marks == 0 {
            wr_u32(p.wrapping_add(0x360), 0);
        }
        return;
    }
    let b = beat_now();
    let tempo = if b.ok { b.bpm } else { 0.0 };
    if b.ok {
        wr_f32(p.wrapping_add(0x364), b.next);
        wr_i32(p.wrapping_add(0x36c), b.bar);
    }
    wr_f32(p.wrapping_add(0x360), tempo);
}

// ---- song parts: club light-show choice and dancer moves ---------------------------------
unsafe extern "C" fn part_before(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    push_u64(&PART_CALLS, args.rcx);
}
unsafe extern "C" fn part_after(_user: usize, regs: *mut Regs) {
    let p = pop_u64(&PART_CALLS);
    let _life = crate::services::hook_guard();
    if _life.is_none() {
        return;
    }
    let t = part_of(p) as usize;
    if t != 0 {
        let regs = unsafe { &mut *regs };
        regs.rax = &PARTS[t] as *const Part as u64;
    }
}
unsafe extern "C" fn energy_before(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    push_u64(&ENERGY_CALLS, args.rcx);
}
unsafe extern "C" fn energy_after(_user: usize, regs: *mut Regs) {
    let p = pop_u64(&ENERGY_CALLS);
    let _life = crate::services::hook_guard();
    if _life.is_none() {
        return;
    }
    let t = part_of(p);
    if t != 0 {
        let regs = unsafe { &mut *regs };
        regs.rax = (t - 1) as u64;
    }
}
unsafe extern "C" fn partfrom_before(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    push_u64(&PARTFROM_CALLS, args.rcx);
}
unsafe extern "C" fn partfrom_after(_user: usize, regs: *mut Regs) {
    let p = pop_u64(&PARTFROM_CALLS);
    let _life = crate::services::hook_guard();
    if _life.is_none() {
        return;
    }
    if part_of(p) != 0 {
        let regs = unsafe { &mut *regs };
        regs.rax = 0;
    }
}

// ---- "does this song have a beat?" gate (bool(uint32_t marks, float tempo)) ---------------
unsafe extern "C" fn gate_before(_user: usize, regs: *mut Regs) {
    let args = unsafe { &*regs };
    GATE_CALLS.with(|calls| {
        let mut calls = calls.borrow_mut();
        if calls.len() >= 16 {
            calls.clear();
        }
        calls.push((args.rcx as u32, args.xmm_f32(1)));
    });
}
unsafe extern "C" fn gate_after(_user: usize, regs: *mut Regs) {
    let (marks, tempo) = GATE_CALLS
        .with(|calls| calls.borrow_mut().pop())
        .unwrap_or((0, 0.0));
    let _life = crate::services::hook_guard();
    if _life.is_none() || !ENABLED.load(Ordering::Relaxed) {
        return;
    }
    let yes = tempo <= 220.0 && (marks != 0 || tempo >= 30.0);
    let regs = unsafe { &mut *regs };
    regs.rax = u64::from(yes);
}

pub fn stage(s: &Services, hooks: &Hooks) -> bool {
    let base = s.host.base;
    let _ = MEMORY.set(s.memory);
    BASE.store(base as u64, Ordering::Release);
    let beat_ok = s.matches(BEAT_RVA, &BEAT_BYTES)
        && unsafe {
            hooks.stage_entry(
                base + BEAT_RVA,
                &BEAT_BYTES,
                Some(beat_before),
                Some(beat_after),
                0,
                Some(&HOOK_GATE),
            )
        };
    let update_ok = s.matches(UPDATE_RVA, &UPDATE_BYTES)
        && unsafe {
            hooks.stage_entry(
                base + UPDATE_RVA,
                &UPDATE_BYTES,
                Some(update_before),
                Some(update_after),
                0,
                Some(&HOOK_GATE),
            )
        };
    let parts_ok = s.matches(PART_RVA, &PART_BYTES)
        && s.matches(ENERGY_RVA, &ENERGY_BYTES)
        && s.matches(PARTFROM_RVA, &PARTFROM_BYTES)
        && unsafe {
            hooks.stage_entry(
                base + PART_RVA,
                &PART_BYTES,
                Some(part_before),
                Some(part_after),
                0,
                Some(&HOOK_GATE),
            )
        }
        && unsafe {
            hooks.stage_entry(
                base + ENERGY_RVA,
                &ENERGY_BYTES,
                Some(energy_before),
                Some(energy_after),
                0,
                Some(&HOOK_GATE),
            )
        }
        && unsafe {
            hooks.stage_entry(
                base + PARTFROM_RVA,
                &PARTFROM_BYTES,
                Some(partfrom_before),
                Some(partfrom_after),
                0,
                Some(&HOOK_GATE),
            )
        };
    // The gate is a tiny leaf whose first instruction loads a constant through RIP-relative
    // addressing, so read its exact first instruction now and verify the opcode prefix.
    let gate_addr = base + GATE_RVA;
    let mut gate_expected = [0u8; 8];
    let gate_ok = s.read(gate_addr, &mut gate_expected)
        && gate_expected[..4] == GATE_PREFIX
        && unsafe {
            hooks.stage_entry(
                gate_addr,
                &gate_expected,
                Some(gate_before),
                Some(gate_after),
                0,
                Some(&HOOK_GATE),
            )
        };
    s.host.log(&format!(
        "Custom Radio: club beat hooks (beat {}, player update {}, song parts {}, beat gate {})",
        if beat_ok { "ready" } else { "unavailable" },
        if update_ok { "ready" } else { "unavailable" },
        if parts_ok { "ready" } else { "unavailable" },
        if gate_ok { "ready" } else { "unavailable" },
    ));
    true
}

pub fn sync_playback(playback: &crate::backend::PlaybackInfo) {
    ENABLED.store(playback.club_lights != 0, Ordering::Release);
}

pub fn shutdown() {
    ENABLED.store(false, Ordering::Release);
    BASE.store(0, Ordering::Release);
    STATION_COUNT.store(0, Ordering::Release);
}

#[cfg(test)]
mod tests {
    #[test]
    fn beat_gate_allows_our_markless_tempo_only_in_range() {
        let gate = |marks: u32, tempo: f32| tempo <= 220.0 && (marks != 0 || tempo >= 30.0);
        assert!(gate(0, 120.0));
        assert!(gate(0, 30.0));
        assert!(gate(0, 220.0));
        assert!(!gate(0, 0.0));
        assert!(!gate(0, 29.9));
        assert!(!gate(0, 220.1));
        assert!(gate(1, 100.0));
        assert!(gate(1, 0.0));
    }
}
