// SPDX-License-Identifier: GPL-3.0-or-later
// The title owns layout and text. The host paints artwork into the empty radio
// sprite's measured rectangle, clipped to the title's scrolling viewport.
use crate::{
    LIFETIME, Services,
    backend::{Info, PAUSED, WHEEL, now, radio_on, spotify_radio_artwork},
    title::HOOK_GATE,
};
use pengvin_mod::overlay::Overlay;
use std::{
    cell::RefCell,
    ffi::c_void,
    path::{Path, PathBuf},
    sync::{
        Mutex,
        atomic::{AtomicUsize, Ordering},
    },
    time::SystemTime,
};
const SCREEN: u32 = 0x2c790e9c;
const TEXT: usize = 0x61a2c90;
const IMAGE: usize = 0x619dba0;
const LIST: usize = 0x631b060;
const NAMES: [u32; 3] = [0xf73ec61a, 0x9809dd82, 0x9cd9cb41];
static TILE_DIAG: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
static TILE_IMAGE: AtomicUsize = AtomicUsize::new(0);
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

struct LogoWatcher {
    data_dir: Option<PathBuf>,
    filename: String,
    last_check_ns: u64,
    file_len: u64,
    modified: Option<SystemTime>,
    loaded_custom: bool,
}
static LOGO_WATCHER: Mutex<LogoWatcher> = Mutex::new(LogoWatcher {
    data_dir: None,
    filename: String::new(),
    last_check_ns: 0,
    file_len: 0,
    modified: None,
    loaded_custom: false,
});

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
    }
    let path = if is_safe_logo_filename(name) {
        watcher.data_dir.as_ref().map(|dir| dir.join(name))
    } else {
        None
    };
    if let Some(path) = path
        && let Ok(meta) = std::fs::metadata(&path)
        && meta.is_file()
        && meta.len() > 0
        && meta.len() <= MAX_LOGO_BYTES as u64
    {
        let len = meta.len();
        let mtime = meta.modified().ok();
        if watcher.loaded_custom && watcher.file_len == len && watcher.modified == mtime {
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
    at: u64,
    image: usize,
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
fn tile(s: &Services, r: &Registry) -> Option<Tile> {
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
    let clip = Rect::read(s, viewport)?;
    let scroll = Rect::read(s, list)?;
    let root = Rect::read(s, r.context + 0x18)?;
    let mut empty = None;
    for index in &r.images {
        let w = widget(s, r, *index, IMAGE, 0xfdfa48e7)?;
        // This private station is the only broadcast icon with no texture
        // binding. An absent/ambiguous binding fails closed.
        if s.u64(w + 0x178)? != 0 {
            continue;
        }
        let content = s.ptr(w + 0x70)?;
        let cell = s.ptr(content + 0x70)?;
        if s.ptr(cell + 0x70) != Some(list) {
            continue;
        }
        if empty.replace((w, content)).is_some() {
            return None;
        }
    }
    let Some((image, content)) = empty else {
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
    };
    let mut rect = Rect::read(s, content)?;
    // Children retain their layout origin while the carousel scrolls its list.
    rect.x += scroll.x - clip.x;
    rect.y += scroll.y - clip.y;
    let selected = (rect.x + rect.w * 0.5 - (clip.x + clip.w * 0.5)).abs() < 2.;
    Some(Tile {
        rect: rect.normalized(root)?,
        clip: clip.normalized(root)?,
        selected,
        visible: visible(s, image, r.context + 0x18),
        at: now(),
        image,
        context: r.context,
    })
}
pub fn selected(s: &Services, context: usize) -> Option<bool> {
    REGISTRY.with(|r| {
        let r = r.borrow();
        let r = r.as_ref()?;
        (r.context == context).then_some(())?;
        Some(tile(s, r)?.selected)
    })
}
pub fn update(s: &Services, context: usize) -> Option<bool> {
    let tile = REGISTRY.with(|r| {
        let r = r.borrow();
        let r = r.as_ref()?;
        (r.context == context).then_some(())?;
        tile(s, r)
    });
    TILE_IMAGE.store(tile.map_or(0, |t| t.image), Ordering::Relaxed);
    TILE_CONTEXT.store(tile.map_or(0, |t| t.context), Ordering::Relaxed);
    if let Ok(mut art) = ART.try_lock() {
        art.tile = tile.unwrap_or_default();
    }
    tile.map(|t| t.selected)
}
/// The radio carousel was measured and every ancestor is visible now. Re-checking the
/// cached widget each tick avoids a stale 250 ms timestamp disabling the wheel controls
/// and HUD while the wheel stays open.
pub fn tile_visible(s: &Services) -> bool {
    let image = TILE_IMAGE.load(Ordering::Relaxed);
    let context = TILE_CONTEXT.load(Ordering::Relaxed);
    image != 0 && context != 0 && visible(s, image, context + 0x18)
}
struct Art {
    revision: u64,
    bytes: Vec<u8>,
    uploaded: Option<u64>,
    cover: bool,
    logos: [bool; 4],
    custom_logo: Option<Vec<u8>>,
    custom_logo_rev: u64,
    custom_logo_uploaded: Option<u64>,
    source_media: u32,
    flags: u32,
    tile: Tile,
}
impl Art {
    fn logo_kind(&self) -> usize {
        if !radio_on(self.flags) || self.source_media > 3 {
            0
        } else {
            self.source_media as usize
        }
    }
    fn image_key(&self) -> u64 {
        if !radio_on(self.flags) {
            return LOGO_KEYS[0];
        }
        if self.cover {
            COVER_KEY
        } else {
            LOGO_KEYS[self.logo_kind()]
        }
    }
}
static ART: Mutex<Art> = Mutex::new(Art {
    revision: 0,
    bytes: Vec::new(),
    uploaded: None,
    cover: false,
    logos: [false; 4],
    custom_logo: None,
    custom_logo_rev: 0,
    custom_logo_uploaded: None,
    source_media: 0,
    flags: 0,
    tile: Tile {
        rect: Rect {
            x: 0.,
            y: 0.,
            w: 0.,
            h: 0.,
        },
        clip: Rect {
            x: 0.,
            y: 0.,
            w: 0.,
            h: 0.,
        },
        selected: false,
        visible: false,
        at: 0,
        image: 0,
        context: 0,
    },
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
    art.revision = info.artwork_revision;
    art.bytes.clear();
    if info.title[0] == 0 && info.artist[0] == 0 {
        return;
    }
    let n = unsafe { spotify_radio_artwork(runtime, art.revision, std::ptr::null_mut(), 0) };
    if n == 0 || n > 4 * 1024 * 1024 {
        return;
    }
    let mut bytes = vec![0; n];
    if unsafe { spotify_radio_artwork(runtime, art.revision, bytes.as_mut_ptr(), n) } == n {
        art.bytes = bytes;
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
    let mut width = 0;
    let mut height = 0;
    unsafe {
        let kind = art.logo_kind();
        load_logo(o, &mut art, kind);
        if art.uploaded != Some(art.revision) {
            (o.image_release_memory)(o.ctx, COVER_KEY);
            art.cover = !art.bytes.is_empty()
                && (o.image_load_memory)(
                    o.ctx,
                    COVER_KEY,
                    art.bytes.as_ptr(),
                    art.bytes.len(),
                    &mut width,
                    &mut height,
                ) != 0;
            art.uploaded = Some(art.revision);
        }
        (o.image_draw_memory)(o.ctx, art.image_key(), x, y, w, h, 1., 1., 1., 1., 0) != 0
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
        let Ok(mut art) = ART.try_lock() else { return };
        if art.flags & (WHEEL | PAUSED) != WHEEL
            || !art.tile.visible
            || art.tile.at == 0
            || now().saturating_sub(art.tile.at) > 200_000_000
        {
            return;
        }
        let mut w = 0;
        let mut h = 0;
        unsafe {
            let kind = art.logo_kind();
            load_logo(o, &mut art, kind);
            if art.uploaded != Some(art.revision) {
                (o.image_release_memory)(o.ctx, COVER_KEY);
                art.cover = !art.bytes.is_empty()
                    && (o.image_load_memory)(
                        o.ctx,
                        COVER_KEY,
                        art.bytes.as_ptr(),
                        art.bytes.len(),
                        &mut w,
                        &mut h,
                    ) != 0;
                art.uploaded = Some(art.revision);
            }
            let r = art.tile.rect;
            let c = art.tile.clip;
            (o.push_clip)(
                o.ctx,
                c.x * o.width,
                c.y * o.height,
                c.w * o.width,
                c.h * o.height,
            );
            (o.image_draw_memory)(
                o.ctx,
                art.image_key(),
                r.x * o.width,
                r.y * o.height,
                r.w * o.width,
                r.h * o.height,
                1.,
                1.,
                1.,
                1.,
                0,
            );
            (o.pop_clip)(o.ctx);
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
            uploaded: Some(42),
            cover: true,
            logos: [true; 4],
            custom_logo: None,
            custom_logo_rev: 0,
            custom_logo_uploaded: Some(0),
            source_media: 0,
            flags: on,
            tile: Tile::default(),
        };
        assert_eq!(art.image_key(), COVER_KEY);
        for flags in [on & !POWERED, on & !SELECTED, on & !VALID, 0] {
            art.flags = flags;
            assert_eq!(art.image_key(), LOGO_KEYS[0]);
        }
        // Power-on restores an unchanged cover without needing a new revision.
        art.flags = on;
        assert_eq!(art.image_key(), COVER_KEY);
        art.cover = false;
        assert_eq!(art.image_key(), LOGO_KEYS[0]);
        for source in 1..=3 {
            art.source_media = source;
            assert_eq!(art.image_key(), LOGO_KEYS[source as usize]);
        }
        art.flags = on & !POWERED;
        art.source_media = 1;
        assert_eq!(art.image_key(), LOGO_KEYS[0]);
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
}
