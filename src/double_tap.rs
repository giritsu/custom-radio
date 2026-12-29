// SPDX-License-Identifier: GPL-3.0-or-later
//! Double-tap D-pad Right in a vehicle tunes the radio to Custom (#117).
//!
//! Mirrors upstream's safety guards: D-pad Right alone (a combo is someone's binding), two
//! presses within 350 ms, and the tune runs only once the same car has been sat in for two
//! seconds, the radio isn't retuning and that has held for 0.4 s. A call that faults disables
//! the gesture until the game restarts.

use crate::{
    RadioSource, Services,
    backend::{FOCUSED, HUD_BLOCKED, PAUSED, WHEEL},
    input::Snapshot,
};
use std::{
    cell::RefCell,
    sync::atomic::{AtomicBool, AtomicU64, Ordering},
};

const XI_DPAD_RIGHT: u16 = 0x0008;
const DOUBLE_TAP_MS: u64 = 350;
const SEATED_MS: u64 = 2000;
const SAFE_MS: u64 = 400;
const PENDING_LIMIT_MS: u64 = 1500;

#[derive(Clone, Copy)]
struct Input {
    now_ms: u64,
    pad: u16,
    enabled: bool,
    focused: bool,
    paused: bool,
    menu_open: bool,
    wheel: bool,
    on_custom: bool,
    retuning: bool,
    vehicle: Option<(u64, u64)>,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Action {
    None,
    Tune(u64, u64),
}

#[derive(Default)]
struct Machine {
    prev_pad: u16,
    first_tap_ms: Option<u64>,
    pending_since: Option<u64>,
    safe_since: Option<u64>,
    vehicle: (u64, u64),
    seated_since: Option<u64>,
    broken: bool,
}

impl Machine {
    fn pending(&self) -> bool {
        self.pending_since.is_some()
    }

