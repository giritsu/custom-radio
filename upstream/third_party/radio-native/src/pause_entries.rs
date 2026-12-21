// SPDX-License-Identifier: GPL-3.0-or-later
// Modified for Custom Radio on 2026-12-12 and 2026-12-13.
//! Add Custom Radio Settings directly after Settings in the live pause sidebar.

use std::ffi::{c_char, c_void};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};

// `the text lookup` (labels of our entries). First 12 bytes, 0 RIP-relative.
const RVA_TEXT_LOOKUP: usize = 0x0375_D280;
const PROLOGUE_TEXT_LOOKUP: &[u8] = &[
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x45, 0x31, 0xC9, 0x31, 0xF6,
];

// The title's own `focusable behaviour::SetFocused` (called, not hooked).
const RVA_FOCUSABLE_SET_FOCUSED: usize = 0x0230_B020;

// Vtable pointer slots & expected targets.
const SLOT_PAGE_HOST_ENTER: u32 = 0x062F_6DA8; // page host enter slot
const EXP_PAGE_HOST_ENTER: usize = 0x057E_5680;
// The sidebar's selectable behaviour receives Accept from mouse, keyboard and pad.
// Launch.Run opens the app. Launch.Closed fires too late to choose its contents.
const SLOT_SELECTABLE: u32 = 0x061B_EE38;
const EXP_SELECTABLE: usize = 0x0232_C680;
const SLOT_LAUNCH_NODE_EXEC: u32 = 0x0658_E8B0;
const EXP_LAUNCH_NODE_EXEC: usize = 0x0403_20C0;

// `UI` helpers (the title's own sibling clone sequence).
const RVA_RESOLVE_HASH: usize = 0x0001_9DA0;
const RVA_LOOKUP_UIVIEW: usize = 0x0169_DA90;
const RVA_AS_CONTAINER: usize = 0x0059_3240;
const RVA_CLONE_REGISTRY: usize = 0x0697_35F0;
const RVA_DEEP_CLONE: usize = 0x019D_49E0;
const RVA_INIT_WIDGET: usize = 0x0195_C2C0;
const RVA_ASSIGN_UNIQUE_ID: usize = 0x0066_BD60;
const RVA_INSERT_CHILD: usize = 0x0199_8580;
const RVA_DESTROY_WIDGET: usize = 0x006B_9A90;
const RVA_UITEXT_REFRESH: usize = 0x00B8_51E0;

// Vtables & hashes.
const VT_LIST_PANEL: usize = 0x0631_AD00;
const VT_SIDEBAR_BUTTON: usize = 0x0631_0470;
const VT_TEXT: usize = 0x061A_2C90;
const VT_FOCUSABLE_BEH: usize = 0x061B_9AE0;
const VT_BUTTON_ACTION_BEH: usize = 0x061B_ED90;
const PAUSE_LANDING_PAGE_KEY: u32 = 0xEC21_20BE;
const SIDEBAR_STACK_PANEL_ID: u32 = 0x2482_E34C;
const HASH_SETTINGS_LABEL: u32 = 0x2226_FB22;
const APP_HASH_SETTINGS_MENU: u32 = 0x7241_7E17;

const ENTRY_FROM_PAUSE: u32 = 0xD174_B801;
const HASH_RADIO: u32 = 0xC6AD_0007;

static IMAGE_BASE: AtomicUsize = AtomicUsize::new(0);
static ORIG_TEXT_LOOKUP: AtomicUsize = AtomicUsize::new(0);
static ORIG_PAGE_HOST_ENTER: AtomicUsize = AtomicUsize::new(0);
static ORIG_SELECTABLE: AtomicUsize = AtomicUsize::new(0);
static ORIG_LAUNCH_NODE_EXEC: AtomicUsize = AtomicUsize::new(0);

// Opaque identities only. Never read widgets after the landing page yields.
static RADIO_ACCEPT: AtomicUsize = AtomicUsize::new(0);
static STOCK_ACCEPT: AtomicUsize = AtomicUsize::new(0);
static RADIO_PRESS: AtomicU64 = AtomicU64::new(0);
static CLOCK: std::sync::OnceLock<std::time::Instant> = std::sync::OnceLock::new();

fn now_ms() -> u64 {
    CLOCK
        .get_or_init(std::time::Instant::now)
        .elapsed()
        .as_millis() as u64
}
/// Set for the rest of the run when the clone check finds a shared pointer (never insert again).
static INJECT_DISABLED: AtomicBool = AtomicBool::new(false);

unsafe fn lookup_live_pause_view(base: usize) -> *mut c_void {
    type ResolveHash = unsafe extern "system" fn(u32, *mut u32);
    type LookupView = unsafe extern "system" fn(u32) -> *mut c_void;
    let resolve: ResolveHash = unsafe { std::mem::transmute(base + RVA_RESOLVE_HASH) };
    let lookup: LookupView = unsafe { std::mem::transmute(base + RVA_LOOKUP_UIVIEW) };
    let mut resolved = 0u32;
    unsafe { resolve(PAUSE_LANDING_PAGE_KEY, &mut resolved) };
    if resolved == 0 {
        return std::ptr::null_mut();
    }
    unsafe { lookup(resolved) }
}

/// Returns the container view of `widget` (`0x593240`, its argument or null).
unsafe fn as_container(base: usize, widget: *mut c_void) -> *mut c_void {
    if widget.is_null() {
        return std::ptr::null_mut();
    }
    type AsContainer = unsafe extern "system" fn(*mut c_void) -> *mut c_void;
    let f: AsContainer = unsafe { std::mem::transmute(base + RVA_AS_CONTAINER) };
    unsafe { f(widget) }
}

/// Returns `(child_count, children_ptr)` if `widget` is a `container`, else `None`.
unsafe fn container_children(base: usize, widget: *mut c_void) -> Option<(u32, *mut *mut c_void)> {
    let container = unsafe { as_container(base, widget) };
    if container.is_null() {
        return None;
    }
    let count = unsafe { *((container as usize + 0x16C) as *const u32) };
    let ptr = unsafe { *((container as usize + 0x170) as *const *mut *mut c_void) };
    if count == 0 || count > 256 || ptr.is_null() {
        return None;
    }
    Some((count, ptr))
}

/// Bounded search for the Pause Menu sidebar `list panel` (`vt == 0x0631_AD00`, id `0x2482_E34C`).
/// Checks the vtable before reading `+0x134` so smaller widget types are never over-read.
unsafe fn find_sidebar_stack_panel(base: usize, node: *mut c_void, depth: u32) -> *mut c_void {
    if node.is_null() || depth > 16 {
        return std::ptr::null_mut();
    }
    let vt = unsafe { *(node as *const usize) };
    if vt == base + VT_LIST_PANEL {
        let id = unsafe { *((node as usize + 0x134) as *const u32) };
        if id == SIDEBAR_STACK_PANEL_ID {
            return node;
        }
    }
    let Some((count, children)) = (unsafe { container_children(base, node) }) else {
        return std::ptr::null_mut();
    };
    for i in 0..count as usize {
        let found = unsafe { find_sidebar_stack_panel(base, *children.add(i), depth + 1) };
        if !found.is_null() {
            return found;
        }
    }
    std::ptr::null_mut()
}

/// Bounded search within ONE sidebar button's own subtree for its `text widget` (`vt == 0x061A_2C90`).
unsafe fn find_button_uitext(base: usize, node: *mut c_void, depth: u32) -> *mut c_void {
    if node.is_null() || depth > 8 {
        return std::ptr::null_mut();
    }
    let vt = unsafe { *(node as *const usize) };
    if vt == base + VT_TEXT {
        return node;
    }
    let Some((count, children)) = (unsafe { container_children(base, node) }) else {
        return std::ptr::null_mut();
    };
    for i in 0..count as usize {
        let found = unsafe { find_button_uitext(base, *children.add(i), depth + 1) };
        if !found.is_null() {
            return found;
        }
    }
    std::ptr::null_mut()
}

