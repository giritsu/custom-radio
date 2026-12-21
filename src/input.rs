// SPDX-License-Identifier: GPL-3.0-or-later
use crate::backend::now;
use crate::services::{LIFETIME, Services};
use pengvin_mod::input::Pad;
use std::sync::Mutex;

const MENU_KEY: usize = 0x71; // Fallback F2 when host actions API is unavailable.
const MAX_CODEPOINTS: usize = 128;

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum MenuRequest {
    None,
    Toggle,
    Open,
}

struct Pending {
    keys: [u8; 256],
    key_taps: [u8; 256],
    pad: Pad,
    pad_taps: u16,
    slot: u32,
    connected: bool,
    menu_request: MenuRequest,
}

impl Default for Pending {
    fn default() -> Self {
        Self {
            keys: [0; 256],
            key_taps: [0; 256],
            pad: Pad::default(),
            pad_taps: 0,
            slot: 0,
            connected: false,
            menu_request: MenuRequest::None,
        }
    }
}

static PENDING: Mutex<Pending> = Mutex::new(Pending {
    keys: [0; 256],
    key_taps: [0; 256],
    pad: Pad {
        buttons: 0,
        left_trigger: 0.0,
        right_trigger: 0.0,
        left_x: 0.0,
        left_y: 0.0,
        right_x: 0.0,
        right_y: 0.0,
    },
    pad_taps: 0,
    slot: 0,
    connected: false,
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

    let buttons = map_buttons(shared.pad.buttons) | shared.pad_taps;
    shared.pad_taps = 0;
    let triggers = |value: f32| (value.clamp(0.0, 1.0) * 255.0) as u8;
    let vendor = if shared.connected {
        services.pad_vendor(shared.slot)
    } else {
        0
    };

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
            left_trigger: triggers(shared.pad.left_trigger),
            right_trigger: triggers(shared.pad.right_trigger),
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
    // Pad VK aliases arrive through on_gamepad; do not duplicate them as keys.
    if vk >= 0xc3 {
        return;
    }
    let Ok(_life) = LIFETIME.try_read() else {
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
    let Ok(_life) = LIFETIME.try_read() else {
        return 0;
    };
    let active = crate::menu::active();
    {
        let mut shared = PENDING.lock().unwrap_or_else(|e| e.into_inner());
        if connected {
            if shared.connected && shared.slot == slot {
                let pressed = pad.buttons & !shared.pad.buttons;
                shared.pad_taps |= map_buttons(pressed);
            } else {
                shared.pad_taps = 0;
                shared.slot = slot;
            }
            shared.connected = true;
            shared.pad = *pad;
        } else if shared.slot == slot || !shared.connected {
            shared.connected = false;
            shared.pad = Pad::default();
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
    use super::{Packet, map_buttons};
    use std::mem::{offset_of, size_of};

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
