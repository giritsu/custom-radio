// SPDX-License-Identifier: GPL-3.0-or-later
use crate::backend::now;
use crate::services::Services;
use pengvin_mod::input::Pad;
use std::sync::Mutex;

const MENU_KEY: usize = 0x71; // Fallback F2 when host actions API is unavailable.
const MAX_CODEPOINTS: usize = 128;
const MAX_PAD_SLOTS: usize = 4;

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum MenuRequest {
    None,
    Toggle,
    Open,
}

const ZERO_PAD: Pad = Pad {
    buttons: 0,
    left_trigger: 0.0,
    right_trigger: 0.0,
    left_x: 0.0,
    left_y: 0.0,
    right_x: 0.0,
    right_y: 0.0,
};

struct Pending {
    keys: [u8; 256],
    key_taps: [u8; 256],
    pads: [Pad; MAX_PAD_SLOTS],
    pad_taps: [u16; MAX_PAD_SLOTS],
    connected: [bool; MAX_PAD_SLOTS],
    active_slot: usize,
    menu_request: MenuRequest,
}

impl Default for Pending {
    fn default() -> Self {
        Self {
            keys: [0; 256],
            key_taps: [0; 256],
            pads: [ZERO_PAD; MAX_PAD_SLOTS],
            pad_taps: [0; MAX_PAD_SLOTS],
            connected: [false; MAX_PAD_SLOTS],
            active_slot: 0,
            menu_request: MenuRequest::None,
        }
    }
}

static PENDING: Mutex<Pending> = Mutex::new(Pending {
    keys: [0; 256],
    key_taps: [0; 256],
    pads: [ZERO_PAD; MAX_PAD_SLOTS],
    pad_taps: [0; MAX_PAD_SLOTS],
    connected: [false; MAX_PAD_SLOTS],
    active_slot: 0,
    menu_request: MenuRequest::None,
});

/// Exact private adapter packet. `text` borrows UTF-8 for the synchronous call
/// only; the adapter copies it into its own native input frame.
#[repr(C)]
pub struct Packet {
    pub keys: [u8; 256],
    pub pad: u16,
    pub left_trigger: u8,
    pub right_trigger: u8,
    pub now_ms: u64,
    pub text: *const u8,
    pub text_len: usize,
    pub vendor: u8,
}

pub struct Snapshot {
    packet: Packet,
    text: String,
    pub menu_request: MenuRequest,
}

impl Snapshot {
    /// Keeps the owned text alive through the synchronous C++ conversion.
    pub fn packet(&mut self) -> &Packet {
        self.packet.text_len = self.text.len();
        self.packet.text = if self.text.is_empty() {
            std::ptr::null()
        } else {
            self.text.as_ptr()
        };
        &self.packet
    }

    pub fn typed_text(&self) -> &str {
        &self.text
    }

    pub fn key_down(&self, vk: u8) -> bool {
        self.packet.keys[vk as usize] != 0
    }

    pub fn pad_buttons(&self) -> u16 {
        self.packet.pad
    }

    pub fn now_ms(&self) -> u64 {
        self.packet.now_ms
    }
}

pub fn start(services: &Services) {
    services.set_pad_keys(true);
}

pub fn stop(services: &Services) {
    services.set_pad_keys(false);
    *PENDING.lock().unwrap_or_else(|e| e.into_inner()) = Pending::default();
}

pub fn request_toggle_settings() {
    let mut shared = PENDING.lock().unwrap_or_else(|e| e.into_inner());
    shared.menu_request = MenuRequest::Toggle;
}

pub fn request_open_settings() {
    let mut shared = PENDING.lock().unwrap_or_else(|e| e.into_inner());
    shared.menu_request = MenuRequest::Open;
}

