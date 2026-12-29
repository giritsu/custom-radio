// SPDX-License-Identifier: GPL-3.0-or-later
// Layout-refresh contracts from MetadataPreview.h / MetadataUiPass.h.
use crate::{
    LIFETIME, SERVICES, Services,
    backend::{Info, now, radio_on},
    title::HOOK_GATE,
};
use pengvin_mod::hooks::{Hooks, Regs};
use std::{
    cell::{Cell, RefCell},
    sync::{
        Mutex,
        atomic::{AtomicU64, Ordering},
    },
};
const MEDIA: u32 = 0xf73ec61a;
const SONG: u32 = 0x9809dd82;
const ARTIST: u32 = 0x9cd9cb41;
const TEXT: u32 = 0xb5a7cd47;
const RAW: u32 = 0x6844ca32;
// The radio wheel asks these native impls for the vehicle's playing track text. With
// game_sound Custom's copied station has a real game track (the long show); leaving its
// label visible lets the wheel overwrite our own song lines with the game's show text.
// Suppress the game's answer for entities tuned to Custom; refresh() keeps our lines.
const SONG_TEXT: usize = 0x4c0bbd0;
const ARTIST_TEXT: usize = 0x4c0bd00;
const STATION_OF: usize = 0x4c08790;
const SONG_PROLOGUE: [u8; 17] = [
    0x56, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0x49, 0x08, 0x48, 0x89, 0x44, 0x24,
    0x28,
];
const STATION_PROLOGUE: [u8; 8] = [0x56, 0x57, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x89];
static STATION_CACHE_GEN: AtomicU64 = AtomicU64::new(1);
thread_local! {
    static SONG_CUSTOM: Cell<bool> = const { Cell::new(false) };
    // Radio wheel song/artist queries arrive twice per frame for the same entity; cache
    // by entity (lo, hi) handle value (not the caller's stack pointer) and invalidate
    // whenever radio power/station state changes.
    static STATION_CACHE: Cell<(u64, u64, u64, u32, u64)> = const { Cell::new((0, 0, 0, 0, 0)) };
}
#[derive(Default, Clone, Copy)]
pub struct Hints {
    pub station: u32,
    pub prompt: u32,
    pub volume: u32,
    pub style_off: u32,
    pub label_at: u64,
    pub prompt_at: u64,
}
#[derive(Default)]
struct Ui {
    on_foot: bool,
    powered: bool,
    station: Vec<u8>,
    info: Info,
    hints: Hints,
}
static UI: Mutex<Ui> = Mutex::new(Ui {
    on_foot: false,
    powered: false,
    station: Vec::new(),
    info: Info {
        size: 0,
        abi: 0,
        title: [0; 512],
        artist: [0; 512],
        status: [0; 256],
        captured: 0,
        rendered: 0,
        underruns: 0,
        overruns: 0,
        routed: 0,
        playing: 0,
        artwork_revision: 0,
        source_media: 0,
    },
    hints: Hints {
        station: 0,
        prompt: 0,
        volume: 0,
        style_off: 0,
        label_at: 0,
        prompt_at: 0,
    },
});
thread_local! { static SETTING:Cell<bool>=const {Cell::new(false)}; }
struct WrittenText {
    context: usize,
    slots: usize,
    index: usize,
    widget: usize,
    original: Vec<u8>,
    value: Vec<u8>,
}
thread_local! {
    static WRITTEN: RefCell<[Option<WrittenText>; 3]> = const { RefCell::new([None, None, None]) };
}
unsafe extern "C" {
    fn sr_portable_prompt(text: *const u8) -> u32;
}
pub fn set_on_foot(on_foot: bool) {
    let mut ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    ui.on_foot = on_foot;
    if !on_foot {
        ui.hints = Hints::default();
    }
}
#[allow(dead_code)]
pub fn hints() -> Hints {
    UI.lock().unwrap_or_else(|e| e.into_inner()).hints
}
pub fn publish(info: Option<Info>, flags: u32) {
    let mut ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    let next_powered = radio_on(flags);
    if ui.powered != next_powered {
        ui.powered = next_powered;
        STATION_CACHE_GEN.fetch_add(1, Ordering::Release);
    }
    if let Some(info) = info {
        ui.info = info;
    }
}
pub fn set_station_name(name: &str) {
    let clean = crate::station_label::sanitize_name(name);
    let mut bytes = clean.into_bytes();
    bytes.push(0);
    let mut ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    if ui.station != bytes {
        ui.station = bytes;
    }
}
fn active_station_bytes(ui: &Ui) -> Vec<u8> {
    if ui.station.is_empty() {
        b"Custom Radio\0".to_vec()
    } else {
        ui.station.clone()
    }
}
/// Station hash list changed (separate stations registered/removed): cached entity lookups are stale.
pub fn invalidate_station_cache() {
    STATION_CACHE_GEN.fetch_add(1, Ordering::Release);
}

