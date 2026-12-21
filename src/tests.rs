// SPDX-License-Identifier: GPL-3.0-or-later
use super::*;
use crate::services::HostInfo;
use pengvin_mod::{
    Utf8,
    actions::{ActionId, ActionsExtApi, KeyChord, PadChord},
    audio::AudioApi,
    ext::InputExtApi,
    hooks::{MemoryApi, NativesApi},
    input::{InputApi, Pad, PadVendor},
};
use std::{cell::RefCell, collections::BTreeMap, ffi::CString};

thread_local! { static MEMORY: RefCell<BTreeMap<usize, u8>> = RefCell::default(); }
const BASE: usize = 0x140000000;

#[allow(dead_code)]
pub(crate) fn put(at: usize, bytes: &[u8]) {
    MEMORY.with(|memory| {
        let mut memory = memory.borrow_mut();
        for (index, value) in bytes.iter().copied().enumerate() {
            memory.insert(at + index, value);
        }
    });
}

unsafe extern "C" fn read(address: usize, out: *mut u8, len: usize) -> bool {
    MEMORY.with(|memory| {
        let memory = memory.borrow();
        for index in 0..len {
            let Some(value) = memory.get(&(address + index)) else {
                return false;
            };
            unsafe { *out.add(index) = *value };
        }
        true
    })
}

unsafe extern "C" fn write(at: usize, bytes: *const u8, len: usize) -> bool {
    let slice = unsafe { std::slice::from_raw_parts(bytes, len) };
    put(at, slice);
    true
}

unsafe extern "C" fn log(_: usize, _: u8, _: Utf8) {}
unsafe extern "C" fn toast(_: usize, _: Utf8, _: u32) {}
extern "C" fn readable(_: usize, _: usize) -> bool {
    false
}
unsafe extern "C" fn scan(_: usize, _: usize, _: Utf8) -> usize {
    0
}
unsafe extern "C" fn unknown_call(
    _: usize,
    _: *const u64,
    _: usize,
    _: *mut u64,
    _: *mut u32,
) -> bool {
    false
}
extern "C" fn no_thread() -> usize {
    0
}
extern "C" fn no_tid() -> u32 {
    0
}
extern "C" fn on_script() -> bool {
    false
}
extern "C" fn exists(_: u64) -> bool {
    true
}
unsafe extern "C" fn resolve(name: Utf8) -> u64 {
    if name.len == 0 { 0 } else { 3 }
}
unsafe extern "C" fn invoke(
    _: u64,
    _: *const u64,
    _: usize,
    out: *mut u64,
    cap: usize,
) -> bool {
    if !out.is_null() && cap > 0 {
        unsafe { *out = 20 };
    }
    true
}

extern "C" fn focus(_: usize, active: bool) -> bool {
    active
}
extern "C" fn block_title(_: usize, _: u32) {}
extern "C" fn is_key_down(_: u8) -> bool {
    false
}
unsafe extern "C" fn pad_state(_: u32, _: *mut Pad) -> bool {
    false
}
extern "C" fn pad_vendor(_: u32) -> u8 {
    PadVendor::Generic as u8
}
unsafe extern "C" fn pointer_pos(_: *mut f32, _: *mut f32) -> bool {
    false
}
extern "C" fn set_cursor_visible(_: usize, _: bool) {}
extern "C" fn window_focused() -> bool {
    true
}