/// The button-action and focus behaviours of a sidebar button (`[w+0x78]` = behaviour set:
/// `[set]` = array, `u16 [set+8]` = count), picked by exact vtable.
unsafe fn button_behaviours(base: usize, button: *mut c_void) -> (usize, usize) {
    let bset = unsafe { *((button as usize + 0x78) as *const *const c_void) };
    if bset.is_null() {
        return (0, 0);
    }
    let arr = unsafe { *(bset as *const *const usize) };
    let count = usize::from(unsafe { *((bset as usize + 8) as *const u16) }).min(16);
    if arr.is_null() {
        return (0, 0);
    }
    let (mut action, mut focus) = (0usize, 0usize);
    for i in 0..count {
        let b = unsafe { *arr.add(i) };
        if b == 0 {
            continue;
        }
        let vt = unsafe { *(b as *const usize) };
        if vt == base + VT_BUTTON_ACTION_BEH && action == 0 {
            action = b;
        } else if vt == base + VT_FOCUSABLE_BEH && focus == 0 {
            focus = b;
        }
    }
    (action, focus)
}

// Owned pointer fields freed by the widget destructors. A field shared between clone and source
// would be freed twice when the page is torn down. Measured 2026-12-06 from the destructors:
// widget 0x16a5250 (pointers +0x78 +0x90 +0xB8 +0xE8 +0xF0 +0xF8 +0x100 +0x140), container
// 0x5798e60 (pointers +0x160 +0x170 +0x1B0), text widget 0x22b73e0: owned pointers only +0x168 (freed,
// 0x118 bytes) and +0x1B8 (freed, 0x20 bytes); +0x190/+0x1B0 are its strings (handled by the
// caller). NOT owned: text widget +0x170/+0x180 are EMBEDDED objects whose first qword is a static
// vtable (dtor 0x52fa20 -> 0x52f3130 releases a ref-counted handle at +8), and +0x1C0 is a
// ref-counted handle (0x503e5c0: lock dec [p+8]); clone and source legitimately hold the same
// values there (the first run's check stopped on the +0x170 vtable).
const OWNED_WIDGET_FIELDS: [usize; 8] = [0x78, 0x90, 0xB8, 0xE8, 0xF0, 0xF8, 0x100, 0x140];
const OWNED_CONTAINER_FIELDS: [usize; 3] = [0x160, 0x170, 0x1B0];
const OWNED_TEXT_FIELDS: [usize; 2] = [0x168, 0x1B8];

/// Walks `src` and its detached `clone` together. Returns the first shared owned pointer as
/// `(depth, field offset)`. The text's own string pointers `+0x190`/`+0x1B0` are handled by the
/// caller (plain owned `char*`, cleared in the clone when shared). Registry keys `[+0x80]` that
/// equal the source's are cleared in the clone so it registers itself (h1 ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â§2.3).
unsafe fn clone_alias_check(
    base: usize,
    src: *mut c_void,
    clone: *mut c_void,
    depth: u32,
) -> Option<(u32, usize)> {
    if src.is_null() || clone.is_null() || depth > 8 {
        return None;
    }
    let read = |p: *mut c_void, off: usize| unsafe { *((p as usize + off) as *const usize) };
    for off in OWNED_WIDGET_FIELDS {
        let v = read(clone, off);
        if v != 0 && v == read(src, off) {
            return Some((depth, off));
        }
    }
    let key = read(clone, 0x80);
    if key != 0 && key == read(src, 0x80) {
        unsafe { *((clone as usize + 0x80) as *mut usize) = 0 };
    }
    if let Some(hit) = unsafe { behaviour_alias_check(base, src, clone, depth) } {
        return Some(hit);
    }
    let src_vt = unsafe { *(src as *const usize) };
    let clone_vt = unsafe { *(clone as *const usize) };
    if src_vt != clone_vt {
        return Some((depth, 0));
    }
    for &(off, count_at) in widget_class_fields(base, src_vt) {
        let v = read(clone, off);
        if v != 0 && v == read(src, off) {
            unsafe { empty_field(clone, off, count_at) };
        }
    }
    if src_vt == base + VT_TEXT {
        for off in OWNED_TEXT_FIELDS {
            let v = read(clone, off);
            if v != 0 && v == read(src, off) {
                return Some((depth, off));
            }
        }
        return None;
    }
    let sc = unsafe { as_container(base, src) };
    let cc = unsafe { as_container(base, clone) };
    if sc.is_null() || cc.is_null() {
        return None;
    }
    for off in OWNED_CONTAINER_FIELDS {
        let v = read(cc, off);
        if v != 0 && v == read(sc, off) {
            return Some((depth, off));
        }
    }
    let (Some((sn, sp)), Some((cn, cp))) = (unsafe { container_children(base, src) }, unsafe {
        container_children(base, clone)
    }) else {
        return None;
    };
    for i in 0..sn.min(cn) as usize {
        if let Some(hit) = unsafe { clone_alias_check(base, *sp.add(i), *cp.add(i), depth + 1) } {
            return Some(hit);
        }
    }
    None
}

/// What each behaviour class on a sidebar button frees in its destructor (measured 2026-12-06
/// from the vtables' slot 0): a field the clone shares with stock Settings would be freed twice
/// when the pause page is torn down, damaging the title's small-object pool (the crashes of 12-06
/// 14:41 and 14:49 followed exactly that pattern). `Clear`: a plain buffer whose free skips null
/// (`0x4fb0750` / a tested pointer), so the clone's copy is cleared; `Reject`: a node, array or
/// list link, so a shared one drops the clone.
#[derive(Clone, Copy)]
enum Owned {
    Clear,
    Reject,
}
const OWNED_BEHAVIOUR_FIELDS: &[(usize, &[(usize, Owned)])] = &[
    // Press behaviour, dtor 0x232c4d0: +0x80 free; +0x60/+0x68/+0x70 virtual delete.
    (
        0x061B_ED90,
        &[
            (0x80, Owned::Clear),
            (0x60, Owned::Reject),
            (0x68, Owned::Reject),
            (0x70, Owned::Reject),
        ],
    ),
    // dtor 0x234cd80: +0x1c0 and +0x80 free; +0xb8 unlinked from a list (lock cmpxchg).
    (
        0x061B_D1E0,
        &[
            (0x80, Owned::Clear),
            (0x1C0, Owned::Clear),
            (0xB8, Owned::Reject),
        ],
    ),
    // dtor 0x22faa60 -> 0x22fa550: +0x50 freed when non-null.
    (0x061B_0380, &[(0x50, Owned::Clear)]),
    // dtor 0x22fc200 -> 0x22fc230: +0x70 an array of objects (each deleted), count at +0x78.
    (0x061A_9EF0, &[(0x70, Owned::Reject)]),
    // dtor 0x234f2e0: +0x150 free.
    (0x061B_3B00, &[(0x150, Owned::Clear)]),
];

/// Widget classes inside the Settings button (logged 12-06 14:58) and the fields their own
/// destructors free beyond the generic widget / container / text widget ones (measured from slot 0):
/// 0x63100A0 (dtor 0x2a43b80): arrays +0x1C8 (count +0x1C0) and +0x1D8 (count +0x1D0);
/// 0x61A0F90 (dtor 0x22bf500 -> 0x22bf480): +0x178, then 0x22b9b60: +0x170, +0x168;
/// 0x61A7660 (dtor 0x22cbb30 -> 0x22b9b60): +0x170, +0x168. 0x619DBA0 frees nothing of its own.
/// Run of 12-06 15:05 (check in reject mode): the clone's 0x63100A0 SHARED its +0x1C8 array with
/// Settings (deep clone copies the array's address, not the array) -> freed twice at teardown, the
/// crash. Every free above skips null, so a shared field is given back as EMPTY in the clone:
/// pointer 0, and for the two arrays their count and capacity dwords 0 too (`(field, count)`,
/// count 0 = no count field). The clone then frees nothing of Settings'.
const OWNED_WIDGET_CLASS_FIELDS: &[(usize, &[(usize, usize)])] = &[
    (0x0631_00A0, &[(0x1C8, 0x1C0), (0x1D8, 0x1D0)]),
    (0x061A_0F90, &[(0x178, 0), (0x170, 0), (0x168, 0)]),
    (0x061A_7660, &[(0x170, 0), (0x168, 0)]),
];

