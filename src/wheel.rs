// SPDX-License-Identifier: GPL-3.0-or-later
// The title owns layout and text. The host paints artwork into the empty radio
// sprite's measured rectangle, clipped to the title's scrolling viewport.
use crate::{
    LIFETIME, Services,
    backend::{
        Info, PAUSED, WHEEL, now, radio_on, spotify_radio_artwork, spotify_radio_artwork_rgba,
    },
    title::HOOK_GATE,
};
use pengvin_mod::overlay::Overlay;
use std::{
    cell::RefCell,
    ffi::c_void,
    path::{Path, PathBuf},
    sync::{
        Mutex,
        atomic::{AtomicU32, AtomicUsize, Ordering},
    },
    time::SystemTime,
};
const SCREEN: u32 = 0x2c790e9c;
const TEXT: usize = 0x61a2c90;
const IMAGE: usize = 0x619dba0;
const LIST: usize = 0x631b060;
const NAMES: [u32; 3] = [0xf73ec61a, 0x9809dd82, 0x9cd9cb41];
static TILE_DIAG: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
static TILE_IMAGES: Mutex<Vec<usize>> = Mutex::new(Vec::new());
static TILE_CONTEXT: AtomicUsize = AtomicUsize::new(0);
const MIN_WHEEL_CELLS: u32 = 25;
const MAX_WHEEL_CELLS: u32 = 128;
fn wheel_cell_count_ok(cells: u32) -> bool {
    (MIN_WHEEL_CELLS..=MAX_WHEEL_CELLS).contains(&cells)
}
const LOGO_CUSTOM: &[u8] = include_bytes!("../port/assets/custom.png");
const LOGO_SPOTIFY: &[u8] = include_bytes!("../port/assets/spotify.png");
const LOGO_APPLE: &[u8] = include_bytes!("../port/assets/apple_music.png");
const LOGO_TIDAL: &[u8] = include_bytes!("../port/assets/tidal.png");
const LOGOS: [&[u8]; 4] = [LOGO_CUSTOM, LOGO_SPOTIFY, LOGO_APPLE, LOGO_TIDAL];
const LOGO_KEYS: [u64; 4] = [
    0x43524c4f474f3031, // CRLOGO01
    0x53504f544c4f474f, // SPOTLOGO
    0x4150504c454c4f31, // APPLELO1
    0x544944414c4c4f31, // TIDALLO1
];
const COVER_KEY: u64 = 0x53504f54434f5645;
const MAX_LOGO_BYTES: usize = 4 * 1024 * 1024;
const LOGO_POLL_NS: u64 = 2_000_000_000;
const LOGO_DEFAULT_KEY: u64 = 0x43524c4f474f3030;
const STATION_LOGO_KEY_BASE: u64 = 0x53544154494f4e00;
const STOCK_WHEEL_STATIONS: usize = 22;
static WHEEL_COVER_MODE: AtomicU32 = AtomicU32::new(1);

/// wheel_cover: 0 station logo only, 1 stations without their own logo (Custom's built-in artwork),
/// 2 every station (#145).
pub fn set_wheel_cover_mode(mode: u32) {
    WHEEL_COVER_MODE.store(mode.min(2), Ordering::Relaxed);
}

fn cover_on_wheel(mode: u32, has_logo: bool) -> bool {
    match mode {
        0 => false,
        2 => true,
        _ => !has_logo,
    }
}

const AUTO_LOGO_FILE: &str = "logo-from-songs.jpg";

struct LogoWatcher {
    data_dir: Option<PathBuf>,
    filename: String,
    last_check_ns: u64,
    file_len: u64,
    modified: Option<SystemTime>,
    loaded_custom: bool,
    resolved: String,
}
static LOGO_WATCHER: Mutex<LogoWatcher> = Mutex::new(LogoWatcher {
    data_dir: None,
    filename: String::new(),
    last_check_ns: 0,
    file_len: 0,
    modified: None,
    loaded_custom: false,
    resolved: String::new(),
});

struct CachedLogo {
    path: PathBuf,
    len: u64,
    modified: Option<SystemTime>,
    bytes: Option<Vec<u8>>,
}
struct StationLogoStore {
    data_dir: Option<PathBuf>,
    base: String,
    extras: Vec<String>,
    show_custom: bool,
    last_check_ns: u64,
    files: Vec<(String, CachedLogo)>,
}
static STATION_LOGOS: Mutex<StationLogoStore> = Mutex::new(StationLogoStore {
    data_dir: None,
    base: String::new(),
    extras: Vec::new(),
    show_custom: true,
    last_check_ns: 0,
    files: Vec::new(),
});

fn cstr24(raw: &[u8; 24]) -> &str {
    let end = raw.iter().position(|&b| b == 0).unwrap_or(raw.len());
    std::str::from_utf8(&raw[..end]).unwrap_or("")
}

fn cached_logo(
    dir: &Path,
    key: &str,
    candidates: &[&str],
    files: &mut Vec<(String, CachedLogo)>,
) -> Option<Vec<u8>> {
    for candidate in candidates {
        let path = dir.join(candidate);
        let Ok(meta) = std::fs::metadata(&path) else {
            continue;
        };
        if !meta.is_file() || meta.len() == 0 || meta.len() > MAX_LOGO_BYTES as u64 {
            continue;
        }
        let len = meta.len();
        let modified = meta.modified().ok();
        if let Some((_, entry)) = files.iter().find(|(name, _)| name == key)
            && entry.path == path
            && entry.len == len
            && entry.modified == modified
        {
            return entry.bytes.clone();
        }
        let bytes = std::fs::read(&path)
            .ok()
            .filter(|bytes| bytes.len() <= MAX_LOGO_BYTES && looks_like_logo_image(bytes));
        let entry = CachedLogo {
            path: path.clone(),
            len,
            modified,
            bytes: bytes.clone(),
        };
        if let Some((_, slot)) = files.iter_mut().find(|(name, _)| name == key) {
            *slot = entry;
        } else {
            files.push((key.to_string(), entry));
        }
        return bytes;
    }
    if let Some((_, slot)) = files.iter_mut().find(|(name, _)| name == key) {
        slot.path = PathBuf::new();
        slot.len = 0;
        slot.modified = None;
        slot.bytes = None;
    }
    None
}

/// One logo per wheel station, in the carousel's own order: Custom (when shown) followed
/// by the extra station folders. A station without its own logo falls back to Custom's.
pub fn sync_station_logos(base: &str, extra_logos: &[[u8; 24]], show_custom: bool) {
    let base = base.trim();
    let mut store = STATION_LOGOS.lock().unwrap_or_else(|e| e.into_inner());
    let same_names = store.show_custom == show_custom
        && store.base == base
        && store.extras.len() == extra_logos.len()
        && store
            .extras
            .iter()
            .zip(extra_logos)
            .all(|(name, raw)| name.as_str() == cstr24(raw));
    let now_ns = now();
    if same_names && now_ns.saturating_sub(store.last_check_ns) < LOGO_POLL_NS {
        return;
    }
    store.last_check_ns = now_ns;
    if !same_names {
        store.base = base.to_string();
        store.extras = extra_logos
            .iter()
            .map(|raw| cstr24(raw).to_string())
            .collect();
        store.show_custom = show_custom;
    }
    let Some(dir) = store.data_dir.clone() else {
        return;
    };
    let base_name = store.base.clone();
    let base_candidates = logo_candidates(&base_name);
    let base_bytes = cached_logo(&dir, "custom", &base_candidates, &mut store.files);
    let base_own = base_bytes.is_some();
    let extras = store.extras.clone();
    let show_custom = store.show_custom;
    let mut specs: Vec<(Option<Vec<u8>>, bool)> = Vec::new();
    if show_custom {
        specs.push((base_bytes.clone(), base_own));
    }
    for name in &extras {
        if name.is_empty() {
            specs.push((base_bytes.clone(), false));
            continue;
        }
        let candidates = if is_safe_logo_filename(name) {
            vec![name.as_str()]
        } else {
            Vec::new()
        };
        let bytes = cached_logo(
            &dir,
            &format!("extra:{name}"),
            &candidates,
            &mut store.files,
        );
        if bytes.is_some() {
            specs.push((bytes, true));
        } else {
            specs.push((base_bytes.clone(), false));
        }
    }
    if let Ok(mut art) = ART.lock() {
        let mut next = Vec::with_capacity(specs.len());
        let mut revision = art.station_logo_rev;
        let mut changed = art.station_logos.len() != specs.len();
        for (index, (bytes, own_logo)) in specs.into_iter().enumerate() {
            if let Some(old) = art.station_logos.get(index)
                && old.own_logo == own_logo
                && old.bytes == bytes
            {
                next.push(StationLogo {
                    bytes: old.bytes.clone(),
                    own_logo,
                    rev: old.rev,
                    uploaded: old.uploaded,
                    texture_loaded: old.texture_loaded,
                });
                continue;
            }
            revision = revision.wrapping_add(1);
            changed = true;
            let texture_loaded = art
                .station_logos
                .get(index)
                .is_some_and(|old| old.texture_loaded);
            next.push(StationLogo {
                bytes,
                own_logo,
                rev: revision,
                uploaded: None,
                texture_loaded,
            });
        }
        if changed {
            art.station_logo_rev = revision;
            art.station_logos = next;
        }
    }
}
/// Logo files to try, in order: the configured name, then the station logo generated from the
/// first song's cover (#171). An empty configured name means the built-in artwork.
fn logo_candidates(name: &str) -> Vec<&str> {
    if !is_safe_logo_filename(name) {
        return Vec::new();
    }
    if name == AUTO_LOGO_FILE {
        vec![name]
    } else {
        vec![name, AUTO_LOGO_FILE]
    }
}

