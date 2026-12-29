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
static TILE_IMAGES: [AtomicUsize; 2] = [AtomicUsize::new(0), AtomicUsize::new(0)];
static TILE_CONTEXT: AtomicUsize = AtomicUsize::new(0);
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
        let Some(dir) = data_dir.as_ref() else { continue };
        let path = dir.join(candidate);
        let Ok(meta) = std::fs::metadata(&path) else { continue };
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
#[derive(Clone, Copy, Default)]
struct Tile {
    rect: Rect,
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
    let mut rect = Rect::read(s, content)?;
    // Children retain their layout origin while the carousel scrolls its list.
    rect.x += scroll.x - clip.x;
    rect.y += scroll.y - clip.y;
    let selected = (rect.x + rect.w * 0.5 - (clip.x + clip.w * 0.5)).abs() < 2.;
    Some(Tile {
        rect: rect.normalized(root)?,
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
        || s.u32(cached.list + 0x1c4)? != 25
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
fn discover_tiles(s: &Services, r: &Registry) -> Option<[Option<Tile>; 2]> {
    let list = widget(s, r, r.list, LIST, 0x01d5b133)?;
    // 23 broadcast stations plus the two wraparound cells. A different list is
    // not the new station's carousel and must not be painted or rebound.
    if s.u32(list + 0x1c4)? != 25 {
        return None;
    }
    let viewport = s.ptr(list + 0x70)?;
    if s.ptr(viewport)? != s.host.base + 0x6311690 {
        return None;
    }
    // Custom Radio is appended at the end of the 23-station list, so the 25-cell
    // carousel can legitimately contain both the primary cell and its wraparound
    // twin in a distinct cell container. Duplicate empty images inside the same
    // cell/content or more than two empty cells still fail closed.
    let mut slots: [Option<(usize, usize, usize)>; 2] = [None, None];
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
        if slots[0].is_none() {
            slots[0] = Some((w, content, cell));
        } else if slots[1].is_none() {
            let (_, prev_content, prev_cell) = slots[0].unwrap();
            if content == prev_content || cell == prev_cell {
                return None;
            }
            slots[1] = Some((w, content, cell));
        } else {
            return None;
        }
    }
    if slots[0].is_none() {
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
    let mut out = [None; 2];
    for (dst, src) in out.iter_mut().zip(slots) {
        if let Some((image, content, cell)) = src {
            *dst = Some(measure_tile(s, r.context, viewport, list, cell, content, image)?);
        }
    }
    Some(out)
}
#[cfg(test)]
fn tile(s: &Services, r: &Registry) -> Option<Tile> {
    discover_tiles(s, r)?[0]
}
pub fn selected(s: &Services, context: usize) -> Option<bool> {
    REGISTRY.with(|r| {
        let r = r.borrow();
        let r = r.as_ref()?;
        (r.context == context).then_some(())?;
        let tiles = discover_tiles(s, r)?;
        Some(tiles.into_iter().flatten().any(|t| t.selected))
    })
}
fn store_tile_atoms(tiles: &[Option<Tile>; 2]) {
    TILE_IMAGES[0].store(tiles[0].map_or(0, |t| t.image), Ordering::Relaxed);
    TILE_IMAGES[1].store(tiles[1].map_or(0, |t| t.image), Ordering::Relaxed);
    let ctx = tiles[0]
        .or(tiles[1])
        .map_or(0, |t| t.context);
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
            art.tiles = tiles;
        }
        return Some(tiles.into_iter().flatten().any(|t| t.selected));
    }
    // Transient layout states while scrolling (e.g., another icon briefly unbound)
    // must not wipe a still-valid cached Custom tile. Re-verify existing slots first.
    if let Ok(mut art) = ART.try_lock() {
        let mut kept = [None; 2];
        for (dst, prev) in kept.iter_mut().zip(art.tiles) {
            if let Some(prev) = prev {
                *dst = remeasure_tile(s, prev);
            }
        }
        art.tiles = kept;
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
    TILE_IMAGES.iter().any(|slot| {
        let image = slot.load(Ordering::Relaxed);
        image != 0 && visible(s, image, context + 0x18)
    })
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
    custom_logo: Option<Vec<u8>>,
    custom_logo_rev: u64,
    custom_logo_uploaded: Option<u64>,
    source_media: u32,
    flags: u32,
    tiles: [Option<Tile>; 2],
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
        radio_on(self.flags) && allow_cover && self.cover && self.canvas_ready && self.canvas_id != 0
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
    custom_logo: None,
    custom_logo_rev: 0,
    custom_logo_uploaded: None,
    source_media: 0,
    flags: 0,
    tiles: [None, None],
});
pub fn publish(runtime: *mut c_void, info: Option<&Info>, flags: u32) {
    let Ok(mut art) = ART.try_lock() else { return };
    art.flags = flags;
    let Some(info) = info else { return };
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
        return;
    }
    if info.title[0] == 0 && info.artist[0] == 0 {
        art.bytes.clear();
        art.rgba_w = 0;
        art.rgba_h = 0;
        return;
    }
    // Prefer pre-decoded RGBA8 pixels so the render thread updates a persistent
    // streaming GPU canvas in-place without decoding JPEG or recreating textures.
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
        art.rgba.resize(rgba_len, 0);
        let copied = unsafe {
            spotify_radio_artwork_rgba(
                runtime,
                info.artwork_revision,
                art.rgba.as_mut_ptr(),
                rgba_len,
                &mut w,
                &mut h,
            )
        };
        if copied == rgba_len {
            art.rgba_w = w;
            art.rgba_h = h;
            art.bytes.clear();
            art.revision = info.artwork_revision;
            return;
        }
    }
    // Fallback for minimal-deps builds without gdk-pixbuf: pass encoded JPEG/PNG bytes.
    let n = unsafe {
        spotify_radio_artwork(runtime, info.artwork_revision, std::ptr::null_mut(), 0)
    };
    if n == 0 || n > 4 * 1024 * 1024 {
        return;
    }
    let mut bytes = vec![0; n];
    if unsafe {
        spotify_radio_artwork(runtime, info.artwork_revision, bytes.as_mut_ptr(), n)
    } == n
    {
        art.bytes = bytes;
        art.rgba_w = 0;
        art.rgba_h = 0;
        art.revision = info.artwork_revision;
    }
}
unsafe fn sync_cover(o: &Overlay, art: &mut Art) {
    if art.uploaded == Some(art.revision) {
        return;
    }
    art.uploaded = Some(art.revision);
    if art.rgba_w > 0
        && art.rgba_h > 0
        && art.rgba.len() == (art.rgba_w as usize).saturating_mul(art.rgba_h as usize).saturating_mul(4)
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
            (o.image_draw_memory)(o.ctx, art.image_key(allow_cover), x, y, w, h, 1., 1., 1., 1., 0) != 0
        }
    }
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
        paint_art(o, &art, x, y, w, h, true)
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
        let mut live_tiles = [None; 2];
        let mut any_visible = false;
        let mut changed = false;
        for (dst, cached) in live_tiles.iter_mut().zip(art.tiles.iter_mut()) {
            if let Some(prev) = *cached {
                if let Some(fresh) = remeasure_tile(s, prev) {
                    *cached = Some(fresh);
                    if fresh.visible {
                        *dst = Some(fresh);
                        any_visible = true;
                    }
                } else {
                    *cached = None;
                    changed = true;
                }
            }
        }
        if changed {
            store_tile_atoms(&art.tiles);
        }
        if !any_visible {
            return;
        }
        let allow_cover = cover_on_wheel(
            WHEEL_COVER_MODE.load(Ordering::Relaxed),
            art.custom_logo.is_some(),
        );
        unsafe {
            let kind = art.logo_kind();
            load_logo(o, &mut art, kind);
            sync_cover(o, &mut art);
            for t in live_tiles.into_iter().flatten() {
                let r = t.rect;
                let c = t.clip;
                if r.x + r.w <= c.x || r.x >= c.x + c.w {
                    continue;
                }
                (o.push_clip)(
                    o.ctx,
                    c.x * o.width,
                    c.y * o.height,
                    c.w * o.width,
                    c.h * o.height,
                );
                paint_art(
                    o,
                    &art,
                    r.x * o.width,
                    r.y * o.height,
                    r.w * o.width,
                    r.h * o.height,
                    allow_cover,
                );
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
            custom_logo: None,
            custom_logo_rev: 0,
            custom_logo_uploaded: Some(0),
            source_media: 0,
            flags: on,
            tiles: [None, None],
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
        let found = REGISTRY.with(|r| discover_tiles(&s, r.borrow().as_ref().unwrap())).unwrap();
        assert!(found[0].is_some() && found[1].is_some());
        assert_eq!(selected(&s, context), Some(true));

        // Live remeasure tracks smooth list scrolling without re-running layout().
        rect(list, 812., 64., 6184., 232.);
        let moved = remeasure_tile(&s, found[0].unwrap()).unwrap();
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

        // Three empty cells still fail closed as ambiguous.
        let cell_c = make(11, 0x6310470, 3);
        let content_c = make(12, 0x6310470, 0x9b7884f6);
        let image_c = make(13, IMAGE, 0xfdfa48e7);
        word(cell_c + 0x70, list);
        word(content_c + 0x70, cell_c);
        word(image_c + 0x70, content_c);
        REGISTRY.with(|r| *r.borrow_mut() = None);
        assert!(fields(&s, context, slots, count).is_some());
        assert_eq!(selected(&s, context), None);
    }

    #[test]
    fn custom_logo_validation_rejects_traversal_and_invalid_image_bytes() {
        assert!(is_safe_logo_filename("logo.png"));
        assert!(is_safe_logo_filename("my-station_2.jpg"));
        for bad in ["", ".", "..", "../logo.png", "sub/logo.png", "a\\b.png", "c:logo.png"] {
            assert!(!is_safe_logo_filename(bad), "should reject {bad:?}");
        }
        assert!(looks_like_logo_image(&[0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A]));
        assert!(looks_like_logo_image(&[0xFF, 0xD8, 0xFF, 0xE0]));
        assert!(looks_like_logo_image(b"RIFF\x00\x00\x00\x00WEBP"));
        assert!(!looks_like_logo_image(b"not an image"));
        assert!(!looks_like_logo_image(&[]));
    }

    #[test]
    fn logo_falls_back_to_generated_first_song_cover() {
        assert_eq!(logo_candidates("logo.png"), vec!["logo.png", AUTO_LOGO_FILE]);
        assert_eq!(logo_candidates(AUTO_LOGO_FILE), vec![AUTO_LOGO_FILE]);
        assert!(logo_candidates("").is_empty());
        assert!(logo_candidates("../logo.png").is_empty());
    }
}