fn widget_class_fields(base: usize, vt: usize) -> &'static [(usize, usize)] {
    OWNED_WIDGET_CLASS_FIELDS
        .iter()
        .find(|(v, _)| base + v == vt)
        .map_or(&[], |(_, f)| *f)
}

/// Empties a shared owned field of a widget: pointer 0 and, for an array, count + capacity 0.
unsafe fn empty_field(node: *mut c_void, off: usize, count_at: usize) {
    unsafe { *((node as usize + off) as *mut usize) = 0 };
    if count_at != 0 {
        unsafe { *((node as usize + count_at) as *mut u64) = 0 };
    }
}

fn owned_fields(base: usize, vt: usize) -> &'static [(usize, Owned)] {
    OWNED_BEHAVIOUR_FIELDS
        .iter()
        .find(|(v, _)| base + v == vt)
        .map_or(&[], |(_, f)| *f)
}

/// Compares the behaviour objects of `clone` with stock's, pairwise (same place in the set, same
/// vtable). A shared press-behaviour buffer (`+0x80`) is cleared in the clone (its destructor
/// skips a null one); a shared node aborts the clone.
unsafe fn behaviour_alias_check(
    base: usize,
    src: *mut c_void,
    clone: *mut c_void,
    depth: u32,
) -> Option<(u32, usize)> {
    let mut sb = Vec::new();
    let mut cb = Vec::new();
    unsafe { collect_own_behaviours(src, &mut sb) };
    unsafe { collect_own_behaviours(clone, &mut cb) };
    if sb.len() != cb.len() {
        crate::log("pause_menu: clone has a different behaviour count");
        return Some((depth, 0x78));
    }
    for (&s, &c) in sb.iter().zip(&cb) {
        if s == c {
            crate::log("pause_menu: clone SHARES a behaviour object with Settings");
            return Some((depth, 0x78));
        }
        let svt = unsafe { *(s as *const usize) };
        let cvt = unsafe { *(c as *const usize) };
        if svt != cvt {
            return Some((depth, 0x78));
        }
        let read = |p: usize, off: usize| unsafe { *((p + off) as *const usize) };
        for &(off, policy) in owned_fields(base, svt) {
            let v = read(c, off);
            if v == 0 || v != read(s, off) {
                continue;
            }
            match policy {
                Owned::Clear => {
                    unsafe { *((c + off) as *mut usize) = 0 };
                    crate::log(
                        "pause_menu: clone behaviour shared an owned buffer with Settings; cleared in the clone",
                    );
                }
                Owned::Reject => {
                    crate::log(
                        "pause_menu: clone behaviour shares an owned node with Settings; entry not added",
                    );
                    return Some((depth, off));
                }
            }
        }
    }
    None
}

/// Clones stock Settings once, relabels it, checks it, and inserts it at `dst_idx`.
/// Returns the inserted clone, or null (the clone is destroyed on every failure).
unsafe fn clone_settings_button(
    base: usize,
    stack_panel: *mut c_void,
    settings_btn: *mut c_void,
    settings_text: *mut c_void,
    label_hash: u32,
    dst_idx: u32,
) -> *mut c_void {
    type GetCloneDesc = unsafe extern "system" fn(*mut c_void) -> *mut c_void;
    type DeepCloneFn =
        unsafe extern "system" fn(*mut c_void, *mut c_void, *mut *mut c_void, *mut c_void) -> u8;
    type InitWidgetFn = unsafe extern "system" fn(*mut c_void);
    type AssignIdFn = unsafe extern "system" fn(*mut c_void, *mut c_void, u32);
    type InsertChildFn = unsafe extern "system" fn(*mut c_void, *mut c_void, i32) -> u8;
    type DestroyWidget = unsafe extern "system" fn(*mut c_void);
    type RefreshText = unsafe extern "system" fn(*mut c_void) -> u8;
    type SetFocused = unsafe extern "system" fn(*mut c_void, u8) -> u8;

    let btn_vt = unsafe { *(settings_btn as *const *const usize) };
    if btn_vt.is_null() {
        return std::ptr::null_mut();
    }
    let get_clone_desc: GetCloneDesc = unsafe { std::mem::transmute(*btn_vt.add(2)) };
    let clone_desc = unsafe { get_clone_desc(settings_btn) };
    let clone_registry = unsafe { *((base + RVA_CLONE_REGISTRY) as *const *mut c_void) };
    if clone_desc.is_null() || clone_registry.is_null() {
        return std::ptr::null_mut();
    }
    let deep_clone: DeepCloneFn = unsafe { std::mem::transmute(base + RVA_DEEP_CLONE) };
    let init_widget: InitWidgetFn = unsafe { std::mem::transmute(base + RVA_INIT_WIDGET) };
    let assign_unique_id: AssignIdFn = unsafe { std::mem::transmute(base + RVA_ASSIGN_UNIQUE_ID) };
    let insert_child: InsertChildFn = unsafe { std::mem::transmute(base + RVA_INSERT_CHILD) };
    let destroy_widget: DestroyWidget = unsafe { std::mem::transmute(base + RVA_DESTROY_WIDGET) };
    let refresh_text: RefreshText = unsafe { std::mem::transmute(base + RVA_UITEXT_REFRESH) };

    // The same sequence as the title's own sibling clone `0x2a37a00` (minus its list-item step).
    let mut cloned: *mut c_void = std::ptr::null_mut();
    let ok = unsafe { deep_clone(settings_btn, clone_desc, &mut cloned, clone_registry) };
    if ok == 0 || cloned.is_null() {
        crate::log("radio_settings: deep clone of the Settings button failed");
        return std::ptr::null_mut();
    }
    unsafe { init_widget(cloned) };

    let cloned_text = unsafe { find_button_uitext(base, cloned, 0) };
    if cloned_text.is_null() {
        crate::log("radio_settings: cloned button has no text widget; destroying clone");
        unsafe { destroy_widget(cloned) };
        return std::ptr::null_mut();
    }

    unsafe {
        // The text's own string pointers: never share the Settings button's; `+0x190` null so
        // the GXT hash at `+0x198` is used (`0x00B8_53F0`).
        let orig_190 = *((settings_text as usize + 0x190) as *const usize);
        let orig_1b0 = *((settings_text as usize + 0x1B0) as *const usize);
        let c190 = (cloned_text as usize + 0x190) as *mut usize;
        let c1b0 = (cloned_text as usize + 0x1B0) as *mut usize;
        if c190.read() != 0 && (c190.read() == orig_190 || orig_190 == 0) {
            c190.write(0);
        }
        if c1b0.read() != 0 && c1b0.read() == orig_1b0 {
            c1b0.write(0);
        }
    }

    // F3: no other owned pointer may be shared with the live Settings button.
    if unsafe { clone_alias_check(base, settings_btn, cloned, 0) }.is_some() {
        crate::log(
            "radio_settings: clone shares an owned pointer with Settings; entry NOT added (disabled for this run)",
        );
        // Zero every shared field in the clone so destroying it cannot free Settings' memory.
        unsafe { destroy_after_unshare(base, settings_btn, cloned) };
        INJECT_DISABLED.store(true, Ordering::Release);
        return std::ptr::null_mut();
    }

    unsafe {
        *((cloned_text as usize + 0x198) as *mut u32) = label_hash;
    }
    let Some((count_now, _)) = (unsafe { container_children(base, stack_panel) }) else {
        unsafe { destroy_widget(cloned) };
        return std::ptr::null_mut();
    };
    unsafe { assign_unique_id(stack_panel, cloned, count_now) };
    let inserted = unsafe { insert_child(stack_panel, cloned, dst_idx as i32) };
    if inserted == 0 {
        crate::log("radio_settings: child insert failed; destroying clone");
        unsafe { destroy_widget(cloned) };
        return std::ptr::null_mut();
    }
    let _ = unsafe { refresh_text(cloned_text) };

    // F4: a focus flag copied from Settings is cleared through the title's own SetFocused,
    // now that the clone is attached (the focus manager's bookkeeping stays right).
    let (_, focus) = unsafe { button_behaviours(base, cloned) };
    if focus != 0 && unsafe { *((focus + 0x40) as *const u8) } != 0 {
        let set_focused: SetFocused =
            unsafe { std::mem::transmute(base + RVA_FOCUSABLE_SET_FOCUSED) };
        let _ = unsafe { set_focused(focus as *mut c_void, 0) };
    }
    cloned
}