fn is_safe_logo_filename(name: &str) -> bool {
    !name.is_empty()
        && name.len() <= 120
        && name != "."
        && name != ".."
        && !name
            .chars()
            .any(|c| matches!(c, '/' | '\\' | ':' | '\0' | '\r' | '\n'))
}

fn looks_like_logo_image(bytes: &[u8]) -> bool {
    if bytes.len() >= 8 && bytes[..8] == [0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A] {
        return true;
    }
    if bytes.len() >= 3 && bytes[..3] == [0xFF, 0xD8, 0xFF] {
        return true;
    }
    if bytes.len() >= 12 && &bytes[..4] == b"RIFF" && &bytes[8..12] == b"WEBP" {
        return true;
    }
    false
}

pub fn set_data_dir(dir: &Path) {
    let mut watcher = LOGO_WATCHER.lock().unwrap_or_else(|e| e.into_inner());
    watcher.data_dir = Some(dir.to_path_buf());
    watcher.last_check_ns = 0;
    if let Ok(mut store) = STATION_LOGOS.lock() {
        store.data_dir = Some(dir.to_path_buf());
        store.last_check_ns = 0;
        store.files.clear();
    }
}

pub fn sync_custom_logo(raw_filename: &str) {
    let name = raw_filename.trim();
    let now_ns = now();
    let mut watcher = LOGO_WATCHER.lock().unwrap_or_else(|e| e.into_inner());
    let name_changed = watcher.filename != name;
    if !name_changed && now_ns.saturating_sub(watcher.last_check_ns) < LOGO_POLL_NS {
        return;
    }
    watcher.last_check_ns = now_ns;
    if name_changed {
        watcher.filename = name.to_string();
        watcher.file_len = 0;
        watcher.modified = None;
        watcher.resolved.clear();
    }
    let data_dir = watcher.data_dir.clone();
    let candidates = logo_candidates(name);
    for candidate in candidates {
        let Some(dir) = data_dir.as_ref() else {
            continue;
        };
        let path = dir.join(candidate);
        let Ok(meta) = std::fs::metadata(&path) else {
            continue;
        };
        if !meta.is_file() || meta.len() == 0 || meta.len() > MAX_LOGO_BYTES as u64 {
            continue;
        }
        let len = meta.len();
        let mtime = meta.modified().ok();
        if watcher.loaded_custom
            && watcher.resolved == candidate
            && watcher.file_len == len
            && watcher.modified == mtime
        {
            return;
        }
        if let Ok(bytes) = std::fs::read(&path)
            && bytes.len() <= MAX_LOGO_BYTES
            && looks_like_logo_image(&bytes)
        {
            if let Ok(mut art) = ART.lock() {
                art.custom_logo = Some(bytes);
                art.custom_logo_rev = art.custom_logo_rev.wrapping_add(1);
            }
            watcher.loaded_custom = true;
            watcher.resolved = candidate.to_string();
            watcher.file_len = len;
            watcher.modified = mtime;
            return;
        }
    }
    if watcher.loaded_custom {
        if let Ok(mut art) = ART.lock() {
            art.custom_logo = None;
            art.custom_logo_rev = art.custom_logo_rev.wrapping_add(1);
        }
        watcher.loaded_custom = false;
        watcher.file_len = 0;
        watcher.modified = None;
        watcher.resolved.clear();
    }
}
#[derive(Clone, Copy, Default)]
struct Rect {
    x: f32,
    y: f32,
    w: f32,
    h: f32,
}
impl Rect {
    fn read(s: &Services, widget: usize) -> Option<Self> {
        let mut bytes = [0; 16];
        s.bytes(widget + 0x118, &mut bytes)?;
        let f: [f32; 4] = std::array::from_fn(|i| {
            f32::from_le_bytes(bytes[i * 4..i * 4 + 4].try_into().unwrap())
        });
        f.iter()
            .all(|v| v.is_finite() && v.abs() < 100000.)
            .then_some(Self {
                x: f[2],
                y: f[3],
                w: f[0],
                h: f[1],
            })
    }
    fn normalized(self, root: Self) -> Option<Self> {
        (root.w > 0. && root.h > 0. && self.w > 0. && self.h > 0.).then_some(Self {
            x: self.x / root.w,
            y: self.y / root.h,
            w: self.w / root.w,
            h: self.h / root.h,
        })
    }
}
struct Registry {
    context: usize,
    slots: usize,
    count: usize,
    fields: [Option<usize>; 3],
    list: usize,
    images: Vec<usize>,
}
thread_local! { static REGISTRY:RefCell<Option<Registry>>=const {RefCell::new(None)}; }
fn widget(s: &Services, r: &Registry, index: usize, class: usize, name: u32) -> Option<usize> {
    if index >= r.count {
        return None;
    }
    let w = s.ptr(r.slots + index * 8)?;
    (s.ptr(w)? == s.host.base + class
        && s.u32(w + 0x80)? == SCREEN
        && s.u32(w + 0x130)? == index as u32
        && s.u32(w + 0x134)? == name)
        .then_some(w)
}
pub fn fields(
    s: &Services,
    context: usize,
    slots: usize,
    count: usize,
) -> Option<[Option<usize>; 3]> {
    // Ignore other screens before scanning. The active radio registry grows as
    // the vehicle carousel is created (over 2,200 entries on this title build).
    if s.u32(s.ptr(slots)? + 0x80)? != SCREEN {
        return None;
    }
    REGISTRY.with(|cache| {
        let mut cache = cache.borrow_mut();
        if let Some(r) = cache.as_ref()
            && (r.context, r.slots, r.count) == (context, slots, count)
            && NAMES.iter().enumerate().all(|(i, n)| {
                r.fields[i].is_some_and(|index| widget(s, r, index, TEXT, *n).is_some())
            })
        {
            return Some(r.fields);
        }
        let mut r = Registry {
            context,
            slots,
            count,
            fields: [None; 3],
            list: 0,
            images: Vec::new(),
        };
        for i in 0..count {
            let Some(w) = s.ptr(slots + i * 8) else {
                continue;
            };
            if s.u32(w + 0x80) != Some(SCREEN) || s.u32(w + 0x130) != Some(i as u32) {
                continue;
            }
            let class = s.ptr(w)?;
            let name = s.u32(w + 0x134)?;
            if class == s.host.base + TEXT {
                if let Some(f) = NAMES.iter().position(|n| *n == name)
                    && r.fields[f].replace(i).is_some()
                {
                    return None;
                }
            } else if class == s.host.base + LIST && name == 0x01d5b133 {
                r.list = i;
            } else if class == s.host.base + IMAGE && name == 0xfdfa48e7 {
                r.images.push(i);
            }
        }
        r.fields[0]?;
        let fields = r.fields;
        *cache = Some(r);
        Some(fields)
    })
}
/// The carousel as its list widget describes it, whichever tiles are bound right now.
#[derive(Clone, Copy)]
struct Carousel {
    /// Distance between two cells, slightly low: the gap after the last cell is not part of the width.
    pitch: f32,
    /// Cells in one turn, without the two wraparound twins.
    turn: usize,
}
impl Carousel {
    fn new(list_width: f32, cells: u32, tile_width: f32) -> Option<Self> {
        let pitch = list_width / cells as f32;
        // Anything else is not a row of cells this wide: infer the spacing from the tiles instead.
        (wheel_cell_count_ok(cells) && pitch >= tile_width && pitch < tile_width * 2.).then_some(
            Self {
                pitch,
                turn: cells as usize - 2,
            },
        )
    }
}
#[derive(Clone, Copy, Default)]
struct Tile {
    rect: Rect,
    layout_x: f32,
    carousel: Option<Carousel>,
    clip: Rect,
    selected: bool,
    visible: bool,
    image: usize,
    content: usize,
    cell: usize,
    list: usize,
    viewport: usize,
    context: usize,
}
fn visible(s: &Services, mut w: usize, root: usize) -> bool {
    // The native UI forwards +0x155 to its render object's visibility setter
    // (0x591980 / 0x5915b0). Layout and app activation alone do not imply
    // visibility: the radio carousel remains allocated behind the weapon menu.
    for _ in 0..64 {
        if s.u8(w + 0x155) != Some(1) {
            return false;
        }
        if w == root {
            return true;
        }
        let Some(parent) = s.ptr(w + 0x70) else {
            return false;
        };
        w = parent;
    }
    false
}
fn measure_tile(
    s: &Services,
    context: usize,
    viewport: usize,
    list: usize,
    cell: usize,
    content: usize,
    image: usize,
) -> Option<Tile> {
    let clip = Rect::read(s, viewport)?;
    let scroll = Rect::read(s, list)?;
    let root = Rect::read(s, context + 0x18)?;
    let raw = Rect::read(s, content)?;
    let layout_x = raw.x;
    let mut rect = raw;
    // Children retain their layout origin while the carousel scrolls its list.
    rect.x += scroll.x - clip.x;
    rect.y += scroll.y - clip.y;
    let selected = (rect.x + rect.w * 0.5 - (clip.x + clip.w * 0.5)).abs() < 2.;
    Some(Tile {
        rect: rect.normalized(root)?,
        layout_x,
        carousel: s
            .u32(list + 0x1c4)
            .and_then(|cells| Carousel::new(scroll.w, cells, raw.w)),
        clip: clip.normalized(root)?,
        selected,
        visible: visible(s, image, context + 0x18),
        image,
        content,
        cell,
        list,
        viewport,
        context,
    })
}
/// Re-validates a cached carousel tile and reads its live scroll geometry and
/// visibility directly from title memory so the overlay tracks smooth wheel
/// scrolling at full framerate without expiring between layout passes.
fn remeasure_tile(s: &Services, cached: Tile) -> Option<Tile> {
    if cached.image == 0
        || cached.content == 0
        || cached.cell == 0
        || cached.list == 0
        || cached.viewport == 0
        || cached.context == 0
    {
        return None;
    }
    if s.ptr(cached.image)? != s.host.base + IMAGE
        || s.u32(cached.image + 0x80)? != SCREEN
        || s.u32(cached.image + 0x134)? != 0xfdfa48e7
        || s.u64(cached.image + 0x178)? != 0
    {
        return None;
    }
    if s.ptr(cached.image + 0x70)? != cached.content
        || s.ptr(cached.content + 0x70)? != cached.cell
        || s.ptr(cached.cell + 0x70)? != cached.list
    {
        return None;
    }
    if s.ptr(cached.list)? != s.host.base + LIST
        || s.u32(cached.list + 0x80)? != SCREEN
        || s.u32(cached.list + 0x134)? != 0x01d5b133
        || !wheel_cell_count_ok(s.u32(cached.list + 0x1c4)?)
        || s.ptr(cached.list + 0x70)? != cached.viewport
        || s.ptr(cached.viewport)? != s.host.base + 0x6311690
    {
        return None;
    }
    measure_tile(
        s,
        cached.context,
        cached.viewport,
        cached.list,
        cached.cell,
        cached.content,
        cached.image,
    )
}
fn discover_tiles(s: &Services, r: &Registry) -> Option<Vec<Tile>> {
    let list = widget(s, r, r.list, LIST, 0x01d5b133)?;
    // 23 broadcast stations plus our stations and the two wraparound cells.
    if !wheel_cell_count_ok(s.u32(list + 0x1c4)?) {
        return None;
    }
    let viewport = s.ptr(list + 0x70)?;
    if s.ptr(viewport)? != s.host.base + 0x6311690 {
        return None;
    }
    // Our wheel stations get an empty logo binding in the title's UI table, so each
    // appears as an empty image cell in the carousel (plus possible wraparound twins).
    // Duplicate empty images inside the same cell/content still fail closed.
    let mut slots: Vec<(usize, usize, usize)> = Vec::new();
    for index in &r.images {
        let w = widget(s, r, *index, IMAGE, 0xfdfa48e7)?;
        if s.u64(w + 0x178)? != 0 {
            continue;
        }
        let content = s.ptr(w + 0x70)?;
        let cell = s.ptr(content + 0x70)?;
        if s.ptr(cell + 0x70) != Some(list) {
            continue;
        }
        if slots
            .iter()
            .any(|&(_, prev_content, prev_cell)| content == prev_content || cell == prev_cell)
        {
            return None;
        }
        if slots.len() >= MAX_WHEEL_CELLS as usize {
            return None;
        }
        slots.push((w, content, cell));
    }
    if slots.is_empty() {
        if !TILE_DIAG.swap(true, Ordering::Relaxed)
            && let Some(services) = crate::SERVICES::get()
        {
            let bindings: Vec<String> = r
                .images
                .iter()
                .filter_map(|index| {
                    let w = widget(s, r, *index, IMAGE, 0xfdfa48e7)?;
                    Some(format!("{:x}", s.u64(w + 0x178)?))
                })
                .collect();
            services.host.log(&format!(
                "Custom Radio: wheel tile not found; image bindings [{}]",
                bindings.join(", ")
            ));
        }
        return None;
    }
    let mut out = Vec::with_capacity(slots.len());
    for (image, content, cell) in slots {
        out.push(measure_tile(
            s, r.context, viewport, list, cell, content, image,
        )?);
    }
    Some(out)
}
#[cfg(test)]
fn tile(s: &Services, r: &Registry) -> Option<Tile> {
    discover_tiles(s, r)?.into_iter().next()
}
pub fn selected(s: &Services, context: usize) -> Option<bool> {
    REGISTRY.with(|r| {
        let r = r.borrow();
        let r = r.as_ref()?;
        (r.context == context).then_some(())?;
        let tiles = discover_tiles(s, r)?;
        Some(tiles.iter().any(|t| t.selected))
    })
}
fn store_tile_atoms(tiles: &[Tile]) {
    if let Ok(mut images) = TILE_IMAGES.lock() {
        images.clear();
        images.extend(tiles.iter().map(|t| t.image));
    }
    let ctx = tiles.first().map_or(0, |t| t.context);
    TILE_CONTEXT.store(ctx, Ordering::Relaxed);
}
pub fn update(s: &Services, context: usize) -> Option<bool> {
    let tiles = REGISTRY.with(|r| {
        let r = r.borrow();
        let r = r.as_ref()?;
        (r.context == context).then_some(())?;
        discover_tiles(s, r)
    });
    if let Some(tiles) = tiles {
        store_tile_atoms(&tiles);
        if let Ok(mut art) = ART.try_lock() {
            art.tiles = tiles.clone();
        }
        return Some(tiles.iter().any(|t| t.selected));
    }
    // Transient layout states while scrolling (e.g., another icon briefly unbound)
    // must not wipe a still-valid cached tile. Re-verify existing slots first.
    if let Ok(mut art) = ART.try_lock() {
        let kept: Vec<Tile> = art
            .tiles
            .iter()
            .filter_map(|&prev| remeasure_tile(s, prev))
            .collect();
        art.tiles = kept.clone();
        store_tile_atoms(&kept);
    }
    None
}
/// The radio carousel was measured and every ancestor is visible now. Re-checking the
/// cached widget each tick avoids a stale timestamp disabling the wheel controls
/// and HUD while the wheel stays open.
pub fn tile_visible(s: &Services) -> bool {
    let context = TILE_CONTEXT.load(Ordering::Relaxed);
    if context == 0 {
        return false;
    }
    TILE_IMAGES
        .lock()
        .map(|images| {
            images
                .iter()
                .any(|&image| image != 0 && visible(s, image, context + 0x18))
        })
        .unwrap_or(false)
}
struct SlotMemory {
    count: usize,
    cells: Vec<(f32, usize)>,
}
struct Art {
    revision: u64,
    bytes: Vec<u8>,
    rgba: Vec<u8>,
    rgba_w: u32,
    rgba_h: u32,
    canvas_id: u32,
    canvas_w: u32,
    canvas_h: u32,
    canvas_ready: bool,
    uploaded: Option<u64>,
    cover: bool,
    logos: [bool; 4],
    default_logo: bool,
    custom_logo: Option<Vec<u8>>,
    custom_logo_rev: u64,
    custom_logo_uploaded: Option<u64>,
    station_logos: Vec<StationLogo>,
    station_logo_rev: u64,
    active_slot: usize,
    cover_slot: usize,
    source_media: u32,
    flags: u32,
    tiles: Vec<Tile>,
    slot_memory: Option<SlotMemory>,
}
struct StationLogo {
    bytes: Option<Vec<u8>>,
    own_logo: bool,
    rev: u64,
    uploaded: Option<u64>,
    texture_loaded: bool,
}
impl Art {
    fn logo_kind(&self) -> usize {
        if !radio_on(self.flags) || self.source_media > 3 {
            0
        } else {
            self.source_media as usize
        }
    }
    fn uses_canvas(&self, allow_cover: bool) -> bool {
        radio_on(self.flags)
            && allow_cover
            && self.cover
            && self.canvas_ready
            && self.canvas_id != 0
    }
    fn image_key(&self, allow_cover: bool) -> u64 {
        if !radio_on(self.flags) {
            return LOGO_KEYS[0];
        }
        if allow_cover && self.cover {
            COVER_KEY
        } else {
            LOGO_KEYS[self.logo_kind()]
        }
    }
}
static ART: Mutex<Art> = Mutex::new(Art {
    revision: 0,
    bytes: Vec::new(),
    rgba: Vec::new(),
    rgba_w: 0,
    rgba_h: 0,
    canvas_id: 0,
    canvas_w: 0,
    canvas_h: 0,
    canvas_ready: false,
    uploaded: None,
    cover: false,
    logos: [false; 4],
    default_logo: false,
    custom_logo: None,
    custom_logo_rev: 0,
    custom_logo_uploaded: None,
    station_logos: Vec::new(),
    station_logo_rev: 0,
    active_slot: 0,
    cover_slot: usize::MAX,
    source_media: 0,
    flags: 0,
    tiles: Vec::new(),
    slot_memory: None,
});
pub fn set_active_station(index: u32, show_custom: bool) {
    let slot = if show_custom {
        index as usize
    } else if index == 0 {
        usize::MAX
    } else {
        index as usize - 1
    };
    if let Ok(mut art) = ART.try_lock() {
        art.active_slot = slot;
    }
}
pub fn publish(runtime: *mut c_void, info: Option<&Info>, flags: u32) {
    let Some(info) = info else {
        if let Ok(mut art) = ART.try_lock() {
            art.flags = flags;
        }
        return;
    };
    // Update the cheap state under the overlay lock, but fetch the cover bytes after
    // releasing it: copying a 192x192 RGBA buffer while holding ART can make the render
    // thread's try_lock fail and drop a wheel/menu frame.
    {
        let Ok(mut art) = ART.try_lock() else { return };
        art.flags = flags;
        art.source_media = info.source_media;
        // Retain the cache for power-on, but show the Custom Radio logo while powered off.
        if !radio_on(flags) {
            return;
        }
        if art.revision == info.artwork_revision {
            return;
        }
        if info.artwork_revision == 0 {
            art.revision = 0;
            art.bytes.clear();
            art.rgba_w = 0;
            art.rgba_h = 0;
            art.cover_slot = usize::MAX;
            return;
        }
        if info.title[0] == 0 && info.artist[0] == 0 {
            art.bytes.clear();
            art.rgba_w = 0;
            art.rgba_h = 0;
            return;
        }
    }
    // Prefer pre-decoded RGBA8 pixels so the render thread updates a persistent
    // streaming GPU canvas in-place without decoding JPEG or recreating textures.
    let mut rgba = Vec::new();
    let mut rgba_w = 0u32;
    let mut rgba_h = 0u32;
    let mut w = 0u32;
    let mut h = 0u32;
    let rgba_len = unsafe {
        spotify_radio_artwork_rgba(
            runtime,
            info.artwork_revision,
            std::ptr::null_mut(),
            0,
            &mut w,
            &mut h,
        )
    };
    if rgba_len > 0
        && w > 0
        && h > 0
        && rgba_len == (w as usize).saturating_mul(h as usize).saturating_mul(4)
        && rgba_len <= 4 * 1024 * 1024
    {
        rgba.resize(rgba_len, 0);
        let copied = unsafe {
            spotify_radio_artwork_rgba(
                runtime,
                info.artwork_revision,
                rgba.as_mut_ptr(),
                rgba_len,
                &mut w,
                &mut h,
            )
        };
        if copied == rgba_len {
            rgba_w = w;
            rgba_h = h;
        } else {
            rgba.clear();
        }
    }
    let mut bytes = Vec::new();
    if rgba.is_empty() {
        // Fallback for minimal-deps builds without gdk-pixbuf: pass encoded JPEG/PNG bytes.
        let n = unsafe {
            spotify_radio_artwork(runtime, info.artwork_revision, std::ptr::null_mut(), 0)
        };
        if n > 0 && n <= 4 * 1024 * 1024 {
            bytes.resize(n, 0);
            if unsafe {
                spotify_radio_artwork(runtime, info.artwork_revision, bytes.as_mut_ptr(), n)
            } != n
            {
                bytes.clear();
            }
        }
    }
    if rgba.is_empty() && bytes.is_empty() {
        return;
    }
    let Ok(mut art) = ART.try_lock() else { return };
    if !radio_on(art.flags) || art.revision == info.artwork_revision {
        return;
    }
    if !rgba.is_empty() {
        art.rgba = rgba;
        art.rgba_w = rgba_w;
        art.rgba_h = rgba_h;
        art.bytes.clear();
    } else {
        art.bytes = bytes;
        art.rgba_w = 0;
        art.rgba_h = 0;
    }
    art.revision = info.artwork_revision;
    art.cover_slot = art.active_slot;
}
unsafe fn sync_cover(o: &Overlay, art: &mut Art) {
    if art.uploaded == Some(art.revision) {
        return;
    }
    art.uploaded = Some(art.revision);
    if art.rgba_w > 0
        && art.rgba_h > 0
        && art.rgba.len()
            == (art.rgba_w as usize)
                .saturating_mul(art.rgba_h as usize)
                .saturating_mul(4)
    {
        if art.canvas_id == 0 || art.canvas_w != art.rgba_w || art.canvas_h != art.rgba_h {
            if art.canvas_id != 0 {
                unsafe { (o.canvas_destroy)(o.ctx, art.canvas_id) };
            }
            art.canvas_id = unsafe { (o.canvas_create)(o.ctx, art.rgba_w, art.rgba_h) };
            art.canvas_w = art.rgba_w;
            art.canvas_h = art.rgba_h;
        }
        if art.canvas_id != 0 {
            let stride = art.rgba_w * 4;
            art.canvas_ready = unsafe {
                (o.canvas_update)(
                    o.ctx,
                    art.canvas_id,
                    art.rgba.as_ptr(),
                    art.rgba.len(),
                    stride,
                ) != 0
            };
            art.cover = art.canvas_ready;
            return;
        }
    }
    art.canvas_ready = false;
    if art.bytes.is_empty() {
        // No cover for this track: show station logo without releasing GPU textures mid-frame.
        art.cover = false;
        return;
    }
    let mut width = 0;
    let mut height = 0;
    unsafe {
        (o.image_release_memory)(o.ctx, COVER_KEY);
        art.cover = (o.image_load_memory)(
            o.ctx,
            COVER_KEY,
            art.bytes.as_ptr(),
            art.bytes.len(),
            &mut width,
            &mut height,
        ) != 0;
    }
}
unsafe fn paint_art(
    o: &Overlay,
    art: &Art,
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    allow_cover: bool,
) -> bool {
    if art.uses_canvas(allow_cover) {
        unsafe { (o.canvas_draw)(o.ctx, art.canvas_id, x, y, w, h, 1., 1., 1., 1.) != 0 }
    } else {
        unsafe {
            (o.image_draw_memory)(
                o.ctx,
                art.image_key(allow_cover),
                x,
                y,
                w,
                h,
                1.,
                1.,
                1.,
                1.,
                0,
            ) != 0
        }
    }
}
fn station_logo_key(slot: usize) -> u64 {
    STATION_LOGO_KEY_BASE.wrapping_add(slot as u64)
}
unsafe fn load_default_logo(o: &Overlay, art: &mut Art) {
    if art.default_logo {
        return;
    }
    let mut width = 0;
    let mut height = 0;
    art.default_logo = unsafe {
        (o.image_load_memory)(
            o.ctx,
            LOGO_DEFAULT_KEY,
            LOGO_CUSTOM.as_ptr(),
            LOGO_CUSTOM.len(),
            &mut width,
            &mut height,
        )
    } != 0;
}
unsafe fn load_station_logo(o: &Overlay, art: &mut Art, slot: usize) {
    let Some(item) = art.station_logos.get_mut(slot) else {
        return;
    };
    let Some(bytes) = item.bytes.as_deref() else {
        return;
    };
    if item.uploaded == Some(item.rev) {
        return;
    }
    let key = station_logo_key(slot);
    let mut width = 0;
    let mut height = 0;
    if item.texture_loaded {
        unsafe { (o.image_release_memory)(o.ctx, key) };
        item.texture_loaded = false;
    }
    let loaded = unsafe {
        (o.image_load_memory)(
            o.ctx,
            key,
            bytes.as_ptr(),
            bytes.len(),
            &mut width,
            &mut height,
        )
    } != 0;
    item.uploaded = if loaded { Some(item.rev) } else { None };
    item.texture_loaded = loaded;
}
/// Distance between neighbouring cells. The smallest gap between two tiles can span several cells once
/// tiles are missing; the carousel says how many.
fn tile_spacing(layouts: &[f32], carousel: Option<Carousel>) -> Option<f32> {
    let mut xs: Vec<f32> = layouts.iter().copied().filter(|x| x.is_finite()).collect();
    xs.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
    let gap = xs
        .windows(2)
        .map(|pair| pair[1] - pair[0])
        .filter(|&d| d > 0.5)
        .fold(f32::INFINITY, f32::min);
    let cells = carousel.map_or(1., |c| (gap / c.pitch).round().max(1.));
    let spacing = gap / cells;
    (spacing.is_finite() && spacing >= 1.0).then_some(spacing)
}
/// Maps wheel tile layout positions to the visible custom stations (Custom when shown,
/// then extra stations), using carousel geometry. Wraparound twins share the same slot.
fn try_station_slots_for_layout(
    layouts: &[f32],
    count: usize,
    carousel: Option<Carousel>,
) -> Option<Vec<usize>> {
    if count <= 1 || layouts.is_empty() {
        return Some(vec![0usize; layouts.len()]);
    }
    let spacing = tile_spacing(layouts, carousel)?;
    let origin = layouts
        .iter()
        .copied()
        .filter(|x| x.is_finite())
        .fold(f32::INFINITY, f32::min);
    let qs: Vec<i64> = layouts
        .iter()
        .map(|x| {
            if x.is_finite() {
                ((*x - origin) / spacing).round() as i64
            } else {
                0
            }
        })
        .collect();
    let mut unique = qs.clone();
    unique.sort_unstable();
    unique.dedup();
    if unique.len() >= count {
        // The custom stations sit in one contiguous block on the carousel; find its run
        // directly so the mapping does not depend on whether stock count is 22 or 23 or
        // whether `origin` is an integer multiple of `spacing`.
        for start in 0..=unique.len() - count {
            let q0 = unique[start];
            let q1 = unique[start + count - 1];
            if q1 - q0 != (count - 1) as i64 {
                continue;
            }
            let max_left = unique[..start].iter().copied().max();
            let min_right = unique[start + count..].iter().copied().min();
            let mut out = Vec::with_capacity(layouts.len());
            let mut ok = true;
            for &q in &qs {
                if q >= q0 && q <= q1 {
                    out.push((q - q0) as usize);
                } else if q < q0 {
                    // Wraparound twin(s) immediately before stock slot 0 represent the tail
                    // of the custom block (max_left -> count - 1, etc.).
                    let delta = max_left.map_or(0, |m| m - q);
                    if delta >= 0 && (delta as usize) < count {
                        out.push(count - 1 - delta as usize);
                    } else {
                        ok = false;
                        break;
                    }
                } else {
                    let delta = min_right.map_or(0, |m| q - m);
                    if delta >= 0 && (delta as usize) < count {
                        out.push(delta as usize);
                    } else {
                        ok = false;
                        break;
                    }
                }
            }
            if ok {
                return Some(out);
            }
        }
    }
    let turn = carousel.map(|c| c.turn).filter(|&turn| turn > count);
    let total = turn.unwrap_or(STOCK_WHEEL_STATIONS + count);
    let stock = total - count;
    let residues: Vec<usize> = qs
        .iter()
        .map(|&q| q.rem_euclid(total as i64) as usize)
        .collect();
    let mut unique_res = residues.clone();
    unique_res.sort_unstable();
    unique_res.dedup();
    // With the real length of a turn, missing tiles are fine as long as the rest fits in one place only.
    if unique_res.len() == count || turn.is_some() {
        let mut shifts =
            (0..total).filter(|shift| residues.iter().all(|r| (r + shift) % total >= stock));
        if let (Some(shift), None) = (shifts.next(), shifts.next()) {
            return Some(
                residues
                    .iter()
                    .map(|r| (r + shift) % total - stock)
                    .collect(),
            );
        }
    }
    None
}

