// SPDX-License-Identifier: GPL-3.0-or-later
// Use the title's localized text object contract, as in NativeMetadata.h. Only
// our private station hashes are redirected; WKTT and every other label keep theirs.
use crate::{
    SERVICES, Services,
    title::{HOOK_GATE, STATION_KEY, WKTT_KEY},
};
use pengvin_mod::hooks::{Hooks, Regs};
use std::{
    cell::RefCell,
    sync::{Mutex, RwLock, atomic::AtomicUsize},
};
const LOOKUP: usize = 0x4ffe10;
const SIGNATURE: &[u8] = &[
    0x56, 0x48, 0x83, 0xec, 0x20, 0x89, 0xc8, 0xf7, 0xd0, 0xa9, 0xff, 0xff, 0x3f, 0,
];
thread_local! { static REQUESTS: RefCell<Vec<Option<String>>> = const { RefCell::new(Vec::new()) }; }
#[repr(C)]
struct Text {
    vtable: usize,
    text: usize,
}
// Each allocated entry is pinned on the heap for the process lifetime so any
// raw Text/string pointer already handed to the title's UI thread stays valid
// across live station_name edits without holding locks in the hook hot path.
struct LabelEntry {
    text_obj: Box<Text>,
    _utf8: Box<[u8]>,
    _utf16: Box<[u16]>,
    name: String,
    vtable: usize,
    is_utf16: bool,
}
struct LabelStore {
    name: String,
    vtable: usize,
    is_utf16: bool,
    initialized: bool,
    pool: Vec<LabelEntry>,
}
impl LabelStore {
    fn entry_ptr(&mut self, vtable: usize, is_utf16: bool, name: &str) -> usize {
        if let Some(existing) = self
            .pool
            .iter()
            .find(|e| e.vtable == vtable && e.is_utf16 == is_utf16 && e.name == name)
        {
            return &*existing.text_obj as *const Text as usize;
        }
        let mut utf8_vec = name.as_bytes().to_vec();
        utf8_vec.push(0);
        let utf8 = utf8_vec.into_boxed_slice();
        let mut utf16_vec: Vec<u16> = name.encode_utf16().collect();
        utf16_vec.push(0);
        let utf16 = utf16_vec.into_boxed_slice();
        let text_ptr = if is_utf16 {
            utf16.as_ptr() as usize
        } else {
            utf8.as_ptr() as usize
        };
        let text_obj = Box::new(Text {
            vtable,
            text: text_ptr,
        });
        let ptr = &*text_obj as *const Text as usize;
        self.pool.push(LabelEntry {
            text_obj,
            _utf8: utf8,
            _utf16: utf16,
            name: name.to_string(),
            vtable,
            is_utf16,
        });
        ptr
    }
}
static ACTIVE_LABEL: AtomicUsize = AtomicUsize::new(0); // last label (quick path for Custom)
static NAMES: RwLock<Vec<(u32, String)>> = RwLock::new(Vec::new());
static STORE: Mutex<LabelStore> = Mutex::new(LabelStore {
    name: String::new(),
    vtable: 0,
    is_utf16: false,
    initialized: false,
    pool: Vec::new(),
});
const DEFAULT_NAME: &str = "Custom Radio";
const MAX_NAME_BYTES: usize = 96;
const MAX_STATIONS: usize = 90;

pub fn sanitize_name(raw: &str) -> String {
    let trimmed = raw.trim();
    let cleaned: String = trimmed
        .chars()
        .filter(|&c| c != '\0' && c != '\r' && c != '\n')
        .collect();
    let cleaned = cleaned.trim();
    if cleaned.is_empty() {
        return DEFAULT_NAME.to_string();
    }
    let mut end = cleaned.len().min(MAX_NAME_BYTES);
    while end > 0 && !cleaned.is_char_boundary(end) {
        end -= 1;
    }
    if end == 0 {
        DEFAULT_NAME.to_string()
    } else {
        cleaned[..end].to_string()
    }
}

/// Custom's name (single-station shorthand).
pub fn set_name(raw: &str) {
    set_station_name(STATION_KEY, raw);
}