/// After a failed alias check: zero every owned field of the clone that equals the source's,
/// over the whole subtree, then destroy the clone (so nothing of Settings is freed).
unsafe fn destroy_after_unshare(base: usize, src: *mut c_void, clone: *mut c_void) {
    unsafe fn unshare(base: usize, src: *mut c_void, clone: *mut c_void, depth: u32) {
        if src.is_null() || clone.is_null() || depth > 8 {
            return;
        }
        let zero_if_shared = |s: *mut c_void, c: *mut c_void, off: usize| unsafe {
            let cp = (c as usize + off) as *mut usize;
            if cp.read() != 0 && cp.read() == *((s as usize + off) as *const usize) {
                cp.write(0);
            }
        };
        for off in OWNED_WIDGET_FIELDS {
            zero_if_shared(src, clone, off);
        }
        let node_vt = unsafe { *(clone as *const usize) };
        if node_vt == unsafe { *(src as *const usize) } {
            for &(off, count_at) in widget_class_fields(base, node_vt) {
                let (c, sv) = unsafe {
                    (
                        *((clone as usize + off) as *const usize),
                        *((src as usize + off) as *const usize),
                    )
                };
                if c != 0 && c == sv {
                    unsafe { empty_field(clone, off, count_at) };
                }
            }
        }
        // Behaviours: a behaviour object shared with Settings is dropped from the clone's set; a
        // shared press-behaviour node or buffer is cleared in the clone's behaviour.
        let (cset, sset) = unsafe {
            (
                *((clone as usize + 0x78) as *const usize),
                *((src as usize + 0x78) as *const usize),
            )
        };
        if cset != 0 && sset != 0 && cset != sset {
            let (carr, sarr) = unsafe { (*(cset as *const usize), *(sset as *const usize)) };
            let n = usize::from(unsafe { *((cset + 8) as *const u16) })
                .min(usize::from(unsafe { *((sset + 8) as *const u16) }))
                .min(16);
            if carr != 0 && sarr != 0 && carr != sarr {
                for i in 0..n {
                    let (c, sb) = unsafe {
                        (
                            *((carr + i * 8) as *const usize),
                            *((sarr + i * 8) as *const usize),
                        )
                    };
                    if c == 0 {
                        continue;
                    }
                    if c == sb {
                        unsafe { *((carr + i * 8) as *mut usize) = 0 };
                        continue;
                    }
                    let cvt = unsafe { *(c as *const usize) };
                    if sb != 0 && unsafe { *(sb as *const usize) } == cvt {
                        for &(off, _) in owned_fields(base, cvt) {
                            let cp = (c + off) as *mut usize;
                            if unsafe { cp.read() } != 0
                                && unsafe { cp.read() } == unsafe { *((sb + off) as *const usize) }
                            {
                                unsafe { cp.write(0) };
                            }
                        }
                    }
                }
            }
        }
        let src_vt = unsafe { *(src as *const usize) };
        if src_vt == base + VT_TEXT {
            for off in OWNED_TEXT_FIELDS {
                zero_if_shared(src, clone, off);
            }
            return;
        }
        let sc = unsafe { as_container(base, src) };
        let cc = unsafe { as_container(base, clone) };
        if sc.is_null() || cc.is_null() {
            return;
        }
        let kids = (unsafe { container_children(base, src) }, unsafe {
            container_children(base, clone)
        });
        if let (Some((sn, sp)), Some((cn, cp))) = kids {
            for i in 0..sn.min(cn) as usize {
                unsafe { unshare(base, *sp.add(i), *cp.add(i), depth + 1) };
            }
        }
        for off in OWNED_CONTAINER_FIELDS {
            zero_if_shared(sc, cc, off);
        }
    }
    unsafe { unshare(base, src, clone, 0) };
    type DestroyWidget = unsafe extern "system" fn(*mut c_void);
    let destroy_widget: DestroyWidget = unsafe { std::mem::transmute(base + RVA_DESTROY_WIDGET) };
    unsafe { destroy_widget(clone) };
}

/// The behaviour objects of one widget itself (not its children).
unsafe fn collect_own_behaviours(node: *mut c_void, out: &mut Vec<usize>) {
    let bset = unsafe { *((node as usize + 0x78) as *const usize) };
    if bset == 0 {
        return;
    }
    let arr = unsafe { *(bset as *const usize) };
    let count = usize::from(unsafe { *((bset + 8) as *const u16) }).min(16);
    if arr == 0 {
        return;
    }
    for i in 0..count {
        let b = unsafe { *((arr + i * 8) as *const usize) };
        if b != 0 {
            out.push(b);
        }
    }
}

// Case-sensitive UI names, distinct from label hashes. VISE 0.5 copies the
// entire Settings element, then changes its text but not its widget path.
const MAP_WIDGET: u32 = 0x05E8_64AF; // PREFAB_List_Item_Map
const HASH_MAP_LABEL: u32 = 0x8860_E613; // PM_INDX_MAP
const SETTINGS_WIDGET: u32 = 0xFAD7_56AB; // PREFAB_List_Item_Settings
const RADIO_WIDGET: u32 = 0xEA37_8B46; // PREFAB_List_Item_Custom_Radio
const NAME_OFFSET: usize = 0x134;

fn separate_name(stock: u32, radio: u32, taken: bool) -> bool {
    stock == SETTINGS_WIDGET && stock == radio && !taken
}

/// VISE assigns labels dynamically. Resolve the actual registered caption,
/// not the first plugin row or a guessed ordinal. Never keep the borrowed text.
unsafe fn is_host_radio(base: usize, label: u32) -> bool {
    if !vise_pause_label(label) {
        return false;
    }
    type Lookup = unsafe extern "system" fn(*mut c_void, u32, u32) -> *const c_char;
    let lookup: Lookup = unsafe { std::mem::transmute(base + RVA_TEXT_LOOKUP) };
    let mut table = 0xFFFF_FFFE_A5B6_7FD4u64; // any text dictionary
    let value = unsafe { lookup(std::ptr::from_mut(&mut table).cast(), label, 0) };
    !value.is_null() && unsafe { std::ffi::CStr::from_ptr(value) } == c"Custom Radio Settings"
}

fn take_return(at: &AtomicU64, now: u64) -> bool {
    let stamp = at.swap(0, Ordering::AcqRel);
    stamp != 0 && now.saturating_sub(stamp) < 3000
}

// Map is the landing page's default when it can't restore a saved row.
// Never assume the first row is Map or clear another provider's selection.
fn stock_map(widget: u32, label: u32) -> bool {
    widget == MAP_WIDGET && label == HASH_MAP_LABEL
}

// Changing a row's animation name changes its path. The navigation manager
// resolves that path against a separate key on the panel, NOT its highlight.
const KEY_OFFSET: usize = 0x80;
const VT_SIDEBAR_NAV: usize = 0x061B_9F10;
const RVA_REKEY: usize = 0x0066_A840;
const RVA_REMEMBER: usize = 0x0230_B8C0;

// Only use these native UI helpers on the menu implementation we checked.
// On a different build leave VISE's stock entry and navigation untouched.
unsafe fn navigation_supported(base: usize) -> bool {
    const UI: [(usize, usize, u32); 5] = [
        (RVA_REKEY, 39, 0x0f5e_b6ba),
        (0x0066_A870, 30, 0xa8eb_6458),
        (0x0066_A890, 183, 0xf763_97f3),
        (RVA_REMEMBER, 79, 0x59b0_7dfe),
        (0x0050_C330, 134, 0x3ebd_0113),
    ];
    UI.iter().all(|&(offset, len, expected)| {
        let code = unsafe { std::slice::from_raw_parts((base + offset) as *const u8, len) };
        code.iter().fold(0x811c_9dc5u32, |h, &b| {
            (h ^ u32::from(b)).wrapping_mul(0x0100_0193)
        }) == expected
    })
}