fn remembered_station_slots(
    layouts: &[f32],
    count: usize,
    memory: Option<&SlotMemory>,
) -> Option<Vec<usize>> {
    let memory = memory.filter(|memory| memory.count == count)?;
    let mut slots = Vec::with_capacity(layouts.len());
    for &x in layouts {
        if !x.is_finite() {
            return None;
        }
        let slot = memory
            .cells
            .iter()
            .find(|(known_x, _)| (*known_x - x).abs() <= 0.5)
            .map(|&(_, slot)| slot)?;
        if slot >= count {
            return None;
        }
        slots.push(slot);
    }
    Some(slots)
}

fn assign_station_slots(
    layouts: &[f32],
    count: usize,
    selected_tile: Option<usize>,
    active_slot: usize,
    radio_on: bool,
    carousel: Option<Carousel>,
    memory: Option<&SlotMemory>,
) -> (Vec<usize>, bool) {
    if let Some(slots) = try_station_slots_for_layout(layouts, count, carousel) {
        return (slots, true);
    }
    if layouts.len() == 1 {
        if radio_on && count > 1 && active_slot < count {
            return (vec![active_slot], true);
        }
        if let Some(slots) = remembered_station_slots(layouts, count, memory) {
            return (slots, false);
        }
        return (vec![0], false);
    }
    if radio_on
        && count > 1
        && active_slot < count
        && let Some(sel) = selected_tile
        && let Some(&sel_x) = layouts.get(sel)
        && sel_x.is_finite()
    {
        let Some(spacing) = tile_spacing(layouts, carousel) else {
            return (vec![active_slot; layouts.len()], true);
        };
        let offset = |x: f32, turn: usize| {
            let cells = ((x - sel_x) / spacing).round() as i64;
            (active_slot as i64 + cells).rem_euclid(turn as i64) as usize
        };
        // Across the stock stations the offset only works out with the whole turn.
        let turn = carousel
            .map(|c| c.turn)
            .filter(|&turn| {
                layouts
                    .iter()
                    .all(|&x| !x.is_finite() || offset(x, turn) < count)
            })
            .unwrap_or(count);
        let slots = layouts
            .iter()
            .map(|&x| {
                if x.is_finite() {
                    offset(x, turn)
                } else {
                    active_slot
                }
            })
            .collect();
        return (slots, true);
    }
    if let Some(slots) = remembered_station_slots(layouts, count, memory) {
        return (slots, false);
    }
    let slots = (0..layouts.len())
        .map(|index| index.min(count.saturating_sub(1)))
        .collect();
    (slots, false)
}
unsafe fn load_logo(o: &Overlay, art: &mut Art, kind: usize) {
    if kind >= LOGOS.len() {
        return;
    }
    let mut width = 0;
    let mut height = 0;
    if kind == 0 {
        if art.logos[0] && art.custom_logo_uploaded == Some(art.custom_logo_rev) {
            return;
        }
        if art.logos[0] {
            unsafe { (o.image_release_memory)(o.ctx, LOGO_KEYS[0]) };
            art.logos[0] = false;
        }
        let mut loaded = false;
        if let Some(custom) = art.custom_logo.as_deref() {
            loaded = unsafe {
                (o.image_load_memory)(
                    o.ctx,
                    LOGO_KEYS[0],
                    custom.as_ptr(),
                    custom.len(),
                    &mut width,
                    &mut height,
                )
            } != 0;
        }
        if !loaded {
            loaded = unsafe {
                (o.image_load_memory)(
                    o.ctx,
                    LOGO_KEYS[0],
                    LOGO_CUSTOM.as_ptr(),
                    LOGO_CUSTOM.len(),
                    &mut width,
                    &mut height,
                )
            } != 0;
        }
        art.logos[0] = loaded;
        art.custom_logo_uploaded = Some(art.custom_logo_rev);
        return;
    }
    if art.logos[kind] {
        return;
    }
    let bytes = LOGOS[kind];
    art.logos[kind] = unsafe {
        (o.image_load_memory)(
            o.ctx,
            LOGO_KEYS[kind],
            bytes.as_ptr(),
            bytes.len(),
            &mut width,
            &mut height,
        )
    } != 0;
}
/// Draws the current decoded embedded cover, or the active source's logo
/// (Custom Radio logo while off or before a song starts). Reuses the wheel's
/// decoded-memory texture cache; no disk I/O on the overlay thread.
pub fn draw_art(o: &Overlay, x: f32, y: f32, w: f32, h: f32) -> bool {
    if w <= 0.0 || h <= 0.0 {
        return false;
    }
    let Ok(_life) = LIFETIME.try_read() else {
        return false;
    };
    let Ok(mut art) = ART.try_lock() else {
        return false;
    };
    unsafe {
        let kind = art.logo_kind();
        load_logo(o, &mut art, kind);
        sync_cover(o, &mut art);
        paint_art(
            o,
            &art,
            x,
            y,
            w,
            h,
            art.cover && art.cover_slot == art.active_slot,
        )
    }
}