unsafe extern "C" fn clip_file(_: usize, _: u32, _: Utf8, _: f32) -> bool {
    false
}
unsafe extern "C" fn clip_pcm(
    _: usize,
    _: u32,
    _: u32,
    _: u16,
    _: *const f32,
    _: usize,
    _: f32,
) -> bool {
    false
}
unsafe extern "C" fn slot_f32(_: usize, _: u32, _: f32) {}
unsafe extern "C" fn slot_void(_: usize, _: u32) {}
unsafe extern "C" fn slot_bool(_: usize, _: u32) -> bool {
    false
}
unsafe extern "C" fn stream_open(_: usize, _: u32, _: u16, _: f32) -> u32 {
    0
}
unsafe extern "C" fn stream_write(_: usize, _: u32, _: *const f32, _: usize) -> usize {
    0
}
unsafe extern "C" fn stream_queued(_: usize, _: u32) -> usize {
    0
}
unsafe extern "C" fn stream_paused(_: usize, _: u32, _: bool) -> bool {
    true
}
unsafe extern "C" fn stream_flush(_: usize, _: u32) -> bool {
    true
}
unsafe extern "C" fn spatial_listener(_: usize, _: f32, _: f32, _: f32, _: f32) {}
unsafe extern "C" fn spatial_play(
    _: usize,
    _: *const f32,
    _: usize,
    _: u32,
    _: u16,
    _: f32,
    _: f32,
    _: f32,
    _: f32,
    _: f32,
    _: f32,
) -> u32 {
    0
}
unsafe extern "C" fn spatial_move(_: usize, _: u32, _: f32, _: f32, _: f32) -> bool {
    false
}
unsafe extern "C" fn spatial_f32(_: usize, _: u32, _: f32) -> bool {
    false
}
unsafe extern "C" fn apu_reg(_: usize, _: pengvin_mod::audio::PcmTapFn, _: usize) -> u64 {
    0
}
unsafe extern "C" fn apu_unreg(_: usize, _: u64) -> bool {
    false
}

extern "C" fn action_is_down(_: usize, _: ActionId) -> bool {
    false
}
unsafe extern "C" fn action_get_binding(
    _: usize,
    _: ActionId,
    _: *mut KeyChord,
    _: *mut PadChord,
) -> bool {
    false
}
unsafe extern "C" fn action_format_binding(
    _: usize,
    _: ActionId,
    _: *mut u8,
    _: usize,
) -> usize {
    0
}

pub(crate) fn registry_services() -> Services {
    Services {
        host: HostInfo {
            base: BASE,
            image_size: 0x0b06d000,
            timestamp: 1794606036,
            ctx: 0,
            log_fn: log,
            toast_fn: toast,
        },
        memory: MemoryApi {
            read,
            write,
            is_readable: readable,
            find_pattern: scan,
            call_win64: unknown_call,
            title_tls_block: no_thread,
            win32_tid: no_tid,
        },
        natives: NativesApi {
            resolve,
            exists,
            invoke,
            on_script_thread: on_script,
            script_thread: no_thread,
        },
        input: InputApi {
            ctx: 0,
            focus,
            block_title,
            is_key_down,
            pad_state,
            pad_vendor,
            pointer_pos,
            set_cursor_visible,
            window_focused,
        },
        input_ext: InputExtApi::unsupported(0),
        audio: AudioApi {
            ctx: 0,
            clip_play_file: clip_file,
            clip_play_pcm: clip_pcm,
            clip_set_volume: slot_f32,
            clip_stop: slot_void,
            clip_is_playing: slot_bool,
            stream_open,
            stream_write,
            stream_queued,
            stream_set_volume: slot_f32,
            stream_set_paused: stream_paused,
            stream_flush,
            stream_close: slot_void,
            spatial_set_listener: spatial_listener,
            spatial_play_at: spatial_play,
            spatial_move_voice: spatial_move,
            spatial_set_volume: spatial_f32,
            spatial_set_filter: spatial_f32,
            spatial_stop_voice: slot_bool,
            spatial_is_playing: slot_bool,
            register_apu_tap: apu_reg,
            unregister_apu_tap: apu_unreg,
        },
        actions_ext: ActionsExtApi {
            ctx: 0,
            is_down: action_is_down,
            get_binding: action_get_binding,
            format_binding: action_format_binding,
        },
        data: CString::new("test-data").unwrap(),
    }
}