/// Updates the wheel label of one of our stations (Custom or a separate wheel station).
pub fn set_station_name(hash: u32, raw: &str) {
    // Hot path: playbacks without a name change call this for every wheel station each tick.
    let clean = raw.trim();
    if let Ok(names) = NAMES.read() {
        if let Some((_, existing)) = names.iter().find(|(key, _)| *key == hash) {
            if !clean.bytes().any(|b| matches!(b, 0 | b'\r' | b'\n')) && existing == clean {
                return;
            }
        }
    }
    let next = sanitize_name(raw);
    let Ok(mut names) = NAMES.write() else { return };
    if let Some(entry) = names.iter_mut().find(|(key, _)| *key == hash) {
        if entry.1 != next {
            entry.1 = next.clone();
        } else {
            return;
        }
    } else if names.len() < MAX_STATIONS {
        names.push((hash, next.clone()));
    } else {
        return;
    }
    if hash == STATION_KEY {
        let Ok(mut store) = STORE.lock() else { return };
        store.name = next.clone();
        if store.initialized {
            let vtable = store.vtable;
            let is_utf16 = store.is_utf16;
            let ptr = store.entry_ptr(vtable, is_utf16, &next);
            ACTIVE_LABEL.store(ptr, std::sync::atomic::Ordering::Release);
        }
    }
}

fn lookup_name(hash: u32) -> Option<String> {
    if let Ok(names) = NAMES.read() {
        if let Some((_, name)) = names.iter().find(|(key, _)| *key == hash) {
            return Some(name.clone());
        }
    }
    if hash == STATION_KEY {
        if let Ok(store) = STORE.try_lock() {
            if !store.name.is_empty() {
                return Some(store.name.clone());
            }
        }
        return Some(DEFAULT_NAME.to_string());
    }
    None
}