fn distinct_key(stock: u64, radio: u64) -> bool {
    radio != 0 && stock != radio && radio as u32 == stock as u32
}

// Only the identified radio sibling can change. Names and keys owned by
// another provider, or by a newer host that already separates them, are not ours.
unsafe fn radio_identity(
    base: usize,
    panel: *mut c_void,
    stock: *mut c_void,
    radio: *mut c_void,
    taken: bool,
) -> bool {
    let name = |p: *mut c_void| (p as usize + NAME_OFFSET) as *mut u32;
    let key = |p: *mut c_void| unsafe { *((p as usize + KEY_OFFSET) as *const u64) };
    let parent = |p: *mut c_void| unsafe { *((p as usize + 0x70) as *const *mut c_void) };
    if parent(stock) != panel || parent(radio) != panel || !unsafe { navigation_supported(base) } {
        crate::log("sidebar: unverified navigation layout; using VISE selection");
        return false;
    }
    let stock_key = key(stock);
    let old_key = key(radio);
    let old_name = unsafe { *name(radio) };
    if old_name == RADIO_WIDGET {
        return distinct_key(stock_key, old_key);
    }
    if !separate_name(unsafe { *name(stock) }, old_name, taken)
        || (old_key != 0 && old_key != stock_key)
    {
        crate::log("sidebar: preserved host-assigned row identity");
        return false;
    }

    type Rekey = unsafe extern "system" fn(*mut c_void);
    let refresh: Rekey = unsafe { std::mem::transmute(base + RVA_REKEY) };
    unsafe {
        *name(radio) = RADIO_WIDGET;
        refresh(radio);
    }
    let new_key = key(radio);
    if !distinct_key(stock_key, new_key) {
        // Do not leave an animation name that navigation cannot resolve.
        unsafe {
            *name(radio) = old_name;
            *((radio as usize + KEY_OFFSET) as *mut u64) = old_key;
        }
        crate::log("sidebar: radio key not distinct; restored original row identity");
        return false;
    }
    crate::log(&format!(
        "sidebar: native navigation key Settings={stock_key:016X} Radio={new_key:016X}"
    ));
    true
}

#[derive(PartialEq, Eq, Debug)]
enum SavedRow {
    Radio,
    Default,
    Other,
}
fn saved_row(last: Option<u32>) -> SavedRow {
    match last {
        Some(RADIO_WIDGET) => SavedRow::Radio,
        None | Some(MAP_WIDGET | SETTINGS_WIDGET) => SavedRow::Default,
        _ => SavedRow::Other,
    }
}

// The game re-enters its navigation group AFTER the Settings exit callback.
// Remember the real child for that restore, not a second visual highlight.
// No borrowed panel, behavior or path is retained for the next frame.
unsafe fn remember_radio(base: usize, panel: *mut c_void, radio: *mut c_void) -> bool {
    let mut behaviors = Vec::new();
    unsafe { collect_own_behaviours(panel, &mut behaviors) };
    let mut nav = behaviors
        .into_iter()
        .filter(|&p| unsafe { *(p as *const usize) == base + VT_SIDEBAR_NAV });
    let Some(group) = nav.next() else {
        crate::log("sidebar: no native navigation group on return");
        return false;
    };
    if nav.next().is_some() {
        return false;
    }
    let path = group + 0x78;
    let ids = (path + 0x10) as *const u32;
    let count = unsafe { *((path + 8) as *const usize) };
    if count > 48 || (count != 0 && unsafe { *(path as *const *const u32) } != ids) {
        crate::log("sidebar: unfamiliar navigation path; left untouched");
        return false;
    }
    let last = count.checked_sub(1).map(|i| unsafe { *ids.add(i) });
    match saved_row(last) {
        SavedRow::Radio => crate::log("sidebar: Back kept native radio path"),
        SavedRow::Other => crate::log("sidebar: Back preserved another navigation target"),
        SavedRow::Default => {
            type Remember = unsafe extern "system" fn(*mut c_void, *mut c_void, i32, i32);
            let remember: Remember = unsafe { std::mem::transmute(base + RVA_REMEMBER) };
            // Keep the group's own navigation coordinates and use its path builder.
            unsafe {
                remember(
                    path as *mut c_void,
                    radio,
                    *((path + 0xd8) as *const i32),
                    *((path + 0xdc) as *const i32),
                );
            }
            let n = unsafe { *((path + 8) as *const usize) };
            let ok = (1..=48).contains(&n) && unsafe { *ids.add(n - 1) } == RADIO_WIDGET;
            crate::log(&format!(
                "sidebar: Back remembered native radio path={ok} previous={last:?}"
            ));
            return ok;
        }
    }
    true
}

// Only cancel a pending VISE return here. The script thread never touches UI objects.
#[unsafe(no_mangle)]
pub extern "C" fn cr_cancel_sidebar_return() {
    if official() {
        RETURN_FOCUS.store(0, Ordering::Release);
    }
}

/// Called on the UI thread, after the original exit and VISE handoff. The
/// landing panel can be reused without a new page-enter callback. If it is
/// still unavailable, leave the request for the next landing callback.
pub(crate) unsafe fn after_radio_exit() {
    let base = IMAGE_BASE.load(Ordering::Acquire);
    if !official()
        || !crate::READY.load(Ordering::Acquire)
        || base == 0
        || ORIG_PAGE_HOST_ENTER.load(Ordering::Acquire) == 0
    {
        return;
    }
    return_to_radio(true);
    if !unsafe { bind_sidebar(base, true) } {
        crate::log("sidebar: Back waiting for the landing view");
    }
}

