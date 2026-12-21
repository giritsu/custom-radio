// SPDX-License-Identifier: GPL-3.0-or-later
//! Private bridge between the VISE radio tick and the game's native Settings app.
//! UI callbacks never touch radio.ini, media, audio, or mutable C++ state.
#![cfg_attr(test, allow(dead_code))]
mod host;
mod native_screen;
mod pause_entries;

use std::collections::VecDeque;
#[cfg(not(test))]
use std::ffi::CString;
use std::ffi::{CStr, c_char};
use std::sync::{
    Mutex,
    atomic::{AtomicBool, AtomicUsize, Ordering},
};

#[cfg(not(test))]
unsafe extern "C" {
    fn cr_log(s: *const c_char);
    fn cr_prepare(target: usize, hook: usize) -> usize;
}
fn log(s: &str) {
    #[cfg(not(test))]
    if let Ok(t) = CString::new(s) {
        unsafe {
            cr_log(t.as_ptr());
        }
    }
    #[cfg(test)]
    eprintln!("{}", s);
}

#[repr(C)]
pub struct Wire {
    tab: *const c_char,
    section: *const c_char,
    label: *const c_char,
    help: *const c_char,
    kind: u32,
    current: i32,
    max: i32,
    availability: u32, // Wire: 0 locked, 1 enabled, 2 hidden
    token: u32,
    flags: u32,
    minimum: i32,
    step: i32,
}
const _: () = assert!(std::mem::size_of::<Wire>() == 64);
#[derive(Clone, Default, PartialEq, Debug)]
struct Item {
    tab: String,
    section: String,
    label: String,
    help: String,
    kind: u32,
    current: i32,
    max: i32,
    availability: u32,
    token: u32,
    flags: u32,
    minimum: i32,
    step: i32,
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Event {
    kind: u32,
    row: u32,
    value: i32,
    token: u32,
}
static QUEUE: Mutex<VecDeque<Event>> = Mutex::new(VecDeque::new());
static SNAPSHOT: Mutex<Vec<Item>> = Mutex::new(Vec::new());
static CHANGED: AtomicBool = AtomicBool::new(false);
static READY: AtomicBool = AtomicBool::new(false);

fn enqueue(kind: u32, row: u32, value: i32, token: u32) -> bool {
    let mut q = QUEUE.lock().unwrap_or_else(|e| e.into_inner());
    // Only continuous changes to the same slider can be collapsed.
    if kind == 4
        && let Some(last) = q.back_mut()
        && last.kind == 4
        && last.row == row
        && last.token == token
    {
        last.value = value;
        return true;
    }
    if q.len() >= 256 && kind >= 3 {
        return false;
    }
    q.push_back(Event {
        kind,
        row,
        value,
        token,
    });
    true
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn cr_poll(out: *mut Event) -> bool {
    if out.is_null() {
        return false;
    }
    if let Some(e) = QUEUE.lock().unwrap_or_else(|e| e.into_inner()).pop_front() {
        unsafe {
            out.write(e);
        }
        return true;
    }
    false
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn cr_publish(rows: *const Wire, n: usize) -> bool {
    if rows.is_null() || n == 0 || n > 256 {
        return false;
    }
    let mut next = Vec::with_capacity(n);
    for w in unsafe { std::slice::from_raw_parts(rows, n) } {
        if w.kind > 3
            || w.availability > 2
            || w.current < 0
            || w.max < 1
            || w.step < 1
            || w.step > w.max
            // UIMeter draws from zero, not from a negative lower bound.
            || w.minimum < 0
            || w.minimum.checked_add(w.max).is_none()
            || (w.kind != 1 && (w.minimum != 0 || w.step != 1))
            || w.current > w.max
            || [w.tab, w.section, w.label, w.help]
                .iter()
                .any(|s| s.is_null())
        {
            return false;
        }
        let text = |p| unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned();
        next.push(Item {
            tab: text(w.tab),
            section: text(w.section),
            label: text(w.label),
            help: text(w.help),
            kind: w.kind,
            current: w.current,
            max: w.max,
            availability: w.availability,
            token: w.token,
            flags: w.flags,
            minimum: w.minimum,
            step: w.step,
        });
    }
    let mut old = SNAPSHOT.lock().unwrap_or_else(|e| e.into_inner());
    // Root IDs are permanent. The optional tail is a single contextual page, never
    // installed until the UI thread can retire the previous native items.
    let root_len = |v: &[Item]| v.iter().take_while(|i| i.flags & 4 == 0).count();
    let roots = root_len(&next);
    if roots == 0
        || next[roots..]
            .iter()
            .any(|x| x.flags & 4 == 0 || x.tab != next[roots].tab)
        || (roots < n && !next[..roots].iter().any(|x| x.tab == next[roots].tab))
        || (!old.is_empty()
            && (root_len(&old) != roots
                || old[..roots].iter().zip(&next[..roots]).any(|(a, b)| {
                    a.kind != b.kind
                        || a.tab != b.tab
                        || a.section != b.section
                        || a.minimum != b.minimum
                        || a.step != b.step
                })))
    {
        return false;
    }
    *old = next;
    CHANGED.store(true, Ordering::Release);
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn cr_active() -> bool {
    native_screen::active()
}

#[cfg(not(test))]
fn prepare(target: usize, hook: usize, original: &AtomicUsize) -> Result<(), String> {
    let p = unsafe { cr_prepare(target, hook) };
    if p == 0 {
        return Err("UI callback unavailable".into());
    }
    original.store(p, Ordering::Release);
    Ok(())
}

#[cfg(not(test))]
#[unsafe(no_mangle)]
pub extern "C" fn cr_install(base: usize, have_dictionary: bool, official: bool) -> bool {
    if base == 0
        || SNAPSHOT
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .is_empty()
    {
        return false;
    }
    pause_entries::install(base, have_dictionary, official);
    READY.load(Ordering::Acquire)
}

#[unsafe(no_mangle)]
pub extern "C" fn cr_shutdown() {
    READY.store(false, Ordering::Release);
    native_screen::request(native_screen::SCREEN_NONE);
    host::restore();
}

#[cfg(test)]
fn prepare(_: usize, _: usize, _: &AtomicUsize) -> Result<(), String> {
    Err("no game in offline tests".into())
}
