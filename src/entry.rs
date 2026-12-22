// SPDX-License-Identifier: GPL-3.0-or-later
//! Direct PengVIn `pengvin_mod_entry` (ABI v1.4) entry point.

use crate::services::{HostInfo, Services};
use pengvin_mod::{
    ABI_VERSION, HostApi, LogLevel, ModCallbacks, Utf8,
    actions::{ActionDesc, ActionId, KeyChord, PadChord},
    config::ConfigId,
    hooks::Hooks,
    input::Pad,
    overlay::Overlay,
    programs::ProgramsApi,
};
use std::{
    ffi::CString,
    mem::{offset_of, size_of},
    sync::atomic::{AtomicBool, AtomicU32, Ordering},
};

const VK_F2: u8 = 0x71;

static LOGGING_ENABLED: AtomicBool = AtomicBool::new(false);
static OPEN_SETTINGS_ACTION: AtomicU32 = AtomicU32::new(0);

pub fn logging_enabled() -> bool {
    LOGGING_ENABLED.load(Ordering::Relaxed)
}

pub fn set_logging(enabled: bool) {
    LOGGING_ENABLED.store(enabled, Ordering::Relaxed);
}

pub fn settings_action_id() -> ActionId {
    OPEN_SETTINGS_ACTION.load(Ordering::Relaxed)
}

pub(crate) fn parse_ini_logging(text: &str) -> bool {
    let mut enabled = false;
    for (idx, raw) in text.lines().enumerate() {
        let line = if idx == 0 {
            raw.strip_prefix('\u{feff}').unwrap_or(raw)
        } else {
            raw
        }
        .trim();
        if line.is_empty() || line.starts_with(';') || line.starts_with('#') {
            continue;
        }
        let Some((key, value)) = line.split_once('=') else {
            continue;
        };
        if key.trim().eq_ignore_ascii_case("logging") {
            let clean = value.split(" ;").next().unwrap_or("").trim();
            enabled = clean.parse::<i32>().unwrap_or(0) != 0;
        }
    }
    enabled
}

unsafe extern "C" fn on_settings_button(_user: usize, _id: ConfigId) {
    crate::input::request_open_settings();
}

unsafe extern "C" fn on_settings_action(_user: usize, _id: ActionId) {
    crate::input::request_toggle_settings();
}

unsafe extern "C" fn on_tick(_user: usize, frame: u32, dt: f64, ready: bool) {
    crate::tick(frame, dt, ready);
}

unsafe extern "C" fn on_overlay(_user: usize, surface: *const Overlay) {
    if !surface.is_null() {
        crate::draw(unsafe { &*surface });
    }
}

unsafe extern "C" fn on_key(
    _user: usize,
    vk: u8,
    down: bool,
    repeats: u16,
    modifiers: u8,
) -> bool {
    crate::input::key_event(vk, down, repeats, modifiers);
    crate::menu::active()
}

unsafe extern "C" fn on_mouse(
    _user: usize,
    buttons: u8,
    dx: i32,
    dy: i32,
    wheel: i32,
) -> bool {
    crate::menu::mouse_event(buttons, dx, dy, wheel)
}

unsafe extern "C" fn on_gamepad(
    _user: usize,
    slot: u32,
    connected: bool,
    pad: *mut Pad,
) -> u32 {
    if pad.is_null() {
        return 0;
    }
    crate::input::pad_event(slot, connected, unsafe { &mut *pad })
}