unsafe fn bind_sidebar(base: usize, after_exit: bool) -> bool {
    let hosted = official();
    let returning = hosted && RETURN_FOCUS.load(Ordering::Acquire) != 0;
    let view = unsafe { lookup_live_pause_view(base) };
    if view.is_null() {
        return false;
    }
    let stack_panel = unsafe { find_sidebar_stack_panel(base, view, 0) };
    if stack_panel.is_null() {
        return false;
    }
    let Some((count, children)) = (unsafe { container_children(base, stack_panel) }) else {
        return false;
    };
    let mut settings: Option<(u32, *mut c_void, *mut c_void)> = None;
    let mut button = std::ptr::null_mut::<c_void>();
    let mut last_provider = None;
    let mut name_taken = false;
    let mut other_focused = false;
    let mut map_focused = false;
    for i in 0..count as usize {
        let child = unsafe { *children.add(i) };
        if child.is_null() || unsafe { *(child as *const usize) } != base + VT_SIDEBAR_BUTTON {
            continue;
        }
        if hosted {
            name_taken |=
                unsafe { *((child as usize + NAME_OFFSET) as *const u32) } == RADIO_WIDGET;
        }
        let text = unsafe { find_button_uitext(base, child, 0) };
        if text.is_null() {
            continue;
        }
        let label = unsafe { *((text as usize + 0x198) as *const u32) };
        if label == HASH_SETTINGS_LABEL && settings.is_none() {
            settings = Some((i as u32, child, text));
            continue;
        }
        if hosted {
            if unsafe { is_host_radio(base, label) } {
                if !button.is_null() {
                    return false;
                }
                button = child;
            } else if returning {
                let (_, focus) = unsafe { button_behaviours(base, child) };
                if focus != 0 && unsafe { *((focus + 0x40) as *const u8) } != 0 {
                    let id = unsafe { *((child as usize + NAME_OFFSET) as *const u32) };
                    if !map_focused && stock_map(id, label) {
                        map_focused = true;
                    } else {
                        other_focused = true;
                    }
                }
            }
            continue;
        }
        // VISE rebinds its own rows by ordinal when the landing page
        // reattaches. Inserting in front of them would steal their focus.
        if VIA_VISE.load(Ordering::Acquire) && vise_pause_label(label) {
            last_provider = Some(i as u32);
        }
        if label == HASH_RADIO {
            button = child;
        }
    }
    let Some((settings_idx, settings_btn, settings_text)) = settings else {
        return false;
    };
    if hosted {
        // VISE still owns registration and dispatch. Keep the animation name
        // and its native lookup key together for the entire life of this panel.
        if button.is_null() || button == settings_btn {
            return false;
        }
        if !unsafe { radio_identity(base, stack_panel, settings_btn, button, name_taken) } {
            cr_cancel_sidebar_return();
            return true;
        }
        if !returning {
            return true;
        }
        if other_focused {
            cr_cancel_sidebar_return();
            crate::log("sidebar: Back left another focused row alone");
            return true;
        }
        let stamp = RETURN_FOCUS.load(Ordering::Acquire);
        if stamp == 0 || now_ms().saturating_sub(stamp) >= 3000 {
            cr_cancel_sidebar_return();
            return true;
        }
        if !unsafe { remember_radio(base, stack_panel, button) } {
            return false;
        }
        let _ = RETURN_FOCUS.compare_exchange(stamp, 0, Ordering::AcqRel, Ordering::Acquire);
        crate::log(&format!(
            "sidebar: Back {} map_focused={map_focused}; selection by native navigation",
            if after_exit { "exit" } else { "landing" }
        ));
        return true;
    }
    if button.is_null() && !INJECT_DISABLED.load(Ordering::Acquire) {
        button = unsafe {
            clone_settings_button(
                base,
                stack_panel,
                settings_btn,
                settings_text,
                HASH_RADIO,
                after_providers(settings_idx, last_provider),
            )
        };
    }
    if button.is_null() {
        return false;
    }
    let (stock, _) = unsafe { button_behaviours(base, settings_btn) };
    let (radio, focus) = unsafe { button_behaviours(base, button) };
    if stock == 0 || radio == 0 || stock == radio {
        crate::log("sidebar: no distinct Settings actions; leaving stock navigation alone");
        return false;
    }
    STOCK_ACCEPT.store(stock, Ordering::Release);
    RADIO_ACCEPT.store(radio, Ordering::Release);
    crate::log("Custom Radio Settings present directly below Settings; distinct actions bound");
    if take_return(&RETURN_FOCUS, now_ms()) && focus != 0 {
        type SetFocused = unsafe extern "system" fn(*mut c_void, u8) -> u8;
        let set: SetFocused = unsafe { std::mem::transmute(base + RVA_FOCUSABLE_SET_FOCUSED) };
        unsafe {
            set(focus as *mut c_void, 1);
        }
    }
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn cr_radio_label(hash: u32) -> *const c_char {
    if hash == HASH_RADIO {
        return c"Custom Radio Settings".as_ptr();
    }
    crate::native_screen::text_for(hash).unwrap_or(std::ptr::null())
}

unsafe extern "system" fn hook_text_lookup(
    ctx: *mut c_void,
    hash: u32,
    flag: u32,
) -> *const c_char {
    let text = cr_radio_label(hash);
    if !text.is_null() {
        return text;
    }
    type Orig = unsafe extern "system" fn(*mut c_void, u32, u32) -> *const c_char;
    let orig: Orig = unsafe { std::mem::transmute(ORIG_TEXT_LOOKUP.load(Ordering::Acquire)) };
    unsafe { orig(ctx, hash, flag) }
}

/// Bind on each landing setup, including a newly created view on Back.
unsafe extern "system" fn hook_page_enter(
    host: *mut c_void,
    a1: usize,
    a2: usize,
    a3: usize,
) -> usize {
    type Orig = unsafe extern "system" fn(*mut c_void, usize, usize, usize) -> usize;
    let orig: Orig = unsafe { std::mem::transmute(ORIG_PAGE_HOST_ENTER.load(Ordering::Acquire)) };
    let ret = unsafe { orig(host, a1, a2, a3) };
    let base = IMAGE_BASE.load(Ordering::Acquire);
    if base == 0 || host.is_null() {
        return ret;
    }
    let page = unsafe { *((host as usize + 0x188) as *const u32) };
    if page != PAUSE_LANDING_PAGE_KEY {
        return ret;
    }
    RADIO_ACCEPT.store(0, Ordering::Release);
    STOCK_ACCEPT.store(0, Ordering::Release);
    RADIO_PRESS.store(0, Ordering::Release);
    if crate::READY.load(Ordering::Acquire)
        && unsafe { *((host as usize + 0x181) as *const u8) } != 0
        && !unsafe { bind_sidebar(base, false) }
    {
        crate::log("sidebar: no usable radio action on landing setup");
    }
    ret
}

fn dispatch_select(press: &AtomicU64, radio: bool, dispatch: impl FnOnce() -> u32) -> u32 {
    // A transition can be dispatched inside the behaviour or queued for the next UI tick.
    // A non-matching message returns zero, so undo only our own provisional change.
    let mark = if radio { now_ms().max(1) } else { 0 };
    let prev = press.swap(mark, Ordering::AcqRel);
    let handled = dispatch();
    if handled == 0 {
        let _ = press.compare_exchange(mark, prev, Ordering::AcqRel, Ordering::Acquire);
    }
    handled
}

unsafe extern "system" fn hook_selectable(action: *mut c_void, message: *mut c_void) -> u32 {
    type Orig = unsafe extern "system" fn(*mut c_void, *mut c_void) -> u32;
    let orig: Orig = unsafe { std::mem::transmute(ORIG_SELECTABLE.load(Ordering::Acquire)) };
    let radio = action as usize == RADIO_ACCEPT.load(Ordering::Acquire);
    if action.is_null() || (!radio && action as usize != STOCK_ACCEPT.load(Ordering::Acquire)) {
        return unsafe { orig(action, message) };
    }
    let result = dispatch_select(&RADIO_PRESS, radio, || unsafe { orig(action, message) });
    if result != 0 && radio {
        crate::log("sidebar: radio action accepted");
    }
    result
}

fn take_radio(press: &AtomicU64, app: u32, entry: u32, now: u64) -> bool {
    let at = press.swap(0, Ordering::AcqRel);
    app == APP_HASH_SETTINGS_MENU
        && entry == ENTRY_FROM_PAUSE
        && at != 0
        && now.saturating_sub(at) <= 2000
}

unsafe extern "system" fn hook_launch_node_exec(node: *mut c_void) -> usize {
    if !node.is_null() {
        let app = unsafe { *((node as usize + 0x20) as *const u32) };
        let entry = unsafe { *((node as usize + 0x28) as *const u32) };
        let radio = take_radio(&RADIO_PRESS, app, entry, now_ms());
        if app == APP_HASH_SETTINGS_MENU && entry == ENTRY_FROM_PAUSE {
            FROM_SIDEBAR.store(radio, Ordering::Release);
            if radio {
                crate::native_screen::request(crate::native_screen::SCREEN_RADIO);
                crate::log("sidebar: launching radio tabs");
            } else {
                crate::native_screen::request(crate::native_screen::SCREEN_NONE);
                crate::log("sidebar: launching normal Settings");
            }
        }
    }
    type Orig = unsafe extern "system" fn(*mut c_void) -> usize;
    let orig: Orig = unsafe { std::mem::transmute(ORIG_LAUNCH_NODE_EXEC.load(Ordering::Acquire)) };
    unsafe { orig(node) }
}

/// Register the native UI once after checking the supported build.
// A second settings provider can legitimately own the same screen.
// Report that *before* registering anything. Never chain an unknown callback.
static SHARED_UI: AtomicBool = AtomicBool::new(false);
#[unsafe(no_mangle)]
pub extern "C" fn cr_shared_ui() -> bool {
    SHARED_UI.load(Ordering::Acquire)
}
static USE_DICTIONARY: AtomicBool = AtomicBool::new(false);
#[unsafe(no_mangle)]
pub extern "C" fn cr_uses_dictionary() -> bool {
    USE_DICTIONARY.load(Ordering::Acquire)
}

static VIA_VISE: AtomicBool = AtomicBool::new(false);
fn vise_pause_label(label: u32) -> bool {
    // TextHook::add in VISE 0.4.0 and 0.5.0 allocates 256 consecutive label IDs.
    (0x4C41_5251..=0x4C41_5350).contains(&label)
}
fn after_providers(settings: u32, provider: Option<u32>) -> u32 {
    settings.max(provider.unwrap_or(0)) + 1
}

#[cfg(not(test))]
unsafe extern "C" {
    fn cr_vise_route(entry: *const u8) -> usize;
}
fn verified_route(entry: &[u8]) -> usize {
    if entry.len() != 16 {
        return 0;
    }
    #[cfg(not(test))]
    // SAFETY: the verifier reads the 16-byte command registration only.
    unsafe { cr_vise_route(entry.as_ptr()) }
    #[cfg(test)]
    0
}

fn shared_route(rva: usize, entry: &[u8], verify: impl FnOnce(&[u8]) -> usize) -> Option<usize> {
    if rva != crate::native_screen::RVA_UI_COMMAND {
        return None;
    }
    let route = verify(entry);
    (route != 0).then_some(route)
}

// The official host owns its sidebar, selection, launch and command router.
// We only observe landing setup to reconcile the live radio widget on that path.
static OFFICIAL: AtomicBool = AtomicBool::new(false);
#[cfg(test)]
pub(crate) fn set_official_for_test(on: bool) {
    OFFICIAL.store(on, Ordering::Release);
}
pub(crate) fn official() -> bool {
    OFFICIAL.load(Ordering::Acquire)
}

pub fn install(base: usize, have_dictionary: bool, use_api: bool) {
    OFFICIAL.store(use_api, Ordering::Release);
    RETURN_FOCUS.store(0, Ordering::Release);
    FROM_SIDEBAR.store(false, Ordering::Release);
    VIA_VISE.store(false, Ordering::Release);
    USE_DICTIONARY.store(false, Ordering::Release);
    SHARED_UI.store(false, Ordering::Release);
    // SAFETY: the executable is mapped at `base`; reading its code bytes.
    let actual = unsafe {
        std::slice::from_raw_parts(
            (base + RVA_TEXT_LOOKUP) as *const u8,
            PROLOGUE_TEXT_LOOKUP.len(),
        )
    };
    // Do not replace another provider's text resolver. If the other UI
    // registrations are pristine, reuse the radio's own label dictionary.
    let shared_text = actual != PROLOGUE_TEXT_LOOKUP;
    if shared_text && !have_dictionary {
        SHARED_UI.store(true, Ordering::Release);
        crate::log(
            "pause entries: another UI or a different build owns text lookup; native menu skipped",
        );
        return;
    }
    let slots: [(&str, u32, usize, usize, &AtomicUsize); 3] = [
        (
            "page enter",
            SLOT_PAGE_HOST_ENTER,
            EXP_PAGE_HOST_ENTER,
            hook_page_enter as *const () as usize,
            &ORIG_PAGE_HOST_ENTER,
        ),
        (
            "sidebar selection",
            SLOT_SELECTABLE,
            EXP_SELECTABLE,
            hook_selectable as *const () as usize,
            &ORIG_SELECTABLE,
        ),
        (
            "app launch",
            SLOT_LAUNCH_NODE_EXEC,
            EXP_LAUNCH_NODE_EXEC,
            hook_launch_node_exec as *const () as usize,
            &ORIG_LAUNCH_NODE_EXEC,
        ),
    ];
    // With VISE, observe only the landing lifecycle. Never replace another
    // provider's observer, or disable the official menu if this slot is busy.
    let slots = if !use_api {
        &slots[..]
    } else if unsafe { crate::host::read_slot(base + SLOT_PAGE_HOST_ENTER as usize) }
        == base + EXP_PAGE_HOST_ENTER
    {
        &slots[..1]
    } else {
        crate::log("sidebar: landing setup in use; leaving focus to VISE");
        &slots[..0]
    };
    for &(name, slot, expected, _, _) in slots {
        // SAFETY: the slot lies inside the mapped executable.
        let v = unsafe { crate::host::read_slot(base + slot as usize) };
        if v != base + expected {
            SHARED_UI.store(true, Ordering::Release);
            crate::log(&format!(
                "pause entries: {name} slot holds {v:#x}, not the expected function; nothing installed"
            ));
            return;
        }
    }
    use crate::native_screen as ns;
    let screen_detours: [(&str, usize, &[u8], usize, &AtomicUsize); 4] = [
        (
            "radio page commands",
            ns::RVA_UI_COMMAND,
            ns::PROLOGUE_UI_COMMAND,
            ns::hook_ui_command as *const () as usize,
            &ns::ORIG_UI_COMMAND,
        ),
        (
            "settings tabs",
            ns::RVA_FILL_TABS,
            ns::PROLOGUE_FILL_TABS,
            ns::hook_fill_tabs as *const () as usize,
            &ns::ORIG_FILL_TABS,
        ),
        (
            "settings rows",
            ns::RVA_FILL_ROWS,
            ns::PROLOGUE_FILL_ROWS,
            ns::hook_fill_rows as *const () as usize,
            &ns::ORIG_FILL_ROWS,
        ),
        (
            "settings update",
            ns::RVA_SCREEN_UPDATE,
            ns::PROLOGUE_SCREEN_UPDATE,
            ns::hook_screen_update as *const () as usize,
            &ns::ORIG_SCREEN_UPDATE,
        ),
    ];
    // The first entry is the legacy command router. Never even inspect it
    // when VISE offers command callbacks. Keep every widget check intact.
    let screen_detours = &screen_detours[usize::from(use_api)..];
    let mut via_vise = None;
    for &(name, rva, expected, _, _) in screen_detours {
        // SAFETY: the executable is mapped at `base`; reading its code bytes.
        let actual =
            unsafe { std::slice::from_raw_parts((base + rva) as *const u8, expected.len()) };
        if actual != expected {
            if let Some(route) = shared_route(rva, actual, verified_route) {
                via_vise = Some(route);
                continue;
            }
            SHARED_UI.store(true, Ordering::Release);
            crate::log(&format!(
                "pause entries: {name} entry bytes differ; nothing installed"
            ));
            return;
        }
    }
    // SAFETY: the slot lies inside the mapped executable.
    let exit_slot = unsafe { crate::host::read_slot(base + ns::SLOT_SETTINGS_APP_EXIT as usize) };
    if exit_slot != base + ns::EXP_SETTINGS_APP_EXIT {
        SHARED_UI.store(true, Ordering::Release);
        crate::log(&format!(
            "pause entries: settings-app exit slot holds {exit_slot:#x}; nothing installed"
        ));
        return;
    }
    IMAGE_BASE.store(base, Ordering::Release);
    ns::init(base);
    for &(name, rva, entry, hook, orig) in screen_detours {
        // VISE owns the game's route for the entire session. Leave it
        // untouched and wrap only its verified command handler instead.
        let (target, callback) = match via_vise {
            Some(route) if rva == ns::RVA_UI_COMMAND => {
                (route, ns::hook_vise_command as *const () as usize)
            }
            _ => (base + rva, hook),
        };
        if let Err(e) = crate::host::detour(target, entry, callback, orig) {
            if via_vise.is_some() {
                SHARED_UI.store(true, Ordering::Release);
            }
            crate::log(&format!("pause entries: failed to hook {name}: {e}"));
            return;
        }
    }
    ns::ORIG_SETTINGS_APP_EXIT.store(base + ns::EXP_SETTINGS_APP_EXIT, Ordering::Release);
    // SAFETY: verified UI slot and target above.
    if let Err(e) = unsafe {
        crate::host::write_slot(
            base + ns::SLOT_SETTINGS_APP_EXIT as usize,
            ns::hook_settings_app_exit as *const () as usize,
        )
    } {
        crate::log(&format!(
            "pause entries: failed to hook the settings-app exit: {e}"
        ));
        return;
    }
    if shared_text {
        USE_DICTIONARY.store(true, Ordering::Release);
    } else if let Err(e) = crate::host::detour(
        base + RVA_TEXT_LOOKUP,
        PROLOGUE_TEXT_LOOKUP,
        hook_text_lookup as *const () as usize,
        &ORIG_TEXT_LOOKUP,
    ) {
        crate::log(&format!(
            "pause entries: failed to hook the text lookup: {e}"
        ));
        return;
    }
    VIA_VISE.store(via_vise.is_some(), Ordering::Release);
    let mut swapped: Vec<(u32, usize)> = Vec::new();
    for &(name, slot, expected, hook, orig) in slots {
        orig.store(base + expected, Ordering::Release);
        // SAFETY: verified UI slot and target above.
        if let Err(e) = unsafe { crate::host::write_slot(base + slot as usize, hook) } {
            crate::log(&format!("pause entries: failed to hook {name}: {e}"));
            if use_api {
                // The API still works if the optional observer is unavailable.
                orig.store(0, Ordering::Release);
                break;
            }
            for (s, a) in swapped {
                let _ = unsafe { crate::host::write_slot(base + s as usize, a) };
            }
            return;
        }
        swapped.push((slot, base + expected));
    }
    crate::READY.store(true, Ordering::Release);
}

static RETURN_FOCUS: AtomicU64 = AtomicU64::new(0);
static FROM_SIDEBAR: AtomicBool = AtomicBool::new(false);
pub(crate) fn return_to_radio(hosted: bool) {
    if hosted || FROM_SIDEBAR.swap(false, Ordering::AcqRel) {
        RETURN_FOCUS.store(now_ms().max(1), Ordering::Release);
    }
}
#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    #[test]
    fn only_confirmed_vise_commands_are_shareable() {
        use crate::native_screen as ns;
        let route = ns::RVA_UI_COMMAND;
        let other = ns::RVA_FILL_TABS;
        assert_eq!(shared_route(route, &[0; 16], |_| 123), Some(123));
        assert_eq!(shared_route(route, &[0; 16], |_| 0), None);
        assert_eq!(shared_route(other, &[0; 16], |_| panic!("wrong target")), None);
        assert_eq!(after_providers(5, None), 6);
        assert_eq!(after_providers(5, Some(7)), 8);
        assert_eq!(after_providers(5, Some(4)), 6);
        assert!(vise_pause_label(0x4C41_5251) && vise_pause_label(0x4C41_5350));
        assert!(!vise_pause_label(0x4C41_5351) && !vise_pause_label(HASH_RADIO));
    }

    pub(crate) fn exercise_launch(launch: unsafe extern "system" fn(*mut c_void) -> usize) {
        use crate::native_screen::{SCREEN_NONE, SCREEN_RADIO};
        unsafe extern "system" fn accept(_: *mut c_void, message: *mut c_void) -> u32 {
            if message.is_null() { 0 } else { 2 }
        }
        let mut actions = [0u64; 3];
        let [radio, stock, other] = actions
            .each_mut()
            .map(|a| std::ptr::from_mut(a).cast::<c_void>());
        RADIO_ACCEPT.store(radio as usize, Ordering::Release);
        STOCK_ACCEPT.store(stock as usize, Ordering::Release);
        ORIG_SELECTABLE.store(accept as *const () as usize, Ordering::Release);
        ORIG_LAUNCH_NODE_EXEC.store(launch as *const () as usize, Ordering::Release);
        let mut fields = [0u32; 12];
        fields[8] = APP_HASH_SETTINGS_MENU;
        fields[10] = ENTRY_FROM_PAUSE;
        let node = fields.as_mut_ptr().cast::<c_void>();
        for (button, expected) in [
            (stock, SCREEN_NONE),
            (other, SCREEN_NONE),
            (radio, SCREEN_RADIO),
            (stock, SCREEN_NONE),
            (radio, SCREEN_RADIO),
        ] {
            unsafe {
                assert_eq!(hook_selectable(button, node), 2);
                assert_eq!(hook_launch_node_exec(node), expected as usize);
                return_to_radio(false);
                assert_eq!(
                    RETURN_FOCUS.swap(0, Ordering::AcqRel) != 0,
                    expected == SCREEN_RADIO
                );
                assert_eq!(hook_selectable(button, std::ptr::null_mut()), 0);
                assert_eq!(hook_launch_node_exec(node), SCREEN_NONE as usize);
            }
        }
        RADIO_ACCEPT.store(0, Ordering::Release);
        STOCK_ACCEPT.store(0, Ordering::Release);
        ORIG_SELECTABLE.store(0, Ordering::Release);
        ORIG_LAUNCH_NODE_EXEC.store(0, Ordering::Release);
    }
    #[test]
    fn hosted_widget_name_changes_only_for_the_stock_duplicate() {
        assert!(separate_name(SETTINGS_WIDGET, SETTINGS_WIDGET, false));
        assert!(!separate_name(SETTINGS_WIDGET, SETTINGS_WIDGET, true));
        assert!(!separate_name(SETTINGS_WIDGET, RADIO_WIDGET, true));
        assert!(!separate_name(SETTINGS_WIDGET, 42, false));
        assert!(!separate_name(0, 0, false));
    }
    #[test]
    fn back_resolves_a_navigation_key_not_a_paint_flag() {
        assert!(stock_map(MAP_WIDGET, HASH_MAP_LABEL));
        assert!(!stock_map(MAP_WIDGET, 0x4C41_5251));
        assert!(!stock_map(SETTINGS_WIDGET, HASH_MAP_LABEL));
        let stock = (1u64 << 32) | 123;
        let radio = (2u64 << 32) | 123;
        assert!(!distinct_key(stock, stock));
        assert!(!distinct_key(stock, 0));
        assert!(!distinct_key(stock, radio + 1));
        assert!(distinct_key(stock, radio));
        assert_eq!(saved_row(Some(RADIO_WIDGET)), SavedRow::Radio);
        assert_eq!(saved_row(Some(MAP_WIDGET)), SavedRow::Default);
        assert_eq!(saved_row(Some(SETTINGS_WIDGET)), SavedRow::Default);
        assert_eq!(saved_row(None), SavedRow::Default);
        assert_eq!(saved_row(Some(0x4c41_5251)), SavedRow::Other);
    }
    #[test]
    fn pending_focus_is_consumed_once_and_expires() {
        let pending = AtomicU64::new(1234);
        assert!(take_return(&pending, 1300));
        assert!(!take_return(&pending, 1301));
        pending.store(1234, Ordering::Release);
        assert!(!take_return(&pending, 4234));
    }
    #[test]
    fn shared_dictionary_exposes_radio_labels_only() {
        assert_eq!(
            unsafe { std::ffi::CStr::from_ptr(cr_radio_label(HASH_RADIO)) },
            c"Custom Radio Settings"
        );
        assert!(cr_radio_label(HASH_SETTINGS_LABEL).is_null());
        assert!(cr_radio_label(0xdeadbeef).is_null());
    }
    #[test]
    fn accepted_radio_routes_once_even_when_launch_is_nested() {
        let press = AtomicU64::new(0);
        let launch = || take_radio(&press, APP_HASH_SETTINGS_MENU, ENTRY_FROM_PAUSE, now_ms());
        assert!(!launch());
        assert_eq!(
            dispatch_select(&press, true, || {
                assert!(launch());
                2
            }),
            2
        );
        assert!(!launch());
        dispatch_select(&press, true, || 2);
        dispatch_select(&press, false, || 0); // unrelated event
        assert!(launch());
        assert!(!launch());
    }
    #[test]
    fn stock_cancelled_expired_and_other_origins_do_not_route() {
        let press = AtomicU64::new(0);
        let launch = || take_radio(&press, APP_HASH_SETTINGS_MENU, ENTRY_FROM_PAUSE, now_ms());
        dispatch_select(&press, true, || 0);
        assert!(!launch());
        dispatch_select(&press, true, || 2);
        dispatch_select(&press, false, || 2);
        assert!(!launch());
        for (app, entry, now) in [
            (1, ENTRY_FROM_PAUSE, 101),
            (APP_HASH_SETTINGS_MENU, 0, 102),
            (APP_HASH_SETTINGS_MENU, ENTRY_FROM_PAUSE, 2101),
        ] {
            press.store(100, Ordering::Release);
            assert!(!take_radio(&press, app, entry, now));
            assert!(!launch());
        }
    }
}