/// Produces one host observation per script tick. Held source state is kept
/// across ticks; taps survive a press/release pair between two ticks.
pub fn sample(services: &Services, typing: bool) -> Snapshot {
    let mut shared = PENDING.lock().unwrap_or_else(|e| e.into_inner());
    if !services.window_focused() {
        shared.keys = [0; 256];
        shared.key_taps = [0; 256];
    }
    let mut keys = shared.keys;
    for (key, tap) in keys.iter_mut().zip(shared.key_taps.iter()) {
        *key |= *tap;
    }
    shared.key_taps = [0; 256];
    let menu_request = std::mem::replace(&mut shared.menu_request, MenuRequest::None);

    let mut buttons = 0u16;
    let mut left_trigger = 0.0f32;
    let mut right_trigger = 0.0f32;
    for slot in 0..MAX_PAD_SLOTS {
        if shared.connected[slot] {
            buttons |= map_buttons(shared.pads[slot].buttons) | shared.pad_taps[slot];
            left_trigger = left_trigger.max(shared.pads[slot].left_trigger);
            right_trigger = right_trigger.max(shared.pads[slot].right_trigger);
        } else {
            buttons |= shared.pad_taps[slot];
        }
        shared.pad_taps[slot] = 0;
    }
    let triggers = |value: f32| (value.clamp(0.0, 1.0) * 255.0) as u8;
    let vendor_slot = if shared.connected[shared.active_slot] {
        Some(shared.active_slot)
    } else {
        shared.connected.iter().position(|&c| c)
    };
    let vendor = vendor_slot.map_or(0, |slot| services.pad_vendor(slot as u32));

    // Always drain, including outside editors, so stale text can never leak
    // into the next native text-entry session.
    let mut points = [0u32; MAX_CODEPOINTS];
    let count = services.drain_typed(&mut points);
    let text = if typing {
        points[..count]
            .iter()
            .filter_map(|point| char::from_u32(*point))
            .collect()
    } else {
        String::new()
    };
    Snapshot {
        packet: Packet {
            keys,
            pad: buttons,
            left_trigger: triggers(left_trigger),
            right_trigger: triggers(right_trigger),
            now_ms: now().saturating_div(1_000_000),
            text: std::ptr::null(),
            text_len: 0,
            vendor,
        },
        text,
        menu_request,
    }
}

pub fn key_event(vk: u8, down: bool, repeats: u16, _modifiers: u8) {
    // Pad VK aliases (VK_GAMEPAD_A 0xC3 .. VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT 0xDA)
    // arrive through on_gamepad; keep OEM keys (0xDB '[' and above) intact.
    if (0xc3..=0xda).contains(&vk) {
        return;
    }
    let Some(_life) = crate::services::hook_guard() else {
        return;
    };
    let mut shared = PENDING.lock().unwrap_or_else(|e| e.into_inner());
    let idx = vk as usize;
    shared.keys[idx] = u8::from(down);
    if down && repeats == 0 {
        shared.key_taps[idx] = 1;
        if idx == MENU_KEY && crate::entry::settings_action_id() == 0 {
            shared.menu_request = MenuRequest::Toggle;
        }
    }
}

pub fn pad_event(slot: u32, connected: bool, pad: &mut Pad) -> u32 {
    let Some(_life) = crate::services::hook_guard() else {
        return 0;
    };
    let active = crate::menu::active();
    let idx = (slot as usize).min(MAX_PAD_SLOTS - 1);
    {
        let mut shared = PENDING.lock().unwrap_or_else(|e| e.into_inner());
        if connected {
            if shared.connected[idx] {
                let pressed = pad.buttons & !shared.pads[idx].buttons;
                shared.pad_taps[idx] |= map_buttons(pressed);
            } else {
                shared.pad_taps[idx] = map_buttons(pad.buttons);
            }
            if pad.buttons != 0
                || pad.left_trigger > 0.1
                || pad.right_trigger > 0.1
                || !shared.connected[shared.active_slot]
            {
                shared.active_slot = idx;
            }
            shared.connected[idx] = true;
            shared.pads[idx] = *pad;
        } else {
            shared.connected[idx] = false;
            shared.pads[idx] = ZERO_PAD;
            if shared.active_slot == idx
                && let Some(other) = shared.connected.iter().position(|&c| c)
            {
                shared.active_slot = other;
            }
        }
    }
    if active {
        *pad = Pad::default();
        u32::MAX
    } else {
        0
    }
}

