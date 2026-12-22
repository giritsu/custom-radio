// SPDX-License-Identifier: GPL-3.0-or-later
//! Direct PengVIn ABI v1.4 host services table.
//!
//! Every method passes the exact sub-table's own `ctx`, eliminating cross-table
//! context mismatches by construction.

use pengvin_mod::{
    LogLevel, Utf8,
    actions::{ActionId, ActionsExtApi},
    audio::AudioApi,
    ext::InputExtApi,
    hooks::{MemoryApi, NativesApi},
    input::InputApi,
};
use std::{
    ffi::CString,
    sync::{
        OnceLock, RwLockReadGuard,
        atomic::{AtomicBool, Ordering},
    },
};

#[derive(Clone, Copy)]
pub struct HostInfo {
    pub base: usize,
    pub image_size: u32,
    pub timestamp: u32,
    pub ctx: usize,
    pub log_fn: unsafe extern "C" fn(ctx: usize, level: u8, msg: Utf8),
    pub toast_fn: unsafe extern "C" fn(ctx: usize, msg: Utf8, duration_ms: u32),
}

impl HostInfo {
    pub fn log(&self, message: &str) {
        if !crate::entry::logging_enabled() {
            return;
        }
        unsafe { (self.log_fn)(self.ctx, LogLevel::Info as u8, Utf8::new(message)) };
    }

    pub fn log_error(&self, message: &str) {
        unsafe { (self.log_fn)(self.ctx, LogLevel::Error as u8, Utf8::new(message)) };
    }

    #[allow(dead_code)]
    pub fn toast(&self, message: &str, duration_ms: u32) {
        unsafe { (self.toast_fn)(self.ctx, Utf8::new(message), duration_ms) };
    }
}

pub struct Services {
    pub host: HostInfo,
    pub memory: MemoryApi,
    pub natives: NativesApi,
    pub input: InputApi,
    pub input_ext: InputExtApi,
    pub audio: AudioApi,
    pub actions_ext: ActionsExtApi,
    pub data: CString,
}

// SAFETY: PengVIn pins all HostApi tables and sub-table contexts until after shutdown returns;
// guarded reads/streams are thread-safe, and script natives are only invoked on the script thread.
unsafe impl Send for Services {}
unsafe impl Sync for Services {}

impl Services {
    pub fn read(&self, address: usize, out: &mut [u8]) -> bool {
        unsafe { (self.memory.read)(address, out.as_mut_ptr(), out.len()) }
    }

    pub fn matches(&self, rva: usize, expected: &[u8]) -> bool {
        if rva
            .checked_add(expected.len())
            .is_none_or(|end| end > self.host.image_size as usize)
        {
            return false;
        }
        let mut actual = vec![0; expected.len()];
        self.read(self.host.base + rva, &mut actual) && actual == expected
    }

    pub fn call(&self, rva: usize, args: &[u64]) -> Option<u64> {
        let mut result = 0;
        let mut signal = 0;
        unsafe {
            (self.memory.call_win64)(
                self.host.base + rva,
                args.as_ptr(),
                args.len(),
                &mut result,
                &mut signal,
            )
        }
        .then_some(result)
    }

    pub fn native(&self, hash: u64, args: &[u64]) -> Option<[u64; 4]> {
        let mut results = [0u64; 4];
        unsafe {
            (self.natives.invoke)(hash, args.as_ptr(), args.len(), results.as_mut_ptr(), 4)
        }
        .then_some(results)
    }

    pub fn ptr(&self, address: usize) -> Option<usize> {
        let mut bytes = [0; 8];
        self.read(address, &mut bytes).then_some(())?;
        Some(u64::from_le_bytes(bytes) as usize)
    }

    pub fn u64(&self, address: usize) -> Option<u64> {
        self.ptr(address).map(|v| v as u64)
    }

    pub fn u32(&self, address: usize) -> Option<u32> {
        let mut bytes = [0; 4];
        self.read(address, &mut bytes).then_some(())?;
        Some(u32::from_le_bytes(bytes))
    }

    pub fn u16(&self, address: usize) -> Option<u16> {
        let mut bytes = [0; 2];
        self.read(address, &mut bytes).then_some(())?;
        Some(u16::from_le_bytes(bytes))
    }

    pub fn u8(&self, address: usize) -> Option<u8> {
        let mut bytes = [0];
        self.read(address, &mut bytes).then_some(bytes[0])
    }

    pub fn bytes(&self, address: usize, bytes: &mut [u8]) -> Option<()> {
        self.read(address, bytes).then_some(())
    }

    #[allow(dead_code)]
    pub fn write(&self, address: usize, bytes: &[u8]) -> Option<()> {
        unsafe { (self.memory.write)(address, bytes.as_ptr(), bytes.len()) }.then_some(())
    }

    pub fn native_hash(&self, name: &str) -> u64 {
        unsafe { (self.natives.resolve)(Utf8::new(name)) }
    }

    pub fn script_thread(&self) -> usize {
        (self.natives.script_thread)()
    }

    // --- Input (each call binds its own exact table ctx) -------------------

    pub fn window_focused(&self) -> bool {
        (self.input.window_focused)()
    }

    pub fn block_title(&self, mask: u32) {
        (self.input.block_title)(self.input.ctx, mask);
    }

    pub fn focus(&self, active: bool) -> bool {
        (self.input.focus)(self.input.ctx, active)
    }

    pub fn set_cursor_visible(&self, visible: bool) {
        (self.input.set_cursor_visible)(self.input.ctx, visible);
    }