unsafe extern "C" fn on_shutdown(_user: usize) {
    crate::shutdown();
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn pengvin_mod_entry(
    host: *const HostApi,
    callbacks: *mut ModCallbacks,
) -> bool {
    if host.is_null() || callbacks.is_null() {
        return false;
    }
    // Validate ABI version and struct sizes via raw pointers before forming
    // references over the full HostApi / ModCallbacks structs.
    let abi_version = unsafe { std::ptr::addr_of!((*host).abi_version).read() };
    let host_size = unsafe { std::ptr::addr_of!((*host).size).read() } as usize;
    let callbacks_size = unsafe { std::ptr::addr_of!((*callbacks).size).read() } as usize;
    let programs_offset = offset_of!(HostApi, programs);
    let min_host_size = (programs_offset + size_of::<ProgramsApi>()).max(size_of::<HostApi>());
    if abi_version != ABI_VERSION
        || host_size < min_host_size
        || callbacks_size < size_of::<ModCallbacks>()
    {
        return false;
    }
    let api = unsafe { &*host };

    let Some(data_dir) = (unsafe { api.data_dir.text(65_536) }) else {
        return false;
    };
    let Ok(data_cstring) = CString::new(data_dir) else {
        return false;
    };

    let initial_logging = std::fs::read_to_string(std::path::Path::new(data_dir).join("radio.ini"))
        .map(|text| parse_ini_logging(&text))
        .unwrap_or(false);
    set_logging(initial_logging);

    if (api.programs.run as usize) != 0 {
        unsafe { crate::youtube_set_host_programs(api.programs.ctx, api.programs.run as usize) };
        if logging_enabled() {
            unsafe {
                (api.log)(
                    api.ctx,
                    LogLevel::Info as u8,
                    Utf8::new("Custom Radio: host program helper connected"),
                );
            }
        }
    }

    // Register a button inside Pause -> Settings -> PengVIn -> Mods -> Custom Radio
    // and a rebindable Hotkeys entry (default F2) to open/close the Settings overlay.
    let _ = unsafe {
        (api.config.register_button)(
            api.config.ctx,
            Utf8::new("open_settings"),
            Utf8::new("Open Custom Radio Settings"),
            Utf8::new("Opens the full Custom Radio settings, sources, queue, and audio screen."),
            Some(on_settings_button),
            0,
        )
    };
    let action_desc = ActionDesc {
        size: size_of::<ActionDesc>() as u32,
        id: Utf8::new("open_settings"),
        label: Utf8::new("Open Settings Menu"),
        description: Utf8::new("Toggle the Custom Radio settings and queue menu."),
        default_key: KeyChord::key(VK_F2),
        consume: true,
        default_pad: PadChord::UNBOUND,
        callback: Some(on_settings_action),
        user: 0,
    };
    let action_id = unsafe { (api.actions.register)(api.actions.ctx, &action_desc) };
    OPEN_SETTINGS_ACTION.store(action_id, Ordering::Relaxed);

    let services = Services {
        host: HostInfo {
            base: api.title_base,
            image_size: api.title_image_size,
            timestamp: api.title_timestamp,
            ctx: api.ctx,
            log_fn: api.log,
            toast_fn: api.toast,
        },
        memory: api.memory,
        natives: api.natives,
        input: api.input,
        input_ext: api.input_ext,
        audio: api.audio,
        actions_ext: api.actions_ext,
        data: data_cstring,
    };
    let hooks = Hooks::new(api.hooks);
    if !crate::initialize(services, &hooks) {
        return false;
    }

    unsafe {
        (*callbacks).user = 0;
        (*callbacks).tick = Some(on_tick);
        (*callbacks).overlay = Some(on_overlay);
        (*callbacks).on_key = Some(on_key);
        (*callbacks).on_mouse = Some(on_mouse);
        (*callbacks).on_gamepad = Some(on_gamepad);
        (*callbacks).shutdown = Some(on_shutdown);
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_logging_flag_from_radio_ini() {
        assert!(!parse_ini_logging(""));
        assert!(!parse_ini_logging("volume=90\nshuffle=1\n"));
        assert!(!parse_ini_logging("logging=0\n"));
        assert!(!parse_ini_logging("; logging=1\n"));
        assert!(parse_ini_logging("\u{feff}logging=1\n"));
        assert!(parse_ini_logging("LOGGING = 1 ; debug\n"));
        assert!(!parse_ini_logging("logging=1\nlogging=0\n"));
    }

    #[test]
    fn services_methods_bind_each_subtables_own_ctx() {
        use std::sync::atomic::AtomicUsize;

        const INPUT_CTX: usize = 0x1111_2222_3333_4444;
        const INPUT_EXT_CTX: usize = 0x5555_6666_7777_8888;
        static SEEN_CURSOR_CTX: AtomicUsize = AtomicUsize::new(0);
        static SEEN_CURSOR_VIS: AtomicBool = AtomicBool::new(false);
        static SEEN_FOCUS_CTX: AtomicUsize = AtomicUsize::new(0);
        static SEEN_BLOCK_CTX: AtomicUsize = AtomicUsize::new(0);
        static SEEN_WANT_CTX: AtomicUsize = AtomicUsize::new(0);

        extern "C" fn record_cursor(ctx: usize, visible: bool) {
            SEEN_CURSOR_CTX.store(ctx, Ordering::Relaxed);
            SEEN_CURSOR_VIS.store(visible, Ordering::Relaxed);
        }
        extern "C" fn record_focus(ctx: usize, active: bool) -> bool {
            SEEN_FOCUS_CTX.store(ctx, Ordering::Relaxed);
            active
        }
        extern "C" fn record_block(ctx: usize, _mask: u32) {
            SEEN_BLOCK_CTX.store(ctx, Ordering::Relaxed);
        }
        unsafe extern "C" fn record_want(ctx: usize, _want: bool) {
            SEEN_WANT_CTX.store(ctx, Ordering::Relaxed);
        }

        let mut s = crate::tests::registry_services();
        s.input.ctx = INPUT_CTX;
        s.input.set_cursor_visible = record_cursor;
        s.input.focus = record_focus;
        s.input.block_title = record_block;
        s.input_ext.ctx = INPUT_EXT_CTX;
        s.input_ext.set_want_text = record_want;

        s.set_cursor_visible(true);
        assert_eq!(SEEN_CURSOR_CTX.load(Ordering::Relaxed), INPUT_CTX);
        assert!(SEEN_CURSOR_VIS.load(Ordering::Relaxed));

        assert!(s.focus(true));
        assert_eq!(SEEN_FOCUS_CTX.load(Ordering::Relaxed), INPUT_CTX);

        s.block_title(1);
        assert_eq!(SEEN_BLOCK_CTX.load(Ordering::Relaxed), INPUT_CTX);

        s.set_want_text(true);
        assert_eq!(SEEN_WANT_CTX.load(Ordering::Relaxed), INPUT_EXT_CTX);
    }
}