pub extern "C" fn draw(o: &Overlay) {
    let _ = std::panic::catch_unwind(|| {
        let Ok(_life) = LIFETIME.try_read() else {
            return;
        };
        if HOOK_GATE.load(Ordering::Acquire) == 0 {
            return;
        }
        let Some(s) = crate::SERVICES::get() else {
            return;
        };
        let Ok(mut art) = ART.try_lock() else { return };
        if art.flags & (WHEEL | PAUSED) != WHEEL {
            return;
        }
        // Re-measure live scroll geometry and visibility on every render frame
        // so the logo glides smoothly with the carousel across station switches
        // and never disappears between layout hooks.
        let mut live_indices: Vec<usize> = Vec::with_capacity(art.tiles.len());
        let mut changed = false;
        let mut index = 0usize;
        while index < art.tiles.len() {
            if let Some(fresh) = remeasure_tile(s, art.tiles[index]) {
                art.tiles[index] = fresh;
                if fresh.visible {
                    live_indices.push(index);
                }
                index += 1;
            } else {
                art.tiles.remove(index);
                changed = true;
            }
        }
        if changed {
            store_tile_atoms(&art.tiles);
        }
        if live_indices.is_empty() {
            return;
        }
        // Map slots across ALL carousel tiles (not only currently visible ones), so
        // wheels with more stations than fit on screen (e.g. 28 stations) keep exact
        // slot indices for every station and wraparound twin.
        let all_layouts: Vec<f32> = art.tiles.iter().map(|tile| tile.layout_x).collect();
        let selected_tile = art.tiles.iter().position(|t| t.selected);
        let count = art.station_logos.len();
        let (all_slots, remember) = assign_station_slots(
            &all_layouts,
            count,
            selected_tile,
            art.active_slot,
            radio_on(art.flags),
            art.tiles.first().and_then(|tile| tile.carousel),
            art.slot_memory.as_ref(),
        );
        if remember {
            let cells: Vec<(f32, usize)> = all_layouts
                .iter()
                .copied()
                .zip(all_slots.iter().copied())
                .filter(|(x, _)| x.is_finite())
                .collect();
            if !cells.is_empty() {
                art.slot_memory = Some(SlotMemory { count, cells });
            }
        }
        unsafe {
            sync_cover(o, &mut art);
            for tile_index in live_indices {
                let t = art.tiles[tile_index];
                let r = t.rect;
                let c = t.clip;
                if r.x + r.w <= c.x || r.x >= c.x + c.w {
                    continue;
                }
                let px = r.x * o.width;
                let py = r.y * o.height;
                let pw = r.w * o.width;
                let ph = r.h * o.height;
                (o.push_clip)(
                    o.ctx,
                    c.x * o.width,
                    c.y * o.height,
                    c.w * o.width,
                    c.h * o.height,
                );
                let slot = all_slots.get(tile_index).copied().unwrap_or(0);
                let (own_logo, has_logo) = art
                    .station_logos
                    .get(slot)
                    .map_or((false, false), |logo| (logo.own_logo, logo.bytes.is_some()));
                let allow_cover = t.selected
                    && radio_on(art.flags)
                    && cover_on_wheel(WHEEL_COVER_MODE.load(Ordering::Relaxed), own_logo);
                let mut painted = false;
                if allow_cover && art.cover && art.cover_slot == slot {
                    painted = if art.uses_canvas(true) {
                        (o.canvas_draw)(o.ctx, art.canvas_id, px, py, pw, ph, 1., 1., 1., 1.) != 0
                    } else {
                        (o.image_draw_memory)(o.ctx, COVER_KEY, px, py, pw, ph, 1., 1., 1., 1., 0)
                            != 0
                    };
                }
                if !painted {
                    if has_logo {
                        load_station_logo(o, &mut art, slot);
                        (o.image_draw_memory)(
                            o.ctx,
                            station_logo_key(slot),
                            px,
                            py,
                            pw,
                            ph,
                            1.,
                            1.,
                            1.,
                            1.,
                            0,
                        );
                    } else if t.selected
                        && radio_on(art.flags)
                        && (1..=3).contains(&art.source_media)
                    {
                        let kind = art.source_media as usize;
                        load_logo(o, &mut art, kind);
                        (o.image_draw_memory)(
                            o.ctx,
                            LOGO_KEYS[kind],
                            px,
                            py,
                            pw,
                            ph,
                            1.,
                            1.,
                            1.,
                            1.,
                            0,
                        );
                    } else {
                        load_default_logo(o, &mut art);
                        (o.image_draw_memory)(
                            o.ctx,
                            LOGO_DEFAULT_KEY,
                            px,
                            py,
                            pw,
                            ph,
                            1.,
                            1.,
                            1.,
                            1.,
                            0,
                        );
                    }
                }
                (o.pop_clip)(o.ctx);
            }
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::tests::{put, registry_services};
    #[test]
    fn radio_off_uses_logo_even_with_cached_album_art() {
        use crate::backend::{POWERED, SELECTED, VALID};
        let on = VALID | SELECTED | POWERED | WHEEL;
        let mut art = Art {
            revision: 42,
            bytes: vec![1],
            rgba: Vec::new(),
            rgba_w: 0,
            rgba_h: 0,
            canvas_id: 7,
            canvas_w: 192,
            canvas_h: 192,
            canvas_ready: true,
            uploaded: Some(42),
            cover: true,
            logos: [true; 4],
            default_logo: false,
            custom_logo: None,
            custom_logo_rev: 0,
            custom_logo_uploaded: Some(0),
            station_logos: Vec::new(),
            station_logo_rev: 0,
            active_slot: 0,
            cover_slot: usize::MAX,
            source_media: 0,
            flags: on,
            tiles: Vec::new(),
            slot_memory: None,
        };
        assert_eq!(art.image_key(true), COVER_KEY);
        assert!(art.uses_canvas(true));
        for flags in [on & !POWERED, on & !SELECTED, on & !VALID, 0] {
            art.flags = flags;
            assert_eq!(art.image_key(true), LOGO_KEYS[0]);
            assert!(!art.uses_canvas(true));
        }
        // Power-on restores an unchanged cover without needing a new revision.
        art.flags = on;
        assert_eq!(art.image_key(true), COVER_KEY);
        assert!(art.uses_canvas(true));
        // wheel_cover=0 keeps the station logo on the wheel while the card still has its cover.
        assert_eq!(art.image_key(false), LOGO_KEYS[0]);
        assert!(!art.uses_canvas(false));
        assert!(!cover_on_wheel(0, false) && !cover_on_wheel(0, true));
        assert!(cover_on_wheel(1, false) && !cover_on_wheel(1, true));
        assert!(cover_on_wheel(2, false) && cover_on_wheel(2, true));
        art.cover = false;
        assert_eq!(art.image_key(true), LOGO_KEYS[0]);
        assert!(!art.uses_canvas(true));
        for source in 1..=3 {
            art.source_media = source;
            assert_eq!(art.image_key(true), LOGO_KEYS[source as usize]);
        }
        art.flags = on & !POWERED;
        art.source_media = 1;
        assert_eq!(art.image_key(true), LOGO_KEYS[0]);
    }
    fn word(at: usize, v: usize) {
        put(at, &(v as u64).to_le_bytes());
    }
    fn number(at: usize, v: u32) {
        put(at, &v.to_le_bytes());
    }
    fn rect(at: usize, x: f32, y: f32, w: f32, h: f32) {
        put(
            at + 0x118,
            &[w, h, x, y]
                .into_iter()
                .flat_map(f32::to_le_bytes)
                .collect::<Vec<_>>(),
        );
    }
    #[test]
    fn large_radio_registry_tracks_scrolling_and_refuses_ambiguous_or_recycled_tiles() {
        let s = registry_services();
        let context = 0x900000000;
        let slots = context + 0x10000;
        let count = 2223;
        put(slots, &vec![0; count * 8]);
        let make = |index: usize, class: usize, name: u32| {
            let w = context + 0x20000 + index * 0x400;
            put(w, &[0; 0x220]);
            word(slots + index * 8, w);
            word(w, s.host.base + class);
            number(w + 0x80, SCREEN);
            number(w + 0x130, index as u32);
            number(w + 0x134, name);
            w
        };
        make(0, 0x619f590, 0xd07eca29);
        for (i, n) in NAMES.iter().enumerate() {
            make(2100 + i, TEXT, *n);
        }
        let list = make(2200, LIST, 0x01d5b133);
        let viewport = make(2201, 0x6311690, 0x36f95c45);
        let cell = make(2202, 0x6310470, 1);
        let content = make(2203, 0x6310470, 0x9b7884f6);
        let image = make(2204, IMAGE, 0xfdfa48e7);
        word(image + 0x70, content);
        word(content + 0x70, cell);
        word(cell + 0x70, list);
        word(list + 0x70, viewport);
        word(viewport + 0x70, context + 0x18);
        let ancestors = [image, content, cell, list, viewport, context + 0x18];
        for w in ancestors {
            put(w + 0x155, &[1]);
        }
        number(list + 0x1c4, 25);
        rect(context + 0x18, 0., 0., 3840., 2160.);
        rect(viewport, 1308., 64., 1224., 232.);
        rect(list, 1060., 64., 6184., 232.);
        rect(content, 2060., 72., 216., 216.);
        assert_eq!(
            fields(&s, context, slots, count),
            Some([Some(2100), Some(2101), Some(2102)])
        );
        assert_eq!(selected(&s, context), Some(true));
        REGISTRY.with(|r| {
            let r = r.borrow();
            let t = tile(&s, r.as_ref().unwrap()).unwrap();
            assert!((t.rect.x * 1280. - 604.).abs() < 0.01);
            assert!((t.rect.y * 720. - 24.).abs() < 0.01);
            assert!(t.visible);
            // Tab can hide a carousel ancestor while retaining its geometry,
            // station selection and active radio app. Never paint through it.
            for w in ancestors {
                put(w + 0x155, &[0]);
                let hidden = tile(&s, r.as_ref().unwrap()).unwrap();
                assert!(hidden.selected);
                assert!(!hidden.visible, "hidden ancestor {w:x}");
                put(w + 0x155, &[1]);
            }
            assert!(tile(&s, r.as_ref().unwrap()).unwrap().visible);
            // Unreadable parents and malformed cycles fail closed.
            word(viewport + 0x70, context + 0x800000);
            assert!(!tile(&s, r.as_ref().unwrap()).unwrap().visible);
            word(viewport + 0x70, list);
            assert!(!tile(&s, r.as_ref().unwrap()).unwrap().visible);
            word(viewport + 0x70, context + 0x18);
        });
        rect(list, 812., 64., 6184., 232.);
        assert_eq!(selected(&s, context), Some(false));
        word(image + 0x178, 42);
        assert_eq!(selected(&s, context), None); // stock artwork
        word(image + 0x178, 0);
        let duplicate = make(2205, IMAGE, 0xfdfa48e7);
        word(duplicate + 0x70, content);
        REGISTRY.with(|r| *r.borrow_mut() = None);
        assert!(fields(&s, context, slots, count).is_some());
        assert_eq!(selected(&s, context), None);
        word(duplicate + 0x178, 42);
        number(image + 0x130, 77);
        assert_eq!(selected(&s, context), None);
        number(image + 0x130, 2204);
        make(2206, TEXT, NAMES[0]);
        REGISTRY.with(|r| *r.borrow_mut() = None);
        assert_eq!(fields(&s, context, slots, count), None);
    }

    #[test]
    fn remeasure_tracks_live_carousel_scroll_and_supports_wraparound_twin_cell() {
        let s = registry_services();
        let context = 0x910000000;
        let slots = context + 0x10000;
        let count = 16;
        put(slots, &vec![0; count * 8]);
        let make = |index: usize, class: usize, name: u32| {
            let w = context + 0x20000 + index * 0x400;
            put(w, &[0; 0x220]);
            word(slots + index * 8, w);
            word(w, s.host.base + class);
            number(w + 0x80, SCREEN);
            number(w + 0x130, index as u32);
            number(w + 0x134, name);
            put(w + 0x155, &[1]);
            w
        };
        for (i, n) in NAMES.iter().enumerate() {
            make(i, TEXT, *n);
        }
        let list = make(3, LIST, 0x01d5b133);
        let viewport = make(4, 0x6311690, 0x36f95c45);
        let cell_a = make(5, 0x6310470, 1);
        let content_a = make(6, 0x6310470, 0x9b7884f6);
        let image_a = make(7, IMAGE, 0xfdfa48e7);
        let cell_b = make(8, 0x6310470, 2);
        let content_b = make(9, 0x6310470, 0x9b7884f6);
        let image_b = make(10, IMAGE, 0xfdfa48e7);
        put(context + 0x18 + 0x155, &[1]);
        word(viewport + 0x70, context + 0x18);
        word(list + 0x70, viewport);
        word(cell_a + 0x70, list);
        word(content_a + 0x70, cell_a);
        word(image_a + 0x70, content_a);
        word(cell_b + 0x70, list);
        word(content_b + 0x70, cell_b);
        word(image_b + 0x70, content_b);
        number(list + 0x1c4, 25);
        rect(context + 0x18, 0., 0., 3840., 2160.);
        rect(viewport, 1308., 64., 1224., 232.);
        rect(list, 1060., 64., 6184., 232.);
        rect(content_a, 2060., 72., 216., 216.);
        rect(content_b, 2060. - 23. * 248., 72., 216., 216.);

        REGISTRY.with(|r| *r.borrow_mut() = None);
        assert!(fields(&s, context, slots, count).is_some());
        // Both primary and wraparound twin cells in distinct containers are accepted.
        let found = REGISTRY
            .with(|r| discover_tiles(&s, r.borrow().as_ref().unwrap()))
            .unwrap();
        assert!(found.len() >= 2);
        assert_eq!(selected(&s, context), Some(true));
        let carousel = found[0].carousel.unwrap();
        assert_eq!(carousel.turn, 23);
        assert_eq!(
            tile_spacing(&[found[0].layout_x, found[1].layout_x], Some(carousel)),
            Some(248.)
        );

        // Live remeasure tracks smooth list scrolling without re-running layout().
        rect(list, 812., 64., 6184., 232.);
        let moved = remeasure_tile(&s, found[0]).unwrap();
        assert!(!moved.selected);
        assert!(moved.visible);
        assert!((moved.rect.x * 3840. - (2060. + 812. - 1308.)).abs() < 0.01);

        // Hiding an ancestor hides the remeasured tile immediately.
        put(viewport + 0x155, &[0]);
        assert!(!remeasure_tile(&s, moved).unwrap().visible);
        put(viewport + 0x155, &[1]);

        // Rebinding the image to stock art invalidates the cached tile.
        word(image_a + 0x178, 99);
        assert!(remeasure_tile(&s, moved).is_none());
        word(image_a + 0x178, 0);

        // Separate stations add more empty (logo-less) cells: all of them are accepted.
        let cell_c = make(11, 0x6310470, 3);
        let content_c = make(12, 0x6310470, 0x9b7884f6);
        let image_c = make(13, IMAGE, 0xfdfa48e7);
        word(cell_c + 0x70, list);
        word(content_c + 0x70, cell_c);
        word(image_c + 0x70, content_c);
        rect(content_c, 2060., 72., 216., 216.);
        REGISTRY.with(|r| *r.borrow_mut() = None);
        assert!(fields(&s, context, slots, count).is_some());
        let found = REGISTRY
            .with(|r| discover_tiles(&s, r.borrow().as_ref().unwrap()))
            .unwrap();
        assert_eq!(found.len(), 3);
        assert!(selected(&s, context).is_some());
    }

    #[test]
    fn station_slots_follow_carousel_geometry_and_wraparound_twins() {
        let spacing = 248.0f32;
        let offset = 1234.0f32;
        // Custom + 4 extras: wheel slots 22..26, plus the wraparound twin of slot 26.
        let mut layouts: Vec<f32> = (22..27)
            .map(|slot| offset + slot as f32 * spacing)
            .collect();
        layouts.push(offset - spacing);
        assert_eq!(
            try_station_slots_for_layout(&layouts, 5, None).unwrap(),
            vec![0, 1, 2, 3, 4, 4]
        );
        // Custom hidden: extras take slots 22..25 of a 26-entry wheel.
        let mut hidden: Vec<f32> = (22..26)
            .map(|slot| offset + slot as f32 * spacing)
            .collect();
        hidden.push(offset - spacing);
        assert_eq!(
            try_station_slots_for_layout(&hidden, 4, None).unwrap(),
            vec![0, 1, 2, 3, 3]
        );
        // A single station (and its twin) always maps to Custom's slot.
        assert_eq!(
            try_station_slots_for_layout(&[100.0, 100.0 - 23.0 * spacing], 1, None).unwrap(),
            vec![0, 0]
        );
        // 28 separate stations with 23 stock stations and unaligned origin still map
        // identically, including the left wraparound twin of station 27 (slot 27).
        let base = 1357.0f32;
        let mut many: Vec<f32> = (23..51).map(|slot| base + slot as f32 * spacing).collect();
        many.push(base - spacing);
        let mapped = try_station_slots_for_layout(&many, 28, None).unwrap();
        let mut expected: Vec<usize> = (0..28).collect();
        expected.push(27);
        assert_eq!(mapped, expected);
        // Fallback anchor when only a subset of tiles is available while scrolling.
        let subset = vec![
            base + 11.0 * spacing,
            base + 12.0 * spacing,
            base + 13.0 * spacing,
        ];
        assert_eq!(
            assign_station_slots(&subset, 28, Some(1), 12, true, None, None).0,
            vec![11, 12, 13]
        );
        assert_eq!(
            assign_station_slots(&[base + 7.0 * spacing], 28, Some(0), 7, true, None, None).0,
            vec![7]
        );
    }

    #[test]
    fn missing_tiles_keep_the_other_logos_in_place() {
        let (spacing, base) = (248.0f32, 1357.0f32);
        // As read from the list widget: 232 wide cells with a 16 wide gap between them.
        let wheel = |cells: u32| Carousel::new(cells as f32 * spacing - 16., cells, 216.);
        assert!(wheel(25).is_some());
        assert!(Carousel::new(100., 25, 216.).is_none());

        // Two stations, the second one's own tile gone: its twin is left, 23 cells before the first.
        let twin = [2060., 2060. - 23. * spacing];
        for selected in [None, Some(0), Some(1)] {
            for active in [0, 1] {
                assert_eq!(
                    assign_station_slots(&twin, 2, selected, active, true, wheel(26), None).0,
                    vec![0, 1]
                );
            }
        }

        // 28 stations after 23 stock cells. The middle one of three is gone.
        let wheel = wheel(53);
        assert_eq!(
            assign_station_slots(&[2060., 2556.], 28, Some(0), 11, true, wheel, None).0,
            vec![11, 13]
        );
        // Only the selected tile is left.
        assert_eq!(
            assign_station_slots(&[2060.], 28, Some(0), 11, true, wheel, None).0,
            vec![11]
        );
        // The last station's twin sits on the far side of the stock stations.
        let across: Vec<f32> = [-1., 23., 24., 25.]
            .iter()
            .map(|cell| base + cell * spacing)
            .collect();
        assert_eq!(
            assign_station_slots(&across, 28, Some(1), 0, true, wheel, None).0,
            vec![27, 0, 1, 2]
        );
        // Any single tile may go missing in the middle, with no help from the selection.
        let all: Vec<f32> = (23..51).map(|cell| base + cell as f32 * spacing).collect();
        for gone in 1..27 {
            let mut tiles = all.clone();
            tiles.remove(gone);
            let expected: Vec<usize> = (0..28).filter(|&slot| slot != gone).collect();
            assert_eq!(
                assign_station_slots(&tiles, 28, None, usize::MAX, false, wheel, None).0,
                expected
            );
        }
    }

    #[test]
    fn missing_unanchored_tile_keeps_last_known_slot_map() {
        let (spacing, base) = (248.0f32, 1357.0f32);
        let wheel = |cells: u32| Carousel::new(cells as f32 * spacing - 16., cells, 216.);
        let wheel = wheel(28);
        let full: Vec<f32> = (23..26).map(|cell| base + cell as f32 * spacing).collect();
        let (full_slots, remember) =
            assign_station_slots(&full, 3, None, usize::MAX, false, wheel, None);
        assert!(remember);
        assert_eq!(full_slots, vec![0, 1, 2]);
        let memory = SlotMemory {
            count: 3,
            cells: full.into_iter().zip(full_slots).collect(),
        };
        let missing = vec![base + 24.0 * spacing, base + 25.0 * spacing];
        assert_eq!(
            assign_station_slots(&missing, 3, None, usize::MAX, false, wheel, None).0,
            vec![0, 1]
        );
        let (slots, remember) =
            assign_station_slots(&missing, 3, None, usize::MAX, false, wheel, Some(&memory));
        assert!(!remember);
        assert_eq!(slots, vec![1, 2]);
    }

    #[test]
    fn custom_logo_validation_rejects_traversal_and_invalid_image_bytes() {
        assert!(is_safe_logo_filename("logo.png"));
        assert!(is_safe_logo_filename("my-station_2.jpg"));
        for bad in [
            "",
            ".",
            "..",
            "../logo.png",
            "sub/logo.png",
            "a\\b.png",
            "c:logo.png",
        ] {
            assert!(!is_safe_logo_filename(bad), "should reject {bad:?}");
        }
        assert!(looks_like_logo_image(&[
            0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A
        ]));
        assert!(looks_like_logo_image(&[0xFF, 0xD8, 0xFF, 0xE0]));
        assert!(looks_like_logo_image(b"RIFF\x00\x00\x00\x00WEBP"));
        assert!(!looks_like_logo_image(b"not an image"));
        assert!(!looks_like_logo_image(&[]));
    }

    #[test]
    fn logo_falls_back_to_generated_first_song_cover() {
        assert_eq!(
            logo_candidates("logo.png"),
            vec!["logo.png", AUTO_LOGO_FILE]
        );
        assert_eq!(logo_candidates(AUTO_LOGO_FILE), vec![AUTO_LOGO_FILE]);
        assert!(logo_candidates("").is_empty());
        assert!(logo_candidates("../logo.png").is_empty());
    }
}
