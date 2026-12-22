//! Learn world-radio handles from the title's override calls
//! (`radio_objects.cpp` in the upstream Custom Radio Station).
use crate::{
    services::{self, Services},
    title::HOOK_GATE,
};
use pengvin_mod::hooks::{Hooks, Regs};
use std::sync::Mutex;

const PUSH_OVERRIDE: usize = 0x04bf73e0;
const SIGNATURE: &[u8] = &[0x56, 0x48, 0x83, 0xec, 0x40, 0x83, 0x79, 0x10, 0x00];
static OBJECTS: Mutex<Vec<[u64; 2]>> = Mutex::new(Vec::new());

pub fn validate(s: &Services) -> bool {
    s.matches(PUSH_OVERRIDE, SIGNATURE)
}
pub fn stage(s: &Services, hooks: &Hooks) -> bool {
    unsafe {
        hooks.stage_entry(
            s.host.base + PUSH_OVERRIDE,
            &SIGNATURE[..5],
            Some(before),
            None,
            0,
            Some(&HOOK_GATE),
        )
    }
}
unsafe extern "C" fn before(_user: usize, regs: *mut Regs) {
    let Some(_life) = services::hook_guard() else {
        return;
    };
    let Some(s) = services::get() else { return };
    let ctx = unsafe { (*regs).rcx as usize };
    let count = s.u32(ctx + 0x10).unwrap_or(0);
    let args = s.u64(ctx).unwrap_or(0) as usize;
    if count < 2 || args == 0 {
        return;
    }
    let Some(lo) = s.u64(args) else { return };
    let Some(hi) = s.u64(args + 8) else { return };
    if lo == 0 && hi == 0 {
        return;
    }
    let Ok(mut objects) = OBJECTS.try_lock() else {
        return;
    };
    let entity = [lo, hi];
    if !objects.contains(&entity) {
        if objects.len() == 32 {
            objects.remove(0);
        }
        objects.push(entity);
        if crate::entry::logging_enabled() {
            s.host
                .log(&format!("Custom Radio: game radio object {hi:x}:{lo:x}"));
        }
    }
}
pub fn list() -> Vec<[u64; 2]> {
    OBJECTS
        .lock()
        .unwrap_or_else(|error| error.into_inner())
        .clone()
}
#[allow(dead_code)]
pub fn forget(entity: [u64; 2]) {
    OBJECTS
        .lock()
        .unwrap_or_else(|error| error.into_inner())
        .retain(|other| *other != entity);
}