pub fn validate(s: &Services) -> bool {
    [
        (
            0x530d5e0,
            &[0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b][..],
        ),
        (
            0x530d3f2,
            &[0x48, 0x89, 0xf1, 0xe8, 0xe6, 0x01, 0x00, 0x00][..],
        ),
        (
            0x530d61d,
            &[
                0x48, 0x8b, 0x86, 0xe8, 0x12, 0x00, 0x00, 0x48, 0x8b, 0x0c, 0xf8,
            ][..],
        ),
        (
            0x22b8850,
            &[
                0x56, 0x48, 0x83, 0xec, 0x30, 0x8b, 0x02, 0x3d, 0x31, 0xca, 0x44, 0x68,
            ][..],
        ),
        (
            0xb84d20,
            &[
                0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xce, 0xe8, 0x23, 0x03, 0, 0,
            ][..],
        ),
    ]
    .iter()
    .all(|(r, b)| s.matches(*r, b))
        && s.ptr(s.host.base + 0x61a2c90 + 0x168) == Some(s.host.base + 0x22b8850)
}
pub fn stage(s: &Services, hooks: &Hooks) -> bool {
    // Seven bytes are whole, position-independent instructions: push rsi/rdi/rbx; sub rsp,32.
    let widgets = unsafe {
        hooks.stage_entry(
            s.host.base + 0x530d5e0,
            &[0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x20],
            Some(layout),
            None,
            0,
            Some(&HOOK_GATE),
        ) && hooks.stage_entry(
            s.host.base + 0x22b8850,
            &[0x56, 0x48, 0x83, 0xec, 0x30],
            Some(observe_update),
            None,
            0,
            Some(&HOOK_GATE),
        )
    };
    if !widgets {
        return false;
    }
    if s.matches(SONG_TEXT, &SONG_PROLOGUE)
        && s.matches(ARTIST_TEXT, &SONG_PROLOGUE)
        && s.matches(STATION_OF, &STATION_PROLOGUE)
    {
        let song_hooks = unsafe {
            hooks.stage_entry(
                s.host.base + SONG_TEXT,
                &SONG_PROLOGUE,
                Some(song_before),
                Some(song_after),
                0,
                Some(&HOOK_GATE),
            ) && hooks.stage_entry(
                s.host.base + ARTIST_TEXT,
                &SONG_PROLOGUE,
                Some(song_before),
                Some(song_after),
                0,
                Some(&HOOK_GATE),
            )
        };
        if song_hooks {
            s.host.log("Custom Radio: radio song-text hooks installed");
        } else {
            s.host.log(
                "Custom Radio: radio song-text hooks unavailable; game track text may overwrite the wheel",
            );
        }
    } else {
        s.host.log(
            "Custom Radio: radio song-text functions not where expected; game track text stays on Custom",
        );
    }
    true
}
fn song_entity_station(s: &Services, entity: usize) -> u32 {
    if entity == 0 {
        return 0;
    }
    let mut station: u32 = 0;
    let args = [&mut station as *mut u32 as u64, entity as u64];
    let mut result = 0u64;
    let mut signal = 0u32;
    if unsafe {
        (s.memory.call_win64)(
            s.host.base + STATION_OF,
            args.as_ptr(),
            2,
            &mut result,
            &mut signal,
        )
    } && crate::meta::is_custom_hash(station)
    {
        station
    } else {
        0
    }
}
fn cached_custom(s: &Services, entity: usize, at: u64) -> bool {
    let (Some(lo), Some(hi)) = (s.u64(entity), s.u64(entity + 8)) else {
        return false;
    };
    let cache_gen = STATION_CACHE_GEN.load(Ordering::Acquire);
    let (c_lo, c_hi, c_gen, c_station, c_at) = STATION_CACHE.with(|cache| cache.get());
    if c_lo == lo
        && c_hi == hi
        && c_gen == cache_gen
        && at.saturating_sub(c_at) <= 25_000_000
    {
        return c_station != 0;
    }
    let station = song_entity_station(s, entity);
    STATION_CACHE.with(|cache| cache.set((lo, hi, cache_gen, station, at)));
    station != 0
}
unsafe extern "C" fn song_before(_user: usize, regs: *mut Regs) {
    let Some(_life) = crate::services::hook_guard() else {
        SONG_CUSTOM.with(|value| value.set(false));
        return;
    };
    let regs = unsafe { &*regs };
    let entity = regs.rcx as usize;
    let mut custom = false;
    if entity != 0 {
        let at = now();
        custom = SERVICES::get().is_some_and(|s| cached_custom(s, entity, at));
    }
    SONG_CUSTOM.with(|value| value.set(custom));
}
unsafe extern "C" fn song_after(_user: usize, regs: *mut Regs) {
    let custom = SONG_CUSTOM.with(|value| value.replace(false));
    if custom {
        let Some(_life) = crate::services::hook_guard() else {
            return;
        };
        let regs = unsafe { &mut *regs };
        regs.rax = 0;
    }
}
fn text(s: &Services, widget: usize) -> Option<Vec<u8>> {
    let p = s.u64(widget + 0x190)? as usize;
    if p == 0 {
        return Some(vec![0]);
    }
    let mut out = Vec::new();
    for i in 0..512 {
        let b = s.u8(p + i)?;
        out.push(b);
        if b == 0 {
            return Some(out);
        }
    }
    None
}
fn name(s: &Services, widget: usize) -> Option<u32> {
    if s.ptr(widget)? != s.host.base + 0x61a2c90 || s.u32(widget + 0x80)? != 0x2c790e9c {
        return None;
    }
    s.u32(widget + 0x134)
}
fn ours_with(text: &[u8], station: &[u8]) -> bool {
    let expected = station.strip_suffix(&[0]).unwrap_or(station);
    text.strip_suffix(&[0]).is_some_and(|t| {
        (!expected.is_empty() && t.eq_ignore_ascii_case(expected))
            || t.eq_ignore_ascii_case(b"Custom")
            || t.eq_ignore_ascii_case(b"Custom Radio")
            || t.eq_ignore_ascii_case(b"Spotify")
            || t.eq_ignore_ascii_case(b"Spotify Radio")
    })
}
#[cfg(test)]
fn ours(text: &[u8]) -> bool {
    ours_with(text, b"Custom Radio\0")
}
fn registry(s: &Services, context: usize) -> Option<(usize, usize)> {
    let count = s.u32(context + 0x12e4)? as usize;
    if count == 0 || count > 4096 {
        return None;
    }
    Some((s.ptr(context + 0x12e8)?, count))
}
fn live(s: &Services, context: usize, index: usize, expected: u32) -> Option<usize> {
    let (slots, count) = registry(s, context)?;
    if index >= count {
        return None;
    }
    let widget = s.ptr(slots + index * 8)?;
    (name(s, widget)? == expected && s.u32(widget + 0x130)? as usize == index).then_some(widget)
}
fn bounded(value: &[u8]) -> Vec<u8> {
    let end = value.iter().position(|b| *b == 0).unwrap_or(value.len());
    let mut end = end.min(191);
    while end > 0 && end < value.len() && value[end] & 0xc0 == 0x80 {
        end -= 1
    }
    let mut v = value[..end].to_vec();
    v.push(0);
    v
}
fn owned(s: &Services, context: usize, label: usize, station: &[u8]) -> bool {
    crate::wheel::selected(s, context).unwrap_or_else(|| {
        live(s, context, label, MEDIA)
            .and_then(|w| text(s, w))
            .is_some_and(|v| ours_with(&v, station))
    })
}
fn bind(
    s: &Services,
    context: usize,
    label: usize,
    index: usize,
    expected: u32,
    value: &[u8],
    station: &[u8],
) -> Option<()> {
    if !owned(s, context, label, station) {
        return None;
    }
    let widget = live(s, context, index, expected)?;
    let original = text(s, widget)?;
    if original.as_slice() == value {
        return Some(());
    }
    s.call(0x22b8850, &[widget as u64, &TEXT as *const _ as u64])?;
    if live(s, context, index, expected)? != widget || !owned(s, context, label, station) {
        return None;
    }
    s.call(0xb84d20, &[widget as u64, value.as_ptr() as u64])?;
    if live(s, context, index, expected)? != widget {
        return None;
    }
    if let Some(field) = [MEDIA, SONG, ARTIST].iter().position(|n| *n == expected) {
        let (slots, _) = registry(s, context)?;
        WRITTEN.with(|written| {
            let mut written = written.borrow_mut();
            let original = match written[field].take() {
                Some(previous)
                    if previous.context == context
                        && previous.slots == slots
                        && previous.index == index
                        && previous.widget == widget
                        && previous.value == original =>
                {
                    previous.original
                }
                _ => original,
            };
            written[field] = Some(WrittenText {
                context,
                slots,
                index,
                widget,
                original,
                value: value.to_vec(),
            });
        });
    }
    s.call(0x22b8850, &[widget as u64, &RAW as *const _ as u64])?;
    Some(())
}
fn clear_written(s: &Services, context: usize, label: usize, station: &[u8]) {
    let written = WRITTEN.with(|w| std::mem::take(&mut *w.borrow_mut()));
    for (entry, expected) in written.into_iter().zip([MEDIA, SONG, ARTIST]) {
        let Some(entry) = entry else { continue };
        // The title can leave track fields untouched while its radio is off.
        // Remove only our last value in the same live field, never newer native
        // metadata or a replacement widget. Restore the native station label
        // (usually "OFF"); discard Spotify's track data rather than restoring
        // an old song belonging to another station. OFF is shared native state,
        // not track data: the title may reuse it without rewriting the field.
        if entry.context != context
            || registry(s, context).map(|r| r.0) != Some(entry.slots)
            || live(s, context, entry.index, expected) != Some(entry.widget)
            || text(s, entry.widget).as_deref() != Some(entry.value.as_slice())
            || owned(s, context, label, station)
            || (expected == SONG && entry.value == b"OFF\0")
        {
            continue;
        }
        let value = if expected == MEDIA {
            entry.original.as_slice()
        } else {
            b" \0"
        };
        if s.call(0xb84d20, &[entry.widget as u64, value.as_ptr() as u64])
            .is_some()
            && live(s, context, entry.index, expected) == Some(entry.widget)
        {
            let _ = s.call(0x22b8850, &[entry.widget as u64, &RAW as *const _ as u64]);
        }
    }
}
fn refresh(s: &Services, context: usize) -> Option<()> {
    let (slots, count) = registry(s, context)?;
    let (info, powered, station) = {
        let ui = UI.try_lock().ok()?;
        (ui.info.clone(), ui.powered, active_station_bytes(&ui))
    };
    let Some(fields) = crate::wheel::fields(s, context, slots, count) else {
        return Some(());
    };
    let mut hint = Hints::default();
    let now = now() / 1_000_000;
    // Only prompt widgets need a scan; radio text indices are cached and revalidated.
    if UI.try_lock().ok()?.on_foot {
        for index in 0..count {
            let Some(widget) = s.ptr(slots + index * 8) else {
                continue;
            };
            if name(s, widget).is_none() {
                continue;
            }
            if let Some(value) = text(s, widget) {
                let p = unsafe { sr_portable_prompt(value.as_ptr()) };
                if p & 255 != 0 {
                    hint.prompt = p & 255;
                    hint.prompt_at = now;
                }
                if p >> 8 != 0 {
                    hint.volume = p >> 8;
                }
            }
        }
    }
    crate::wheel::update(s, context);
    let label = fields[0]?;
    let preview = owned(s, context, label, &station);
    hint.station = if preview { 1 } else { 2 };
    hint.label_at = if hint.station == 1 { now } else { 0 };
    if let Some(song) = fields[1] {
        hint.style_off = u32::from(s.u32(live(s, context, song, SONG)? + 0x12c)? == 0x44fe7615)
    }
    {
        let mut ui = UI.try_lock().ok()?;
        if ui.hints.station == hint.station {
            if hint.volume == 0 {
                hint.volume = ui.hints.volume
            }
            if hint.prompt == 0 {
                hint.prompt = ui.hints.prompt;
                hint.prompt_at = ui.hints.prompt_at
            }
        }
        if ui.on_foot {
            ui.hints = hint;
        }
    }
    if !preview {
        clear_written(s, context, label, &station);
        return Some(());
    }
    // The powered-off wheel uses a generic native label even over Spotify.
    // Its original value is restored along with the track fields on detune.
    bind(s, context, label, label, MEDIA, &station, &station)?;
    let song = fields[1]?;
    let mut title = if powered {
        bounded(&info.title)
    } else {
        b"OFF\0".to_vec()
    };
    // The silent station template collapses its separate artist row.
    // Keep both values in the visible track row.
    if powered && info.artist[0] != 0 {
        title.pop();
        if !title.is_empty() {
            title.extend_from_slice(b" - ");
        }
        title.extend_from_slice(&bounded(&info.artist));
        title = bounded(&title);
    }
    let title = if title == [0] { b" \0".to_vec() } else { title };
    bind(s, context, label, song, SONG, &title, &station)?;
    if let Some(artist) = fields[2] {
        bind(s, context, label, artist, ARTIST, b" \0", &station)?;
    }
    Some(())
}
// Incoming action labels can be transient and disappear in the original updater.
// Observe before it runs, using the same widget contracts as the layout pass.
unsafe extern "C" fn observe_update(_user: usize, regs: *mut Regs) {
    let _ = std::panic::catch_unwind(|| {
        let Ok(_lifetime) = LIFETIME.try_read() else {
            return;
        };
        if HOOK_GATE.load(std::sync::atomic::Ordering::Acquire) == 0 || SETTING.with(|v| v.get()) {
            return;
        }
        let Some(s) = SERVICES::get() else { return };
        let widget = unsafe { (*regs).rcx as usize };
        let property = unsafe { (*regs).rdx as usize };
        if !matches!(s.u32(property), Some(TEXT | RAW)) {
            return;
        }
        let Some(n) = name(s, widget) else { return };
        let Some(value) = text(s, widget) else { return };
        let Ok(mut ui) = UI.try_lock() else { return };
        if !ui.on_foot {
            return;
        }
        let now = now() / 1_000_000;
        if n == MEDIA {
            let active = active_station_bytes(&ui);
            let station = if ours_with(&value, &active) { 1 } else { 2 };
            if ui.hints.station != station {
                ui.hints = Hints::default();
            }
            ui.hints.station = station;
            ui.hints.label_at = if station == 1 { now } else { 0 };
        } else if n != SONG && n != ARTIST && ui.hints.station == 1 {
            let p = unsafe { sr_portable_prompt(value.as_ptr()) };
            if p & 255 != 0 {
                ui.hints.prompt = p & 255;
                ui.hints.prompt_at = now;
            }
            if p >> 8 != 0 {
                ui.hints.volume = p >> 8;
            }
        }
    });
}
unsafe extern "C" fn layout(_user: usize, regs: *mut Regs) {
    let _ = std::panic::catch_unwind(|| {
        let Ok(_lifetime) = LIFETIME.try_read() else {
            return;
        };
        if HOOK_GATE.load(std::sync::atomic::Ordering::Acquire) == 0
            || SETTING.with(|v| v.replace(true))
        {
            return;
        }
        struct Reset;
        impl Drop for Reset {
            fn drop(&mut self) {
                SETTING.with(|v| v.set(false));
            }
        }
        let _reset = Reset;
        if let Some(s) = SERVICES::get() {
            let _ = refresh(s, unsafe { (*regs).rcx as usize });
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::STATION_KEY;
    use crate::tests::{put, registry_services};
    use std::{cell::RefCell, ffi::CStr};

    thread_local! { static WRITES: RefCell<Vec<usize>> = const { RefCell::new(Vec::new()) }; }
    fn raw(widget: usize, value: &[u8]) {
        put(widget + 0x190, &((widget + 0x300) as u64).to_le_bytes());
        put(widget + 0x300, value);
    }
    unsafe extern "C" fn call(
        at: usize,
        args: *const u64,
        len: usize,
        out: *mut u64,
        _: *mut u32,
    ) -> bool {
        let args = unsafe { std::slice::from_raw_parts(args, len) };
        unsafe { *out = 0 };
        match at - 0x140000000 {
            0xb84d20 => {
                let value = unsafe { CStr::from_ptr(args[1] as *const _) }.to_bytes_with_nul();
                raw(args[0] as usize, value);
                WRITES.with(|w| w.borrow_mut().push(args[0] as usize));
            }
            // While powered off the native track binding stays unchanged.
            0x22b8850 => assert!(matches!(unsafe { *(args[1] as *const u32) }, TEXT | RAW)),
            _ => panic!("unexpected title call {at:x}"),
        }
        true
    }
    #[test]
    fn first_detune_clears_spotify_text_without_overwriting_native_or_recycled_fields() {
        let mut s = registry_services();
        s.memory.call_win64 = call;
        let context = 0xa00000000;
        let slots = context + 0x10000;
        put(context + 0x12e4, &8u32.to_le_bytes());
        put(context + 0x12e8, &(slots as u64).to_le_bytes());
        let fields: [usize; 3] = std::array::from_fn(|i| context + 0x20000 + i * 0x1000);
        for (i, (&widget, name)) in fields.iter().zip([MEDIA, SONG, ARTIST]).enumerate() {
            put(widget, &[0; 0x400]);
            put(widget, &((s.host.base + 0x61a2c90) as u64).to_le_bytes());
            put(widget + 0x80, &0x2c790e9cu32.to_le_bytes());
            put(widget + 0x130, &(i as u32).to_le_bytes());
            put(widget + 0x134, &name.to_le_bytes());
            put(slots + i * 8, &(widget as u64).to_le_bytes());
        }
        let nodes: [usize; 5] = std::array::from_fn(|i| context + 0x30000 + i * 0x1000);
        for (i, (&widget, (class, name))) in nodes
            .iter()
            .zip([
                (0x631b060usize, 0x01d5b133u32),
                (0x6311690, 0x36f95c45),
                (0x6310470, 1),
                (0x6310470, 0x9b7884f6),
                (0x619dba0, 0xfdfa48e7),
            ])
            .enumerate()
        {
            put(widget, &[0; 0x220]);
            put(widget, &((s.host.base + class) as u64).to_le_bytes());
            put(widget + 0x80, &0x2c790e9cu32.to_le_bytes());
            put(widget + 0x130, &((i + 3) as u32).to_le_bytes());
            put(widget + 0x134, &name.to_le_bytes());
            put(slots + (i + 3) * 8, &(widget as u64).to_le_bytes());
        }
        let [list, viewport, cell, content, image] = nodes;
        for (child, parent) in [
            (image, content),
            (content, cell),
            (cell, list),
            (list, viewport),
        ] {
            put(child + 0x70, &(parent as u64).to_le_bytes());
        }
        put(list + 0x1c4, &25u32.to_le_bytes());
        for (widget, rect) in [
            (context + 0x18, [3840f32, 2160., 0., 0.]),
            (viewport, [1224., 232., 1308., 64.]),
            (list, [6184., 232., 1060., 64.]),
            (content, [216., 216., 2060., 72.]),
        ] {
            put(
                widget + 0x118,
                &rect
                    .into_iter()
                    .flat_map(f32::to_le_bytes)
                    .collect::<Vec<_>>(),
            );
        }
        let select = |spotify| {
            put(
                list + 0x120,
                &(if spotify { 1060f32 } else { 812f32 }).to_le_bytes(),
            )
        };
        let [label, song, artist] = fields;
        let mut info = Info::default();
        info.title[..6].copy_from_slice(b"Track\0");
        info.artist[..7].copy_from_slice(b"Artist\0");
        let on = crate::backend::VALID | crate::backend::SELECTED | crate::backend::POWERED;
        let off = on & !crate::backend::POWERED;
        publish(Some(info.clone()), off);
        raw(label, b"OFF\0");
        raw(song, b"\0");
        raw(artist, b"\0");
        refresh(&s, context).unwrap();
        assert_eq!(crate::wheel::selected(&s, context), Some(true));
        assert_eq!(text(&s, label).unwrap(), b"Custom Radio\0");
        assert_eq!(text(&s, song).unwrap(), b"OFF\0");
        assert_eq!(text(&s, artist).unwrap(), b" \0");
        publish(Some(info.clone()), on);
        refresh(&s, context).unwrap();
        assert_eq!(text(&s, song).unwrap(), b"Track - Artist\0");
        // Power changes must take effect even if the backend snapshot is busy.
        publish(None, off);
        refresh(&s, context).unwrap();
        assert_eq!(text(&s, label).unwrap(), b"Custom Radio\0");
        assert_eq!(text(&s, song).unwrap(), b"OFF\0");
        publish(None, on);
        refresh(&s, context).unwrap();
        assert_eq!(text(&s, song).unwrap(), b"Track - Artist\0");
        publish(None, off);
        refresh(&s, context).unwrap();
        // While powered off the native model stays "OFF" across the switch,
        // so it does not rewrite any of the shared text fields itself.
        select(false);
        refresh(&s, context).unwrap();
        assert_eq!(text(&s, song).unwrap(), b"OFF\0");
        assert_eq!(text(&s, label).unwrap(), b"OFF\0");
        WRITES.with(|w| w.borrow_mut().clear());
        refresh(&s, context).unwrap();
        WRITES.with(|w| assert!(w.borrow().is_empty(), "cleanup runs only once"));

        // A new title published while Spotify remains selected must also clear.
        select(true);
        refresh(&s, context).unwrap();
        info.title[..6].copy_from_slice(b"Other\0");
        publish(Some(info), on);
        refresh(&s, context).unwrap();
        assert_eq!(text(&s, song).unwrap(), b"Other - Artist\0");
        // A native station label can arrive before the tile finishes moving.
        // The latest native value, not the first visit's "OFF", must survive.
        raw(label, b"Worldwide FM\0");
        refresh(&s, context).unwrap();
        select(false);
        raw(artist, b"Native artist\0");
        refresh(&s, context).unwrap();
        assert!(
            text(&s, song)
                .unwrap()
                .iter()
                .all(|c| *c == 0 || *c == b' ')
        );
        assert_eq!(text(&s, artist).unwrap(), b"Native artist\0");
        assert_eq!(text(&s, label).unwrap(), b"Worldwide FM\0");

        select(true);
        raw(label, b"Custom Radio\0");
        refresh(&s, context).unwrap();
        select(false);
        raw(label, b"WKTT\0");
        raw(song, b"Native track\0");
        refresh(&s, context).unwrap();
        assert_eq!(text(&s, song).unwrap(), b"Native track\0");

        select(true);
        raw(label, b"Custom Radio\0");
        refresh(&s, context).unwrap();
        let recycled = song + 0x5000;
        let mut bytes = [0; 0x400];
        s.bytes(song, &mut bytes).unwrap();
        put(recycled, &bytes);
        raw(recycled, b"Other - Artist\0");
        put(slots + 8, &(recycled as u64).to_le_bytes());
        select(false);
        raw(label, b"WKTT\0");
        refresh(&s, context).unwrap();
        assert_eq!(
            text(&s, recycled).unwrap(),
            b"Other - Artist\0",
            "recycled field is not ours even with identical text"
        );
    }

    #[test]
    fn only_spotify_labels_receive_track_metadata() {
        assert!(super::ours(b"Spotify Radio\0"));
        assert!(super::ours(b"Custom Radio\0"));
        assert!(super::ours(b"Custom\0"));
        assert!(super::ours_with(b"Giritsu FM\0", b"Giritsu FM\0"));
        assert!(super::ours_with(b"giritsu fm\0", b"Giritsu FM\0"));
        assert!(!super::ours_with(b"WKTT\0", b"Giritsu FM\0"));
        for text in [
            b"WKTT\0".as_slice(),
            b"NSLV\0",
            b"Spotify Radio",
            b"Another station\0",
        ] {
            assert!(!super::ours(text));
        }
    }

    #[test]
    fn suppresses_game_song_text_only_for_entities_tuned_to_custom() {
        unsafe extern "C" fn station_call(
            _: usize,
            args: *const u64,
            len: usize,
            out: *mut u64,
            _: *mut u32,
        ) -> bool {
            assert_eq!(len, 2);
            let args = unsafe { std::slice::from_raw_parts(args, len) };
            let station = match args[1] {
                0x1000 => STATION_KEY,
                0x2000 => 0x1234,
                _ => return false,
            };
            unsafe {
                *(args[0] as *mut u32) = station;
                *out = 0;
            }
            true
        }
        let mut s = crate::tests::registry_services();
        s.memory.call_win64 = station_call;
        assert!(super::song_entity_station(&s, 0x1000) != 0);
        assert!(super::song_entity_station(&s, 0x2000) == 0);
        assert!(super::song_entity_station(&s, 0x3000) == 0);
        assert!(super::song_entity_station(&s, 0) == 0);
        let mut regs = Regs::default();
        regs.rax = 0x1234;
        SONG_CUSTOM.with(|value| value.set(true));
        unsafe { song_after(0, &mut regs) };
        assert_eq!(regs.rax, 0);
        regs.rax = 0x4321;
        SONG_CUSTOM.with(|value| value.set(false));
        unsafe { song_after(0, &mut regs) };
        assert_eq!(regs.rax, 0x4321);
    }
}