    fn tick(&mut self, input: Input) -> Action {
        let rising = (input.pad & XI_DPAD_RIGHT) != 0 && (self.prev_pad & XI_DPAD_RIGHT) == 0;
        let alone = (input.pad & !XI_DPAD_RIGHT) == 0;
        self.prev_pad = input.pad;

        // Only sitting in the same car builds up seat time.
        match input.vehicle {
            Some(vehicle) => {
                if self.vehicle != vehicle || self.seated_since.is_none() {
                    self.vehicle = vehicle;
                    self.seated_since = Some(input.now_ms);
                }
            }
            None => {
                self.vehicle = (0, 0);
                self.seated_since = None;
            }
        }
        if self.broken {
            return Action::None;
        }

        if rising
            && alone
            && input.enabled
            && input.focused
            && !input.paused
            && !input.menu_open
            && !input.wheel
            && input.vehicle.is_some()
        {
            if self
                .first_tap_ms
                .is_some_and(|first| input.now_ms.saturating_sub(first) <= DOUBLE_TAP_MS)
            {
                self.first_tap_ms = None;
                self.pending_since = Some(input.now_ms);
                self.safe_since = None;
            } else {
                self.first_tap_ms = Some(input.now_ms);
            }
        }
        if self
            .first_tap_ms
            .is_some_and(|first| input.now_ms.saturating_sub(first) > DOUBLE_TAP_MS)
        {
            self.first_tap_ms = None;
        }

        let Some(since) = self.pending_since else {
            return Action::None;
        };
        let elapsed = input.now_ms.saturating_sub(since);
        if input.on_custom {
            self.pending_since = None;
            self.safe_since = None;
            return Action::None;
        }
        // The tick that presses the second tap has not checked IS_RADIO_RETUNING yet: wait
        // for the next tick before counting safe time.
        if since == input.now_ms {
            return Action::None;
        }
        if input.vehicle.is_none() {
            self.safe_since = None;
            if elapsed > PENDING_LIMIT_MS {
                self.pending_since = None;
            }
            return Action::None;
        }
        let seated = self
            .seated_since
            .is_some_and(|s| input.now_ms.saturating_sub(s) >= SEATED_MS);
        let safe = input.focused
            && !input.paused
            && !input.menu_open
            && !input.wheel
            && seated
            && !input.retuning;
        if safe {
            let start = *self.safe_since.get_or_insert(input.now_ms);
            if input.now_ms.saturating_sub(start) >= SAFE_MS {
                let vehicle = self.vehicle;
                self.pending_since = None;
                self.safe_since = None;
                return Action::Tune(vehicle.0, vehicle.1);
            }
        } else {
            self.safe_since = None;
            if elapsed > PENDING_LIMIT_MS {
                self.pending_since = None;
            }
        }
        Action::None
    }
}

static RETUNING_HASH: AtomicU64 = AtomicU64::new(0);
static TUNE_HASH: AtomicU64 = AtomicU64::new(0);
static RESOLVED: AtomicBool = AtomicBool::new(false);
static LOGGED: AtomicBool = AtomicBool::new(false);
thread_local! { static MACHINE: RefCell<Machine> = RefCell::new(Machine::default()); }

fn resolve(s: &Services) -> (u64, u64) {
    if !RESOLVED.swap(true, Ordering::AcqRel) {
        RETUNING_HASH.store(s.native_hash("AUDIO::IS_RADIO_RETUNING"), Ordering::Release);
        TUNE_HASH.store(
            s.native_hash("AUDIO::_CHANGE_ENTITY_RADIO_STATION"),
            Ordering::Release,
        );
    }
    (
        RETUNING_HASH.load(Ordering::Acquire),
        TUNE_HASH.load(Ordering::Acquire),
    )
}

fn log(s: &Services, message: &str) {
    if crate::entry::logging_enabled() {
        s.host.log(message);
    }
}

pub fn reset() {
    RETUNING_HASH.store(0, Ordering::Release);
    TUNE_HASH.store(0, Ordering::Release);
    RESOLVED.store(false, Ordering::Release);
    LOGGED.store(false, Ordering::Release);
    MACHINE.with(|machine| *machine.borrow_mut() = Machine::default());
}

pub fn tick(
    s: &Services,
    snapshot: &Snapshot,
    flags: u32,
    source: Option<&RadioSource>,
    menu_open: bool,
    enabled: bool,
    target_hash: u64,
    target_index: u32,
) {
    // The controller only sets `kind` for world sources heard from outside (car/speaker); while
    // sitting in a radio-equipped car it exposes the car entity with kind 0, even when Custom is
    // not the selected station or the radio is off. `interior` isn't usable here: it is only 1
    // while Custom itself is tuned in.
    let vehicle = source.and_then(|src| {
        (src.valid != 0 && src.kind == 0 && src.no_radio_vehicle == 0 && (src.lo | src.hi) != 0)
            .then_some((src.lo, src.hi))
    });
    let on_target = source.is_some_and(|src| {
        src.selected != 0 && src.powered != 0 && src.station_index == target_index
    });
    let enabled = enabled && target_hash != 0;
    let pending_now = MACHINE.with(|machine| machine.borrow().pending());
    let retuning = if pending_now {
        let (hash, _) = resolve(s);
        if hash == 0 {
            true
        } else {
            match s.native(hash, &[]) {
                Some(result) => (result[0] & 0xff) != 0,
                None => true,
            }
        }
    } else {
        false
    };
    let action = MACHINE.with(|machine| {
        machine.borrow_mut().tick(Input {
            now_ms: snapshot.now_ms(),
            pad: snapshot.pad_buttons(),
            enabled,
            focused: flags & FOCUSED != 0,
            paused: flags & PAUSED != 0,
            menu_open,
            wheel: flags & (WHEEL | HUD_BLOCKED) != 0,
            on_custom: on_target,
            retuning,
            vehicle,
        })
    });
    if let Action::Tune(lo, hi) = action {
        let (_, tune_hash) = resolve(s);
        if tune_hash == 0 {
            MACHINE.with(|machine| machine.borrow_mut().broken = true);
            if !LOGGED.swap(true, Ordering::AcqRel) && crate::entry::logging_enabled() {
                s.host
                    .log("Custom Radio: double-tap Right: the tune native is not available");
            }
            return;
        }
        match s.native(tune_hash, &[lo, hi, target_hash, 1, 0]) {
            Some(result) => {
                if (result[0] & 0xff) != 0 {
                    log(
                        s,
                        "custom-radio: double-tap Right: tune target requested (ok)",
                    );
                } else {
                    log(s, "custom-radio: double-tap Right: the game said no");
                }
            }
            None => {
                MACHINE.with(|machine| machine.borrow_mut().broken = true);
                log(
                    s,
                    "custom-radio: double-tap Right: call failed; double-tap off until the game restarts",
                );
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn base(now_ms: u64) -> Input {
        Input {
            now_ms,
            pad: 0,
            enabled: true,
            focused: true,
            paused: false,
            menu_open: false,
            wheel: false,
            on_custom: false,
            retuning: false,
            vehicle: Some((10, 20)),
        }
    }

    #[test]
    fn double_tap_waits_for_seat_and_safety_window() {
        let mut machine = Machine::default();
        // Sit in the car for two seconds first.
        assert_eq!(machine.tick(base(1000)), Action::None);
        assert_eq!(machine.tick(base(3100)), Action::None);

        // One tap is only the first tap; the second within 350 ms starts the pending tune.
        assert_eq!(
            machine.tick(Input {
                now_ms: 3200,
                pad: XI_DPAD_RIGHT,
                ..base(3200)
            }),
            Action::None
        );
        assert_eq!(machine.tick(base(3250)), Action::None);
        assert_eq!(
            machine.tick(Input {
                now_ms: 3300,
                pad: XI_DPAD_RIGHT,
                ..base(3300)
            }),
            Action::None
        );
        assert!(machine.pending()); // waiting for the next tick to check IS_RADIO_RETUNING

        // Safe conditions hold from the next tick; 0.4 s later the car is tuned.
        assert_eq!(machine.tick(base(3350)), Action::None);
        assert_eq!(machine.tick(base(3740)), Action::None);
        assert_eq!(machine.tick(base(3760)), Action::Tune(10, 20));

        // A combo with another button is not a double-tap.
        assert_eq!(
            machine.tick(Input {
                now_ms: 5000,
                pad: XI_DPAD_RIGHT | 0x1000,
                ..base(5000)
            }),
            Action::None
        );
        assert_eq!(
            machine.tick(Input {
                now_ms: 5100,
                pad: XI_DPAD_RIGHT | 0x1000,
                ..base(5100)
            }),
            Action::None
        );
        assert!(!machine.pending());
    }

    #[test]
    fn retuning_and_already_on_custom_cancel_the_tune() {
        let mut machine = Machine::default();
        assert_eq!(machine.tick(base(1000)), Action::None);
        assert_eq!(machine.tick(base(3100)), Action::None);
        assert_eq!(
            machine.tick(Input {
                now_ms: 3200,
                pad: XI_DPAD_RIGHT,
                ..base(3200)
            }),
            Action::None
        );
        assert_eq!(
            machine.tick(Input {
                now_ms: 3300,
                pad: XI_DPAD_RIGHT,
                ..base(3300)
            }),
            Action::None
        );
        // Retuning keeps resetting the safe window.
        assert_eq!(
            machine.tick(Input {
                now_ms: 3400,
                retuning: true,
                ..base(3400)
            }),
            Action::None
        );
        assert_eq!(
            machine.tick(Input {
                now_ms: 3900,
                retuning: true,
                ..base(3900)
            }),
            Action::None
        );
        // Already on Custom cancels the gesture.
        assert_eq!(
            machine.tick(Input {
                now_ms: 4000,
                on_custom: true,
                ..base(4000)
            }),
            Action::None
        );
        assert!(!machine.pending());

        // Leaving the car drops a pending tune after the 1.5 s window.
        assert_eq!(
            machine.tick(Input {
                now_ms: 4200,
                pad: XI_DPAD_RIGHT,
                ..base(4200)
            }),
            Action::None
        );
        assert_eq!(
            machine.tick(Input {
                now_ms: 4300,
                pad: XI_DPAD_RIGHT,
                ..base(4300)
            }),
            Action::None
        );
        assert_eq!(
            machine.tick(Input {
                now_ms: 4400,
                vehicle: None,
                ..base(4400)
            }),
            Action::None
        );
        assert_eq!(
            machine.tick(Input {
                now_ms: 6000,
                vehicle: None,
                ..base(6000)
            }),
            Action::None
        );
        assert!(!machine.pending());
    }
}