/// PengVIn's native GameInput button flags to the engine's XInput-compatible mask.
fn map_buttons(native: u32) -> u16 {
    let mut result = 0u16;
    for (native_bit, xinput_bit) in [
        (0x0001, 0x0010), // Menu / Start
        (0x0002, 0x0020), // View / Back
        (0x0004, 0x1000), // A
        (0x0008, 0x2000), // B
        (0x0010, 0x4000), // X
        (0x0020, 0x8000), // Y
        (0x0040, 0x0001), // D-pad up
        (0x0080, 0x0002), // D-pad down
        (0x0100, 0x0004), // D-pad left
        (0x0200, 0x0008), // D-pad right
        (0x0400, 0x0100), // LB
        (0x0800, 0x0200), // RB
        (0x1000, 0x0040), // Left thumb
        (0x2000, 0x0080), // Right thumb
    ] {
        if native & native_bit != 0 {
            result |= xinput_bit;
        }
    }
    result
}

#[cfg(test)]
mod tests {
    use super::{PENDING, Packet, Pending, key_event, map_buttons, pad_event};
    use pengvin_mod::input::Pad;
    use std::mem::{offset_of, size_of};

    // Both tests mutate the process-wide PENDING table; keep them from
    // resetting each other's taps when cargo test runs in parallel.
    static TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

    #[test]
    fn controller_bits_preserve_full_xinput_chords() {
        let converted = map_buttons(0x0001 | 0x0002 | 0x0040 | 0x0200);
        assert_eq!(converted, 0x0010 | 0x0020 | 0x0001 | 0x0008);
        assert_eq!(
            map_buttons(0x0400 | 0x0010 | 0x2000),
            0x0100 | 0x4000 | 0x0080
        );
    }

    #[test]
    fn key_event_filters_gamepad_vk_aliases_but_keeps_oem_keys() {
        let _guard = TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        *PENDING.lock().unwrap_or_else(|e| e.into_inner()) = Pending::default();
        // Gamepad alias range 0xC3..=0xDA must be dropped.
        key_event(0xc3, true, 0, 0);
        key_event(0xda, true, 0, 0);
        // OEM keys 0xDB ('['), 0xDC ('\\'), 0xDD (']'), 0xDE ('\'') must pass through.
        key_event(0xdb, true, 0, 0);
        key_event(0xdd, true, 0, 0);
        let shared = PENDING.lock().unwrap_or_else(|e| e.into_inner());
        assert_eq!(shared.keys[0xc3], 0);
        assert_eq!(shared.keys[0xda], 0);
        assert_eq!(shared.keys[0xdb], 1);
        assert_eq!(shared.key_taps[0xdb], 1);
        assert_eq!(shared.keys[0xdd], 1);
        drop(shared);
        *PENDING.lock().unwrap_or_else(|e| e.into_inner()) = Pending::default();
    }

    #[test]
    fn two_connected_controllers_do_not_clobber_each_other_taps() {
        let _guard = TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        *PENDING.lock().unwrap_or_else(|e| e.into_inner()) = Pending::default();
        let mut p0 = Pad::default();
        let mut p1 = Pad::default();
        // Both slots report connected idle first.
        pad_event(0, true, &mut p0);
        pad_event(1, true, &mut p1);
        // Slot 0 presses A (0x0004 -> XInput 0x1000).
        p0.buttons = 0x0004;
        pad_event(0, true, &mut p0);
        // Idle slot 1 reports next: must NOT clear slot 0's pending tap.
        pad_event(1, true, &mut p1);
        let shared = PENDING.lock().unwrap_or_else(|e| e.into_inner());
        assert_eq!(shared.pad_taps[0], 0x1000);
        assert_eq!(shared.active_slot, 0);
        drop(shared);
        *PENDING.lock().unwrap_or_else(|e| e.into_inner()) = Pending::default();
    }

    #[test]
    fn packet_matches_the_private_adapter_layout() {
        assert_eq!(offset_of!(Packet, keys), 0);
        assert_eq!(offset_of!(Packet, pad), 256);
        assert_eq!(offset_of!(Packet, left_trigger), 258);
        assert_eq!(offset_of!(Packet, right_trigger), 259);
        assert_eq!(offset_of!(Packet, now_ms), 264);
        assert_eq!(offset_of!(Packet, text), 272);
        assert_eq!(offset_of!(Packet, text_len), 280);
        assert_eq!(offset_of!(Packet, vendor), 288);
        assert_eq!(size_of::<Packet>(), 296);
    }
}