pub fn validate(s: &Services) -> bool {
    s.matches(LOOKUP, SIGNATURE)
}
pub fn stage(s: &Services, hooks: &Hooks) -> bool {
    unsafe {
        hooks.stage_entry(
            s.host.base + LOOKUP,
            &SIGNATURE[..5],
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
    let regs = unsafe { &mut *regs };
    let hash = regs.rdx as u32;
    let name = lookup_name(hash);
    let ours = name.is_some();
    REQUESTS.with(|requests| requests.borrow_mut().push(name));
    if ours {
        regs.rdx = WKTT_KEY as u64;
    }
}
unsafe extern "C" fn after(_user: usize, regs: *mut Regs) {
    let Some(name) = REQUESTS
        .with(|requests| requests.borrow_mut().pop())
        .flatten()
    else {
        return;
    };
    let Some(_life) = crate::services::hook_guard() else {
        return;
    };
    let regs = unsafe { &mut *regs };
    let Ok(mut store) = STORE.try_lock() else {
        return;
    };
    if !store.initialized {
        let Some(s) = SERVICES::get() else {
            return;
        };
        let Some((vtable, is_utf16)) = inspect_label_contract(s, regs.rax as usize) else {
            return;
        };
        store.vtable = vtable;
        store.is_utf16 = is_utf16;
        store.initialized = true;
    }
    let vtable = store.vtable;
    let is_utf16 = store.is_utf16;
    let ptr = store.entry_ptr(vtable, is_utf16, &name);
    if name == DEFAULT_NAME || name == store.name {
        ACTIVE_LABEL.store(ptr, std::sync::atomic::Ordering::Release);
    }
    regs.rax = ptr as u64;
}
fn inspect_label_contract(s: &Services, object: usize) -> Option<(usize, bool)> {
    let vtable = s.ptr(object)?;
    let end = s.host.base.checked_add(s.host.image_size as usize)?;
    if !(s.host.base..end.checked_sub(16)?).contains(&vtable) {
        return None;
    }
    let getter = s.ptr(vtable + 8)?;
    if !(s.host.base..end).contains(&getter) {
        return None;
    }
    let text = s.ptr(object + 8)?;
    // WKTT's localized values are known for this title build. Match the
    // complete value rather than guessing UTF-16 from the second byte (which
    // misidentifies Chinese UTF-16 as UTF-8).
    const NAMES: &[&str] = &[
        "WKTT",
        "NSLV",
        "WKTT (Sabemos la verdad)",
        "~fo|FontName=$font7~WKTT~fo~",
        "洞若观火",
        "真相大揭秘",
    ];
    let mut utf8 = Vec::new();
    for i in 0..128 {
        let b = s.u8(text + i)?;
        if b == 0 {
            break;
        }
        utf8.push(b);
    }
    if NAMES.iter().any(|name| name.as_bytes() == utf8) {
        return Some((vtable, false));
    }
    let mut utf16 = Vec::new();
    for i in 0..128 {
        let word = s.u16(text + i * 2)?;
        if word == 0 {
            break;
        }
        utf16.push(word);
    }
    let decoded = String::from_utf16(&utf16).ok()?;
    if !NAMES.contains(&decoded.as_str()) {
        return None;
    }
    Some((vtable, true))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn station_text_preserves_the_titles_utf8_or_utf16_object_contract() {
        let s = crate::tests::registry_services();
        let object = s.host.base + 0x1000;
        let vtable = s.host.base + 0x2000;
        let source = s.host.base + 0x3000;
        crate::tests::put(object, &(vtable as u64).to_le_bytes());
        crate::tests::put(object + 8, &(source as u64).to_le_bytes());
        crate::tests::put(vtable + 8, &((s.host.base + 0x4000) as u64).to_le_bytes());
        for name in ["WKTT", "真相大揭秘"] {
            let bytes = format!("{name}\0").into_bytes();
            crate::tests::put(source, &bytes);
            assert_eq!(inspect_label_contract(&s, object), Some((vtable, false)));
            let bytes: Vec<u8> = name
                .encode_utf16()
                .chain([0])
                .flat_map(u16::to_le_bytes)
                .collect();
            crate::tests::put(source, &bytes);
            assert_eq!(inspect_label_contract(&s, object), Some((vtable, true)));
        }
        crate::tests::put(object, &0u64.to_le_bytes());
        assert!(inspect_label_contract(&s, object).is_none());
    }
    #[test]
    fn custom_station_name_produces_valid_utf8_and_utf16_text_objects() {
        assert_eq!(sanitize_name("  Giritsu FM  "), "Giritsu FM");
        assert_eq!(sanitize_name("   "), DEFAULT_NAME);
        let mut store = LabelStore {
            name: String::new(),
            vtable: 0x1234,
            is_utf16: false,
            initialized: true,
            pool: Vec::new(),
        };
        let p_utf8 = store.entry_ptr(0x1234, false, "Vice Beats FM");
        let t_utf8 = unsafe { &*(p_utf8 as *const Text) };
        assert_eq!(t_utf8.vtable, 0x1234);
        let cstr = unsafe { std::ffi::CStr::from_ptr(t_utf8.text as *const std::ffi::c_char) };
        assert_eq!(cstr.to_str().unwrap(), "Vice Beats FM");

        let p_utf16 = store.entry_ptr(0x1234, true, "Vice Beats FM");
        let t_utf16 = unsafe { &*(p_utf16 as *const Text) };
        let expected: Vec<u16> = "Vice Beats FM".encode_utf16().chain([0]).collect();
        let actual =
            unsafe { std::slice::from_raw_parts(t_utf16.text as *const u16, expected.len()) };
        assert_eq!(actual, expected.as_slice());

        // Deduplicates identical entries without growing the pool.
        assert_eq!(store.entry_ptr(0x1234, false, "Vice Beats FM"), p_utf8);
        assert_eq!(store.pool.len(), 2);
    }
    #[test]
    fn separate_station_names_are_found_by_hash() {
        set_station_name(0xAABB_CCDD, "  Spotify  ");
        assert_eq!(lookup_name(0xAABB_CCDD).as_deref(), Some("Spotify"));
        assert!(lookup_name(0xAABB_CCDE).is_none());
        // Custom keeps its name across another station's update.
        set_name("Custom Radio");
        assert_eq!(lookup_name(STATION_KEY).as_deref(), Some("Custom Radio"));
    }

    #[test]
    fn stock_labels_are_never_rewritten_and_nested_requests_keep_their_identity() {
        let mut registers = Regs::default();
        registers.rdx = WKTT_KEY as u64;
        unsafe {
            before(0, &mut registers);
        }
        assert_eq!(registers.rdx, WKTT_KEY as u64);
        registers.rdx = STATION_KEY as u64;
        unsafe {
            before(0, &mut registers);
        }
        assert_eq!(registers.rdx, WKTT_KEY as u64);
        REQUESTS.with(|requests| {
            let requests = requests.borrow();
            assert_eq!(requests.len(), 2);
            assert!(requests[0].is_none());
            assert_eq!(requests[1].as_deref(), Some(DEFAULT_NAME));
        });
        REQUESTS.with(|requests| {
            requests.borrow_mut().pop();
        });
        registers.rax = 1234;
        unsafe {
            after(0, &mut registers);
        }
        assert_eq!(registers.rax, 1234);
    }
}