    pub fn pointer_pos(&self) -> Option<(f32, f32)> {
        let mut x = 0.0_f32;
        let mut y = 0.0_f32;
        unsafe { (self.input.pointer_pos)(&mut x, &mut y) }.then_some((x, y))
    }

    pub fn pad_vendor(&self, slot: u32) -> u8 {
        (self.input.pad_vendor)(slot)
    }

    pub fn set_want_text(&self, want: bool) {
        unsafe { (self.input_ext.set_want_text)(self.input_ext.ctx, want) };
    }

    pub fn drain_typed(&self, out: &mut [u32]) -> usize {
        unsafe { (self.input_ext.drain_typed)(self.input_ext.ctx, out.as_mut_ptr(), out.len()) }
            .min(out.len())
    }

    pub fn set_pad_keys(&self, enabled: bool) {
        unsafe { (self.input_ext.set_pad_keys)(self.input_ext.ctx, enabled) };
    }

    // --- Actions -----------------------------------------------------------

    pub fn format_action_binding(&self, id: ActionId) -> Option<String> {
        if id == 0 {
            return None;
        }
        let mut buf = [0u8; 64];
        let len = unsafe {
            (self.actions_ext.format_binding)(self.actions_ext.ctx, id, buf.as_mut_ptr(), buf.len())
        };
        if len == 0 {
            return None;
        }
        let clamped = len.min(buf.len());
        std::str::from_utf8(&buf[..clamped])
            .ok()
            .filter(|s| !s.is_empty())
            .map(str::to_owned)
    }

    // --- Audio streams -----------------------------------------------------

    pub fn stream_open(&self, rate: u32, channels: u16, gain: f32) -> Option<u32> {
        let handle = unsafe { (self.audio.stream_open)(self.audio.ctx, rate, channels, gain) };
        (handle != 0).then_some(handle)
    }

    pub fn stream_write(&self, handle: u32, samples: &[f32]) -> usize {
        unsafe {
            (self.audio.stream_write)(self.audio.ctx, handle, samples.as_ptr(), samples.len())
        }
    }

    pub fn stream_queued(&self, handle: u32) -> usize {
        unsafe { (self.audio.stream_queued)(self.audio.ctx, handle) }
    }

    pub fn stream_volume(&self, handle: u32, gain: f32) {
        unsafe { (self.audio.stream_set_volume)(self.audio.ctx, handle, gain) };
    }

    pub fn stream_flush(&self, handle: u32) -> bool {
        unsafe { (self.audio.stream_flush)(self.audio.ctx, handle) }
    }

    pub fn stream_close(&self, handle: u32) {
        unsafe { (self.audio.stream_close)(self.audio.ctx, handle) };
    }

    // --- Title state queries -----------------------------------------------

    pub fn radio_volume(&self) -> Option<f32> {
        let radio = self.u32(self.host.base + 0x9f15e98)?;
        let master = self.u32(self.host.base + 0x9f15eac)?;
        (radio <= 10 && master <= 10).then_some(radio as f32 * 0.01 * master as f32)
    }

    pub fn paused(&self) -> Option<bool> {
        let manager = self.ptr(self.host.base + 0x999abd8)?;
        let table = self.ptr(manager + 0x20)?;
        let count = self.u16(manager + 0x28)? as usize;
        if count == 0 || count > 1024 {
            return None;
        }
        let mut paused = false;
        for key in [0x8646b488, 0x01c46ad2] {
            let (mut first, mut end) = (0, count);
            while first < end {
                let mid = first + (end - first) / 2;
                if self.u32(table + mid * 16)? < key {
                    first = mid + 1
                } else {
                    end = mid
                }
            }
            if first == count || self.u32(table + first * 16)? != key {
                continue;
            }
            let app = self.ptr(table + first * 16 + 8)?;
            let vtable = self.ptr(app)?;
            if self.ptr(vtable + 0x28)? != self.host.base + 0x4df8430 {
                return None;
            }
            paused |= self.u8(app + 0x3a)? >= 2;
        }
        if self.ptr(manager + 0x20)? != table || self.u16(manager + 0x28)? as usize != count {
            return None;
        }
        Some(paused)
    }
}

static CACHE: OnceLock<Services> = OnceLock::new();
#[allow(non_snake_case)]
pub mod SERVICES {
    use super::{CACHE, Services};
    pub fn get() -> Option<&'static Services> {
        CACHE.get()
    }
}
pub static LIFETIME: std::sync::RwLock<()> = std::sync::RwLock::new(());
static SHUTDOWN: AtomicBool = AtomicBool::new(false);

pub fn mark_shutdown() {
    SHUTDOWN.store(true, Ordering::Release);
}

/// Acquires a non-blocking read guard on `LIFETIME` only if the mod is still live.
/// Hooks use this so they can never observe torn-down state during or after `shutdown()`.
pub fn hook_guard() -> Option<RwLockReadGuard<'static, ()>> {
    if SHUTDOWN.load(Ordering::Acquire) {
        return None;
    }
    let guard = LIFETIME.try_read().ok()?;
    if SHUTDOWN.load(Ordering::Acquire) {
        return None;
    }
    Some(guard)
}

pub fn set(services: Services) {
    SHUTDOWN.store(false, Ordering::Release);
    let _ = CACHE.set(services);
}
pub fn get() -> Option<&'static Services> {
    if SHUTDOWN.load(Ordering::Acquire) {
        return None;
    }
    CACHE.get()
}
