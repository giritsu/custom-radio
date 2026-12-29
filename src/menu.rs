// SPDX-License-Identifier: GPL-3.0-or-later
// The settings model lives in the native runtime; the Queue tab snapshots the
// engine's active track list. This module owns the FFI snapshots, mouse/queue
// interaction, host capture state, and the PengVIn 2D overlay renderer.
use crate::{
    LIFETIME, Services,
    backend::{
        self, CMD_NEXT, CMD_PREVIOUS, CMD_TOGGLE, Info, MenuHeader, MenuRow, PlaybackInfo,
        TRACKS_LOADING, TRACKS_MEDIA_APP, TRACKS_STREAM, TrackListHeader, TrackRow,
    },
    input::Snapshot,
};
use pengvin_mod::{
    input::{BLOCK_ALL_PAD, BLOCK_KEYBOARD, BLOCK_MOUSE},
    overlay::{Overlay, Utf8},
};
use std::sync::{
    Arc, Mutex,
    atomic::{AtomicBool, AtomicUsize, Ordering},
};

const MAX_ROWS: usize = 512;
const MAX_TRACKS: usize = 4096;
const ROW_CHILD: u32 = 4;
const ROW_FOCUS: u32 = 8;
const ROW_RECORDING: u32 = 16;
const KIND_TOGGLE: u32 = 0;
const KIND_SLIDER: u32 = 1;
const KIND_ACTION: u32 = 2;
const KIND_CHOICE: u32 = 3;

const QUEUE_TAB: i32 = 7;
const TABS: [&str; 8] = [
    "Playback",
    "Sources",
    "Stations",
    "World",
    "Appearance",
    "Controls",
    "Advanced",
    "Queue",
];

// Theme palette aligned with native menu_theme.hpp, enhanced with subtle depth.
const BACKDROP: u32 = 0x130e1ad9;
const PANEL_TOP: u32 = 0x452c52f5;
const PANEL_BOTTOM: u32 = 0x2b1a36f5;
const PANEL_BORDER: u32 = 0x865d9666;
const PANEL_CARD: u32 = 0x352041c8;
const PANEL_ALT: u32 = 0x52355cb8;
const PANEL_HOVER: u32 = 0x674575d8;
const ACCENT: u32 = 0xfd8ab4ff;
const ACCENT_SOFT: u32 = 0xfd8ab438;
const INK: u32 = 0xf9f9f9ff;
const BODY: u32 = 0xebe6efff;
const MUTED: u32 = 0xc4afc7ff;
const FOCUS_INK: u32 = 0x1f1728ff;
const TRACK: u32 = 0x63486dff;
const SWITCH_OFF: u32 = 0x4c3556ff;

const TEXT_SAMPLE: &str = "The quick brown fox jumps over the lazy dog";
const TEXT_SAMPLE_EM: f32 = 20.764;
const MAX_TEXT_SCALE: f32 = 16.0;

// XInput bits from src/input.rs::map_buttons.
const XI_DPAD_UP: u16 = 0x0001;
const XI_DPAD_DOWN: u16 = 0x0002;
const XI_LEFT_SHOULDER: u16 = 0x0100;
const XI_RIGHT_SHOULDER: u16 = 0x0200;
const XI_A: u16 = 0x1000;
const XI_B: u16 = 0x2000;

const VK_BACK: u8 = 0x08;
const VK_TAB: u8 = 0x09;
const VK_RETURN: u8 = 0x0D;
const VK_SHIFT: u8 = 0x10;
const VK_ESCAPE: u8 = 0x1B;
const VK_PRIOR: u8 = 0x21;
const VK_NEXT: u8 = 0x22;
const VK_UP: u8 = 0x26;
const VK_DOWN: u8 = 0x28;
const VK_OEM_2: u8 = 0xBF; // '/'

#[derive(Clone, Copy, Default)]
struct HitRect {
    x: f32,
    y: f32,
    w: f32,
    h: f32,
}

impl HitRect {
    fn contains(self, px: f32, py: f32) -> bool {
        self.w > 0.0
            && self.h > 0.0
            && px >= self.x
            && px <= self.x + self.w
            && py >= self.y
            && py <= self.y + self.h
    }
}

#[derive(Clone, Copy)]
struct RowHit {
    rect: HitRect,
    slider: Option<HitRect>,
    view_index: usize,
    pane_index: u32,
    kind: u32,
    current: u32,
    maximum: u32,
    step: u32,
    token: u32,
    enabled: bool,
}

#[derive(Clone, Copy)]
struct QueueHit {
    rect: HitRect,
    filtered_index: usize,
    track_index: i32,
}

#[derive(Default)]
struct HitMap {
    close_btn: HitRect,
    back_btn: HitRect,
    prev_btn: HitRect,
    play_btn: HitRect,
    next_btn: HitRect,
    seek_bar: HitRect,
    tabs: [HitRect; 8],
    rows: Vec<RowHit>,
    queue_search: HitRect,
    queue_clear: HitRect,
    queue_rows: Vec<QueueHit>,
    has_child: bool,
    back_token: u32,
}

#[derive(Clone, Copy)]
enum MouseAction {
    LeftDown(f32, f32),
    LeftDrag(f32, f32),
    LeftUp,
    RightClick,
    Wheel(i32),
}

#[derive(Default)]
struct MouseState {
    x: f32,
    y: f32,
    has_pos: bool,
    prev_buttons: u8,
    pending: Vec<MouseAction>,
}

#[derive(Clone, Copy)]
struct ActiveSliderDrag {
    pane_index: u32,
    maximum: u32,
    step: u32,
    token: u32,
    bar: HitRect,
    last_value: i32,
}

struct UiState {
    queue_open: bool,
    queue_typing: bool,
    queue_query: String,
    queue_selected: usize,
    last_queue_selected: usize,
    queue_scroll: usize,
    settings_scroll: usize,
    last_settings_tab: i32,
    last_settings_focus: usize,
    prev_keys: [bool; 256],
    prev_pad: u16,
    slider_drag: Option<ActiveSliderDrag>,
    seek_dragging: bool,
    seek_target_s: Option<f64>,
    close_hint: String,
}

struct View {
    header: MenuHeader,
    rows: Vec<MenuRow>,
    info: Info,
    playback: PlaybackInfo,
    hud_allowed: bool,
    tracks_header: TrackListHeader,
    tracks: Vec<TrackRow>,
    filtered_tracks: Vec<usize>,
    queue_open: bool,
    queue_typing: bool,
    queue_query: String,
    queue_selected: usize,
    queue_scroll: usize,
    settings_scroll: usize,
    close_hint: String,
}

impl View {
    fn empty() -> Self {
        Self {
            header: MenuHeader::default(),
            rows: Vec::new(),
            info: Info::default(),
            playback: PlaybackInfo::default(),
            hud_allowed: true,
            tracks_header: TrackListHeader::default(),
            tracks: Vec::new(),
            filtered_tracks: Vec::new(),
            queue_open: false,
            queue_typing: false,
            queue_query: String::new(),
            queue_selected: 0,
            queue_scroll: 0,
            settings_scroll: 0,
            close_hint: "F2  Close".to_owned(),
        }
    }
}

#[derive(Default)]
struct Capture {
    active: bool,
    typing: bool,
}

// Double-buffered immutable snapshot: update() prepares a recycled View off-lock
// (including all FFI calls) and swaps the Arc in nanoseconds, so draw() and
// draw_hud() never contend with FFI and never drop a frame.
static VIEW: Mutex<Option<Arc<View>>> = Mutex::new(None);
static VIEW_POOL: Mutex<Vec<View>> = Mutex::new(Vec::new());

fn snapshot_view() -> Option<Arc<View>> {
    VIEW.lock().unwrap_or_else(|e| e.into_inner()).clone()
}

fn take_scratch_view() -> View {
    VIEW_POOL
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .pop()
        .unwrap_or_else(View::empty)
}

fn recycle_view(arc: Arc<View>) {
    if let Ok(view) = Arc::try_unwrap(arc) {
        let mut pool = VIEW_POOL.lock().unwrap_or_else(|e| e.into_inner());
        if pool.len() < 2 {
            pool.push(view);
        }
    }
}
static UI: Mutex<UiState> = Mutex::new(UiState {
    queue_open: false,
    queue_typing: false,
    queue_query: String::new(),
    queue_selected: 0,
    last_queue_selected: 0,
    queue_scroll: 0,
    settings_scroll: 0,
    last_settings_tab: -1,
    last_settings_focus: usize::MAX,
    prev_keys: [false; 256],
    prev_pad: 0,
    slider_drag: None,
    seek_dragging: false,
    seek_target_s: None,
    close_hint: String::new(),
});
static QUEUE_VISIBLE_ROWS: AtomicUsize = AtomicUsize::new(9);
static MOUSE: Mutex<MouseState> = Mutex::new(MouseState {
    x: 0.0,
    y: 0.0,
    has_pos: false,
    prev_buttons: 0,
    pending: Vec::new(),
});
static HITMAP: Mutex<HitMap> = Mutex::new(HitMap {
    close_btn: HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    },
    back_btn: HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    },
    prev_btn: HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    },
    play_btn: HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    },
    next_btn: HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    },
    seek_bar: HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    },
    tabs: [HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    }; 8],
    rows: Vec::new(),
    queue_search: HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    },
    queue_clear: HitRect {
        x: 0.0,
        y: 0.0,
        w: 0.0,
        h: 0.0,
    },
    queue_rows: Vec::new(),
    has_child: false,
    back_token: 0,
});
static CAPTURE: Mutex<Capture> = Mutex::new(Capture {
    active: false,
    typing: false,
});
static ACTIVE: AtomicBool = AtomicBool::new(false);

pub fn active() -> bool {
    ACTIVE.load(Ordering::Acquire)
}

pub fn wants_text(native_typing: bool) -> bool {
    if native_typing {
        return true;
    }
    let ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    ui.queue_open && ui.queue_typing
}

/// Called from PengVIn's `on_mouse` callback. Queues button/wheel events for the
/// script tick thread and consumes mouse input while the settings screen is open.
pub fn mouse_event(buttons: u8, dx: i32, dy: i32, wheel: i32) -> bool {
    if !active() {
        let mut mouse = MOUSE.lock().unwrap_or_else(|e| e.into_inner());
        mouse.prev_buttons = buttons;
        mouse.pending.clear();
        return false;
    }
    let pos = crate::services::get().and_then(Services::pointer_pos);
    let mut mouse = MOUSE.lock().unwrap_or_else(|e| e.into_inner());
    if let Some((px, py)) = pos {
        mouse.x = px;
        mouse.y = py;
        mouse.has_pos = true;
    } else if mouse.has_pos {
        mouse.x += dx as f32;
        mouse.y += dy as f32;
    }
    let left_now = buttons & 1 != 0;
    let left_prev = mouse.prev_buttons & 1 != 0;
    let right_now = buttons & 2 != 0;
    let right_prev = mouse.prev_buttons & 2 != 0;
    mouse.prev_buttons = buttons;

    let (mx, my) = (mouse.x, mouse.y);
    if !left_now && left_prev {
        // Never drop a LeftUp even when the drag queue is full, or drags stay stuck.
        if mouse.pending.len() >= 64
            && matches!(mouse.pending.last(), Some(MouseAction::LeftDrag(_, _)))
        {
            mouse.pending.pop();
        }
        mouse.pending.push(MouseAction::LeftUp);
    } else if left_now && !left_prev && mouse.has_pos {
        if mouse.pending.len() < 64 {
            mouse.pending.push(MouseAction::LeftDown(mx, my));
        }
    } else if left_now && left_prev && mouse.has_pos {
        // Coalesce consecutive drags to the latest cursor position.
        if let Some(MouseAction::LeftDrag(lx, ly)) = mouse.pending.last_mut() {
            *lx = mx;
            *ly = my;
        } else if mouse.pending.len() < 64 {
            mouse.pending.push(MouseAction::LeftDrag(mx, my));
        }
    }
    if right_now && !right_prev && mouse.pending.len() < 64 {
        mouse.pending.push(MouseAction::RightClick);
    }
    if wheel != 0 {
        if let Some(MouseAction::Wheel(acc)) = mouse.pending.last_mut() {
            *acc = acc.saturating_add(wheel);
        } else if mouse.pending.len() < 64 {
            mouse.pending.push(MouseAction::Wheel(wheel));
        }
    }
    true
}

fn slider_value_from_x(bar: HitRect, px: f32, maximum: u32, step: u32) -> i32 {
    if bar.w <= 0.0 || maximum == 0 {
        return 0;
    }
    let frac = ((px - bar.x) / bar.w).clamp(0.0, 1.0);
    let raw = (frac * maximum as f32).round() as i32;
    let s = step.max(1) as i32;
    let snapped = ((raw + s / 2) / s) * s;
    snapped.clamp(0, maximum as i32)
}

fn filter_tracks(tracks: &[TrackRow], query: &str) -> Vec<usize> {
    let trimmed = query.trim();
    if trimmed.is_empty() {
        return (0..tracks.len()).collect();
    }
    let needle = trimmed.to_ascii_lowercase();
    tracks
        .iter()
        .enumerate()
        .filter(|(_, row)| {
            bounded(&row.title).to_ascii_lowercase().contains(&needle)
                || bounded(&row.artist).to_ascii_lowercase().contains(&needle)
        })
        .map(|(i, _)| i)
        .collect()
}

/// Processes queued mouse clicks/drags/scrolls and Queue-tab keyboard/gamepad
/// input on the script tick thread. Returns `true` when C++ `backend::input`
/// should be skipped for this tick (e.g. while browsing the Queue tab).
pub fn pre_input(
    runtime: usize,
    services: &Services,
    before: MenuHeader,
    snapshot: &mut Snapshot,
) -> bool {
    if !before.active {
        let mut ui = UI.lock().unwrap_or_else(|e| e.into_inner());
        ui.queue_open = false;
        ui.queue_typing = false;
        ui.slider_drag = None;
        ui.seek_dragging = false;
        ui.seek_target_s = None;
        ui.prev_keys = [false; 256];
        ui.prev_pad = 0;
        let mut mouse = MOUSE.lock().unwrap_or_else(|e| e.into_inner());
        mouse.pending.clear();
        return false;
    }

    // Refresh live close hotkey label from PengVIn actions API.
    let hint = services
        .format_action_binding(crate::entry::settings_action_id())
        .map(|k| format!("{k}  Close"))
        .unwrap_or_else(|| "F2  Close".to_owned());

    // 1. Apply queued mouse actions against latest HitMap.
    let actions: Vec<MouseAction> = {
        let mut mouse = MOUSE.lock().unwrap_or_else(|e| e.into_inner());
        std::mem::take(&mut mouse.pending)
    };
    let playback = backend::playback(runtime);

    if !actions.is_empty() {
        let hit = HITMAP.lock().unwrap_or_else(|e| e.into_inner());
        let mut ui = UI.lock().unwrap_or_else(|e| e.into_inner());
        ui.close_hint = hint.clone();
        let (tracks_station, total_rows, total_filtered) =
            snapshot_view().map_or((-1, 0, 0), |v| {
                (
                    v.tracks_header.station,
                    v.rows.len(),
                    v.filtered_tracks.len(),
                )
            });

        for action in actions {
            match action {
                MouseAction::LeftUp => {
                    ui.slider_drag = None;
                    ui.seek_dragging = false;
                    ui.seek_target_s = None;
                }
                MouseAction::RightClick => {
                    if ui.queue_open {
                        if ui.queue_typing {
                            ui.queue_typing = false;
                        } else {
                            backend::menu_open(runtime, false);
                        }
                    } else if hit.has_child {
                        backend::menu_action(runtime, 0, 0, hit.back_token, 7);
                    } else {
                        backend::menu_open(runtime, false);
                    }
                }
                MouseAction::Wheel(delta) => {
                    let step: isize = if delta > 0 { -2 } else { 2 };
                    if ui.queue_open {
                        let visible = QUEUE_VISIBLE_ROWS.load(Ordering::Relaxed).max(1);
                        let max_scroll = total_filtered.saturating_sub(visible);
                        ui.queue_scroll = (ui.queue_scroll as isize + step)
                            .clamp(0, max_scroll as isize)
                            as usize;
                    } else {
                        let max_scroll = total_rows.saturating_sub(1);
                        ui.settings_scroll = (ui.settings_scroll as isize + step)
                            .clamp(0, max_scroll as isize)
                            as usize;
                    }
                }
                MouseAction::LeftDrag(px, py) => {
                    if let Some(ref mut drag) = ui.slider_drag {
                        let val = slider_value_from_x(drag.bar, px, drag.maximum, drag.step);
                        if val != drag.last_value {
                            drag.last_value = val;
                            backend::menu_action(runtime, drag.pane_index, val, drag.token, 0);
                        }
                    } else if ui.seek_dragging
                        && playback.duration > 0.0
                        && hit.seek_bar.w > 0.0
                        && (py - hit.seek_bar.y).abs() < 48.0
                    {
                        let frac = ((px - hit.seek_bar.x) / hit.seek_bar.w).clamp(0.0, 1.0) as f64;
                        let target_s = frac * playback.duration;
                        let base_s = ui.seek_target_s.unwrap_or(playback.position);
                        let delta_ms = ((target_s - base_s) * 1000.0) as i32;
                        if delta_ms.abs() >= 350 {
                            backend::seek(runtime, delta_ms);
                            ui.seek_target_s = Some(target_s);
                        }
                    }
                }
                MouseAction::LeftDown(px, py) => {
                    ui.slider_drag = None;
                    ui.seek_dragging = false;
                    ui.seek_target_s = None;

                    if hit.close_btn.contains(px, py) {
                        backend::menu_open(runtime, false);
                        continue;
                    }
                    if hit.back_btn.contains(px, py) && hit.has_child && !ui.queue_open {
                        backend::menu_action(runtime, 0, 0, hit.back_token, 7);
                        continue;
                    }
                    if hit.prev_btn.contains(px, py) {
                        backend::command(runtime, CMD_PREVIOUS);
                        continue;
                    }
                    if hit.play_btn.contains(px, py) {
                        backend::command(runtime, CMD_TOGGLE);
                        continue;
                    }
                    if hit.next_btn.contains(px, py) {
                        backend::command(runtime, CMD_NEXT);
                        continue;
                    }
                    if hit.seek_bar.contains(px, py) && playback.duration > 0.0 {
                        let frac = ((px - hit.seek_bar.x) / hit.seek_bar.w).clamp(0.0, 1.0) as f64;
                        let target_s = frac * playback.duration;
                        let delta_ms = ((target_s - playback.position) * 1000.0) as i32;
                        if delta_ms != 0 {
                            backend::seek(runtime, delta_ms);
                        }
                        ui.seek_dragging = true;
                        ui.seek_target_s = Some(target_s);
                        continue;
                    }
                    if let Some((tab_idx, _)) = hit
                        .tabs
                        .iter()
                        .enumerate()
                        .find(|(_, r)| r.contains(px, py))
                    {
                        if tab_idx as i32 == QUEUE_TAB {
                            ui.queue_open = true;
                            ui.queue_typing = false;
                        } else {
                            ui.queue_open = false;
                            ui.queue_typing = false;
                            ui.settings_scroll = 0;
                            backend::menu_tab(runtime, tab_idx as i32);
                        }
                        continue;
                    }

                    if ui.queue_open {
                        if hit.queue_clear.contains(px, py) {
                            ui.queue_query.clear();
                            ui.queue_selected = 0;
                            ui.queue_scroll = 0;
                            continue;
                        }
                        if hit.queue_search.contains(px, py) {
                            ui.queue_typing = true;
                            continue;
                        }
                        ui.queue_typing = false;
                        if let Some(qhit) = hit.queue_rows.iter().find(|r| r.rect.contains(px, py))
                        {
                            ui.queue_selected = qhit.filtered_index;
                            if tracks_station >= 0 {
                                backend::jump_track(runtime, tracks_station, qhit.track_index);
                            }
                        }
                    } else if let Some(rhit) = hit.rows.iter().find(|r| r.rect.contains(px, py)) {
                        backend::menu_focus(runtime, rhit.pane_index);
                        ui.last_settings_focus = rhit.view_index;
                        if !rhit.enabled {
                            continue;
                        }
                        match rhit.kind {
                            KIND_TOGGLE => {
                                let next = if rhit.current != 0 { 0 } else { 1 };
                                backend::menu_action(runtime, rhit.pane_index, next, rhit.token, 0);
                            }
                            KIND_SLIDER => {
                                if let Some(bar) = rhit.slider
                                    && bar.contains(px, py)
                                {
                                    let val = slider_value_from_x(bar, px, rhit.maximum, rhit.step);
                                    backend::menu_action(
                                        runtime,
                                        rhit.pane_index,
                                        val,
                                        rhit.token,
                                        0,
                                    );
                                    ui.slider_drag = Some(ActiveSliderDrag {
                                        pane_index: rhit.pane_index,
                                        maximum: rhit.maximum,
                                        step: rhit.step,
                                        token: rhit.token,
                                        bar,
                                        last_value: val,
                                    });
                                } else {
                                    // Clicking slider label opens exact numeric editor.
                                    backend::menu_action(
                                        runtime,
                                        rhit.pane_index,
                                        0,
                                        rhit.token,
                                        6,
                                    );
                                }
                            }
                            KIND_CHOICE => {
                                if rhit.maximum > 0 {
                                    let next = ((rhit.current + 1) % (rhit.maximum + 1)) as i32;
                                    backend::menu_action(
                                        runtime,
                                        rhit.pane_index,
                                        next,
                                        rhit.token,
                                        0,
                                    );
                                }
                            }
                            KIND_ACTION => {
                                backend::menu_action(runtime, rhit.pane_index, 1, rhit.token, 0);
                            }
                            _ => {}
                        }
                    }
                }
            }
        }
    } else {
        UI.lock().unwrap_or_else(|e| e.into_inner()).close_hint = hint;
    }

    // 2. Intercept Tab/LB/RB transitions into & out of the Queue tab, and handle
    //    all Queue keyboard/gamepad input inside Rust.
    let mut ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    let edge_key = |ui: &UiState, vk: u8| snapshot.key_down(vk) && !ui.prev_keys[vk as usize];
    let pad = snapshot.pad_buttons();
    let edge_pad = |ui: &UiState, bit: u16| (pad & bit) != 0 && (ui.prev_pad & bit) == 0;

    let tab_pressed = edge_key(&ui, VK_TAB);
    let shift_held = snapshot.key_down(VK_SHIFT);
    let lb_pressed = edge_pad(&ui, XI_LEFT_SHOULDER);
    let rb_pressed = edge_pad(&ui, XI_RIGHT_SHOULDER);
    let tab_forward = (tab_pressed && !shift_held) || rb_pressed;
    let tab_backward = (tab_pressed && shift_held) || lb_pressed;

    let skip_native_input = if ui.queue_open {
        let (station, filtered_len, selected_track) = if let Some(v) = snapshot_view() {
            let track_idx = v
                .filtered_tracks
                .get(ui.queue_selected)
                .and_then(|&ti| v.tracks.get(ti))
                .map(|t| t.index);
            (v.tracks_header.station, v.filtered_tracks.len(), track_idx)
        } else {
            (-1, 0, None)
        };

        if tab_forward {
            ui.queue_open = false;
            ui.queue_typing = false;
            backend::menu_tab(runtime, 0);
        } else if tab_backward {
            ui.queue_open = false;
            ui.queue_typing = false;
            backend::menu_tab(runtime, 6);
        } else if ui.queue_typing {
            if edge_key(&ui, VK_ESCAPE) || edge_pad(&ui, XI_B) {
                ui.queue_typing = false;
            } else if edge_key(&ui, VK_RETURN) {
                ui.queue_typing = false;
            } else {
                let mut changed = false;
                let typed = snapshot.typed_text();
                let typed_has_bs = typed.contains('\u{8}');
                if edge_key(&ui, VK_BACK) && !typed_has_bs {
                    ui.queue_query.pop();
                    changed = true;
                }
                if !typed.is_empty() {
                    for ch in typed.chars() {
                        if ch == '\u{8}' {
                            ui.queue_query.pop();
                            changed = true;
                        } else if !ch.is_control() && ui.queue_query.len() < 96 {
                            ui.queue_query.push(ch);
                            changed = true;
                        }
                    }
                }
                if changed {
                    ui.queue_selected = 0;
                    ui.queue_scroll = 0;
                }
            }
        } else {
            if edge_key(&ui, VK_ESCAPE) || edge_pad(&ui, XI_B) {
                backend::menu_open(runtime, false);
            } else if edge_key(&ui, VK_OEM_2) {
                ui.queue_typing = true;
            } else if (edge_key(&ui, VK_UP) || edge_key(&ui, b'W') || edge_pad(&ui, XI_DPAD_UP))
                && filtered_len > 0
            {
                ui.queue_selected = ui.queue_selected.saturating_sub(1);
                if ui.queue_selected < ui.queue_scroll {
                    ui.queue_scroll = ui.queue_selected;
                }
            } else if (edge_key(&ui, VK_DOWN) || edge_key(&ui, b'S') || edge_pad(&ui, XI_DPAD_DOWN))
                && filtered_len > 0
            {
                ui.queue_selected = (ui.queue_selected + 1).min(filtered_len - 1);
            } else if edge_key(&ui, VK_PRIOR) && filtered_len > 0 {
                ui.queue_selected = ui.queue_selected.saturating_sub(8);
                if ui.queue_selected < ui.queue_scroll {
                    ui.queue_scroll = ui.queue_selected;
                }
            } else if edge_key(&ui, VK_NEXT) && filtered_len > 0 {
                ui.queue_selected = (ui.queue_selected + 8).min(filtered_len - 1);
            } else if (edge_key(&ui, VK_RETURN) || edge_pad(&ui, XI_A))
                && station >= 0
                && let Some(track_index) = selected_track
            {
                backend::jump_track(runtime, station, track_index);
            }
        }
        true
    } else {
        // Do not hijack Tab/LB/RB into Queue while C++ is capturing a key/pad binding
        // or inside a child sub-page (e.g. recording RB on the Advanced/Controls tabs).
        let native_busy = snapshot_view().is_some_and(|v| {
            v.rows
                .iter()
                .any(|r| r.flags & (ROW_RECORDING | ROW_CHILD) != 0)
        });
        if !before.typing
            && !native_busy
            && ((before.tab == 5 && tab_forward) || (before.tab == 0 && tab_backward))
        {
            ui.queue_open = true;
            ui.queue_typing = false;
            true
        } else {
            false
        }
    };

    for vk in 0..256usize {
        ui.prev_keys[vk] = snapshot.key_down(vk as u8);
    }
    ui.prev_pad = pad;
    skip_native_input
}

/// Takes the authoritative post-input native snapshot. The row & track vectors
/// are reused between ticks and never expose native pointers.
pub fn update(
    runtime: usize,
    info: &Info,
    playback: PlaybackInfo,
    hud_allowed: bool,
) -> MenuHeader {
    let header = backend::menu_header(runtime);
    let mut ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    if !header.active {
        ui.queue_open = false;
        ui.queue_typing = false;
    }

    let mut view = take_scratch_view();
    view.header = header;
    view.info = info.clone();
    view.playback = playback;
    view.hud_allowed = hud_allowed;
    view.close_hint.clear();
    if ui.close_hint.is_empty() {
        view.close_hint.push_str("F2  Close");
    } else {
        view.close_hint.push_str(&ui.close_hint);
    }

    if header.active {
        let requested = (header.row_count as usize).min(MAX_ROWS);
        view.rows.resize(requested, MenuRow::default());
        let copied = backend::menu_rows(runtime, &mut view.rows);
        view.rows.truncate(copied);

        // Keep keyboard focus scrolled into view when keyboard/pad moved focus.
        let selected = view
            .rows
            .iter()
            .position(|row| row.flags & ROW_FOCUS != 0)
            .unwrap_or(0);
        if header.tab != ui.last_settings_tab {
            ui.last_settings_tab = header.tab;
            ui.settings_scroll = 0;
            ui.last_settings_focus = selected;
        } else if selected != ui.last_settings_focus {
            ui.last_settings_focus = selected;
            if selected < ui.settings_scroll {
                ui.settings_scroll = selected;
            } else if selected >= ui.settings_scroll + 8 {
                ui.settings_scroll = selected.saturating_sub(7);
            }
        }
        if ui.settings_scroll >= view.rows.len() {
            ui.settings_scroll = 0;
        }

        // Snapshot track count (and full track rows when Queue tab is open).
        if ui.queue_open {
            let (probe_hdr, _) = backend::tracks(runtime, &mut []);
            let want = (probe_hdr.total as usize).min(MAX_TRACKS);
            view.tracks.resize(want, TrackRow::default());
            let (hdr, got) = backend::tracks(runtime, &mut view.tracks);
            view.tracks.truncate(got);
            view.tracks_header = hdr;
            view.filtered_tracks = filter_tracks(&view.tracks, &ui.queue_query);
            if view.filtered_tracks.is_empty() {
                ui.queue_selected = 0;
                ui.last_queue_selected = 0;
                ui.queue_scroll = 0;
            } else {
                let visible = QUEUE_VISIBLE_ROWS.load(Ordering::Relaxed).max(1);
                ui.queue_selected = ui.queue_selected.min(view.filtered_tracks.len() - 1);
                if ui.queue_selected != ui.last_queue_selected {
                    ui.last_queue_selected = ui.queue_selected;
                    if ui.queue_selected < ui.queue_scroll {
                        ui.queue_scroll = ui.queue_selected;
                    } else if ui.queue_selected >= ui.queue_scroll + visible {
                        ui.queue_scroll = ui.queue_selected + 1 - visible;
                    }
                }
                let max_scroll = view.filtered_tracks.len().saturating_sub(visible);
                ui.queue_scroll = ui.queue_scroll.min(max_scroll);
            }
        } else {
            let (hdr, _) = backend::tracks(runtime, &mut []);
            view.tracks_header = hdr;
            view.tracks.clear();
            view.filtered_tracks.clear();
        }
        view.queue_open = ui.queue_open;
        view.queue_typing = ui.queue_typing;
        view.queue_query.clear();
        view.queue_query.push_str(&ui.queue_query);
        view.queue_selected = ui.queue_selected;
        view.queue_scroll = ui.queue_scroll;
        view.settings_scroll = ui.settings_scroll;
    } else {
        view.rows.clear();
        view.tracks.clear();
        view.filtered_tracks.clear();
        view.queue_open = false;
        view.queue_typing = false;
    }
    drop(ui);
    let prev = {
        let mut guard = VIEW.lock().unwrap_or_else(|e| e.into_inner());
        guard.replace(Arc::new(view))
    };
    if let Some(old) = prev {
        recycle_view(old);
    }
    ACTIVE.store(header.active, Ordering::Release);
    header
}

pub fn clear() {
    ACTIVE.store(false, Ordering::Release);
    let prev = VIEW.lock().unwrap_or_else(|e| e.into_inner()).take();
    drop(prev);
    VIEW_POOL.lock().unwrap_or_else(|e| e.into_inner()).clear();
}

/// Applies capture only to the actual native active/typing state. In
/// particular, closing via Escape or a native action drops all capture here.
pub fn capture(services: &Services, header: MenuHeader) {
    let mut capture = CAPTURE.lock().unwrap_or_else(|e| e.into_inner());
    let typing = header.active && wants_text(header.typing);
    if capture.typing != typing {
        services.set_want_text(typing);
        capture.typing = typing;
    }
    if capture.active == header.active {
        if header.active {
            services.block_title(BLOCK_KEYBOARD | BLOCK_ALL_PAD | BLOCK_MOUSE);
        }
        return;
    }
    capture.active = header.active;
    if header.active {
        services.block_title(BLOCK_KEYBOARD | BLOCK_ALL_PAD | BLOCK_MOUSE);
        services.set_cursor_visible(true);
        services.focus(true);
    } else {
        services.set_cursor_visible(false);
        services.block_title(0);
        services.focus(false);
    }
}

pub fn release(services: &Services) {
    capture(
        services,
        MenuHeader {
            active: false,
            typing: false,
            ..MenuHeader::default()
        },
    );
    clear();
}

fn bounded(bytes: &[u8]) -> &str {
    let len = bytes
        .iter()
        .position(|byte| *byte == 0)
        .unwrap_or(bytes.len());
    let bytes = &bytes[..len];
    match std::str::from_utf8(bytes) {
        Ok(text) => text,
        Err(error) => unsafe { std::str::from_utf8_unchecked(&bytes[..error.valid_up_to()]) },
    }
}

fn channels(hex: u32) -> [f32; 4] {
    [
        ((hex >> 24) & 255) as f32 / 255.0,
        ((hex >> 16) & 255) as f32 / 255.0,
        ((hex >> 8) & 255) as f32 / 255.0,
        (hex & 255) as f32 / 255.0,
    ]
}

fn rect(overlay: &Overlay, x: f32, y: f32, w: f32, h: f32, colour: u32, radius: f32) {
    if w <= 0.0 || h <= 0.0 {
        return;
    }
    let [r, g, b, a] = channels(colour);
    unsafe { (overlay.rect)(overlay.ctx, x, y, w, h, r, g, b, a, radius) }
}

fn rect_vgrad(overlay: &Overlay, x: f32, y: f32, w: f32, h: f32, top: u32, bottom: u32) {
    if w <= 0.0 || h <= 0.0 {
        return;
    }
    let t = channels(top);
    let b = channels(bottom);
    let corners = [t, t, b, b];
    unsafe { (overlay.rect_gradient)(overlay.ctx, x, y, w, h, corners.as_ptr()) }
}

fn outline(
    overlay: &Overlay,
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    colour: u32,
    radius: f32,
    thickness: f32,
) {
    if w <= 0.0 || h <= 0.0 || thickness <= 0.0 {
        return;
    }
    let [r, g, b, a] = channels(colour);
    unsafe { (overlay.outline)(overlay.ctx, x, y, w, h, r, g, b, a, radius, thickness) }
}

fn circle(overlay: &Overlay, cx: f32, cy: f32, radius: f32, colour: u32) {
    if radius <= 0.0 {
        return;
    }
    let [r, g, b, a] = channels(colour);
    unsafe { (overlay.circle)(overlay.ctx, cx, cy, radius, r, g, b, a, 0.0) }
}

fn text(overlay: &Overlay, value: &str, x: f32, y: f32, scale: f32, colour: u32, align: i32) {
    if value.is_empty() {
        return;
    }
    let [r, g, b, a] = channels(colour);
    unsafe {
        (overlay.text)(
            overlay.ctx,
            x,
            y,
            Utf8::new(value),
            scale,
            r,
            g,
            b,
            a,
            align,
        )
    }
}

fn clock_seconds(total: f64, buffer: &mut [u8; 16]) -> &str {
    let value = if total.is_finite() && total > 0.0 {
        total.floor().min(359_999.0) as u32
    } else {
        0
    };
    let (hours, minutes, seconds) = (value / 3600, (value / 60) % 60, value % 60);
    let mut cursor = buffer.len();
    let mut push_byte = |byte: u8| {
        cursor -= 1;
        buffer[cursor] = byte;
    };
    push_byte(b'0' + (seconds % 10) as u8);
    push_byte(b'0' + (seconds / 10) as u8);
    push_byte(b':');
    push_byte(b'0' + (minutes % 10) as u8);
    if hours > 0 || minutes >= 10 {
        push_byte(b'0' + (minutes / 10) as u8);
    }
    if hours > 0 {
        push_byte(b':');
        let mut h = hours;
        while h > 0 {
            push_byte(b'0' + (h % 10) as u8);
            h /= 10;
        }
    }
    std::str::from_utf8(&buffer[cursor..]).unwrap_or("")
}

fn progress_bar(
    overlay: &Overlay,
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    position: f64,
    duration: f64,
    fill: u32,
) {
    if w <= 0.0 || h <= 0.0 {
        return;
    }
    rect(overlay, x, y, w, h, TRACK, h * 0.5);
    if duration.is_finite() && duration > 0.0 && position.is_finite() {
        let fraction = (position / duration).clamp(0.0, 1.0) as f32;
        rect(overlay, x, y, w * fraction, h, fill, h * 0.5);
    }
}

/// Converts an em height in output pixels to the overlay's font scale.
fn font_scale(overlay: &Overlay, pixels: f32) -> f32 {
    if !pixels.is_finite() || pixels <= 0.0 || overlay.height <= 0.0 {
        return 1.0;
    }
    thread_local! {
        static SCALE_CACHE: std::cell::RefCell<([(u32, u32, f32); 24], usize)> =
            const { std::cell::RefCell::new(([(0, 0, 0.0); 24], 0)) };
    }
    let key_h = overlay.height.to_bits();
    let key_p = pixels.to_bits();
    if let Some(cached) = SCALE_CACHE.with(|cache| {
        let (entries, _) = &*cache.borrow();
        entries
            .iter()
            .find(|(h, p, _)| *h == key_h && *p == key_p)
            .map(|(_, _, scale)| *scale)
    }) {
        return cached;
    }
    let size = (pixels / overlay.height).clamp(0.001, 0.99);
    let want = TEXT_SAMPLE_EM * size * overlay.height;
    let mut scale = (size * overlay.height / 16.0).clamp(0.25, MAX_TEXT_SCALE);
    let mut best = (f32::INFINITY, scale);
    for _ in 0..4 {
        let mut width = 0.0;
        unsafe {
            (overlay.measure)(
                overlay.ctx,
                Utf8::new(TEXT_SAMPLE),
                scale,
                &mut width,
                std::ptr::null_mut(),
            );
        }
        if !width.is_finite() || width <= 0.0 {
            break;
        }
        let miss = (width - want).abs();
        if miss < best.0 {
            best = (miss, scale);
        }
        scale = (scale * want / width).clamp(0.25, MAX_TEXT_SCALE);
    }
    if best.0.is_finite() {
        SCALE_CACHE.with(|cache| {
            let (entries, next) = &mut *cache.borrow_mut();
            entries[*next] = (key_h, key_p, best.1);
            *next = (*next + 1) % entries.len();
        });
    }
    best.1
}

fn width(overlay: &Overlay, value: &str, scale: f32) -> f32 {
    let mut w = 0.0;
    let mut h = 0.0;
    unsafe { (overlay.measure)(overlay.ctx, Utf8::new(value), scale, &mut w, &mut h) }
    w
}

/// Binary-searches the longest UTF-8 prefix of `value` whose measured width
/// fits within `room`, without allocating or splitting multi-byte scalars.
fn fit_with<'a, F: Fn(&str) -> f32>(value: &'a str, room: f32, measure: F) -> &'a str {
    if room <= 0.0 || value.is_empty() {
        return "";
    }
    if measure(value) <= room {
        return value;
    }
    let mut low = 0usize;
    let mut high = value.len();
    while low < high {
        let target = low + (high - low + 1) / 2;
        let mut middle = value.floor_char_boundary(target);
        if middle <= low {
            // `target` landed inside the multi-byte scalar starting at `low`:
            // advance past that scalar so every iteration makes strict progress.
            let Some(ch) = value[low..].chars().next() else {
                break;
            };
            middle = low + ch.len_utf8();
            if middle > high {
                break;
            }
        }
        if measure(&value[..middle]) <= room {
            low = middle;
        } else {
            high = value.floor_char_boundary(middle.saturating_sub(1));
        }
    }
    &value[..low]
}

/// Fits without allocating or cutting a UTF-8 scalar.
fn fit<'a>(overlay: &Overlay, value: &'a str, scale: f32, room: f32) -> &'a str {
    fit_with(value, room, |prefix| width(overlay, prefix, scale))
}

fn paragraph(
    overlay: &Overlay,
    value: &str,
    x: f32,
    mut y: f32,
    room: f32,
    scale: f32,
    line_height: f32,
    max_lines: usize,
) {
    let mut painted = 0;
    'outer: for source in value.split('\n') {
        let mut rest = source.trim();
        while painted < max_lines {
            let prefix = fit(overlay, rest, scale, room);
            if prefix.is_empty() {
                if rest.is_empty() {
                    painted += 1;
                }
                break;
            }
            let complete = prefix.len() == rest.len();
            let end = if complete {
                rest.len()
            } else {
                prefix.rfind(char::is_whitespace).unwrap_or(prefix.len())
            };
            text(overlay, rest[..end].trim_end(), x, y, scale, BODY, 0);
            painted += 1;
            y += line_height;
            if complete {
                break;
            }
            rest = rest[end..].trim_start();
            if rest.is_empty() {
                break;
            }
            if painted == max_lines {
                break 'outer;
            }
        }
        if painted >= max_lines {
            break;
        }
    }
}

/// Returns true only when the real native menu snapshot was painted.
pub fn draw(overlay: &Overlay) -> bool {
    std::panic::catch_unwind(|| {
        let Ok(_life) = LIFETIME.try_read() else {
            return false;
        };
        let Some(view) = snapshot_view() else {
            return false;
        };
        if !view.header.active {
            recycle_view(view);
            return false;
        }
        let cursor = crate::services::get()
            .and_then(Services::pointer_pos)
            .or_else(|| {
                MOUSE
                    .try_lock()
                    .ok()
                    .and_then(|m| m.has_pos.then_some((m.x, m.y)))
            });
        paint(overlay, &view, cursor);
        recycle_view(view);
        true
    })
    .unwrap_or_else(|_| active())
}

fn fade_colour(hex: u32, opacity: f32) -> u32 {
    let alpha = ((hex & 255) as f32 * opacity.clamp(0.0, 1.0)) as u32;
    (hex & 0xffffff00) | alpha.min(255)
}

fn paint_scrollbar(
    overlay: &Overlay,
    x: f32,
    y: f32,
    h: f32,
    unit: f32,
    first: usize,
    visible: usize,
    total: usize,
) {
    if total <= visible || h <= 0.0 {
        return;
    }
    let bar_w = 5.0 * unit;
    rect(overlay, x, y, bar_w, h, 0x3b2648aa, bar_w * 0.5);
    let thumb_h = ((visible as f32 / total as f32) * h)
        .max(26.0 * unit)
        .min(h);
    let max_first = total.saturating_sub(visible).max(1);
    let frac = (first.min(max_first) as f32) / max_first as f32;
    let thumb_y = y + (h - thumb_h) * frac;
    rect(overlay, x, thumb_y, bar_w, thumb_h, ACCENT, bar_w * 0.5);
}

fn paint(overlay: &Overlay, view: &View, cursor: Option<(f32, f32)>) {
    if overlay.width <= 0.0 || overlay.height <= 0.0 {
        return;
    }
    let hovered = |r: HitRect| cursor.is_some_and(|(px, py)| r.contains(px, py));
    let mut hit = HitMap::default();

    // Full-screen dimmer.
    rect(
        overlay,
        0.0,
        0.0,
        overlay.width,
        overlay.height,
        BACKDROP,
        0.0,
    );

    let unit = (overlay.width / 1920.0).min(overlay.height / 1080.0);
    let panel_w = (overlay.width * 0.86).min(1480.0 * unit);
    let panel_h = (overlay.height * 0.89).min(920.0 * unit);
    let x = (overlay.width - panel_w) * 0.5;
    let y = (overlay.height - panel_h) * 0.5;
    let inset = 36.0 * unit;
    let inner_x = x + inset;
    let inner_w = panel_w - inset * 2.0;

    // Main panel with vertical gradient + subtle border + rose accent rail.
    rect_vgrad(overlay, x, y, panel_w, panel_h, PANEL_TOP, PANEL_BOTTOM);
    outline(
        overlay,
        x,
        y,
        panel_w,
        panel_h,
        PANEL_BORDER,
        0.0,
        1.5 * unit,
    );
    rect(overlay, x, y, 6.0 * unit, panel_h, ACCENT, 0.0);

    let heading = 34.0 * unit;
    let body = 22.0 * unit;
    let small = 17.5 * unit;
    let heading_scale = font_scale(overlay, heading);
    let body_scale = font_scale(overlay, body);
    let small_scale = font_scale(overlay, small);
    let small_82 = font_scale(overlay, small * 0.82);
    let body_86 = font_scale(overlay, body * 0.86);
    let small_74 = font_scale(overlay, small * 0.74);

    // Header row: title + version badge + clickable Back (on subpages) + Close pill.
    text(
        overlay,
        "Custom Radio Settings",
        inner_x,
        y + 22.0 * unit,
        heading_scale,
        INK,
        0,
    );
    let title_w = width(overlay, "Custom Radio Settings", heading_scale);
    let ver_x = inner_x + title_w + 14.0 * unit;
    rect(
        overlay,
        ver_x,
        y + 29.0 * unit,
        62.0 * unit,
        24.0 * unit,
        ACCENT_SOFT,
        6.0 * unit,
    );
    text(
        overlay,
        concat!("v", env!("CARGO_PKG_VERSION")),
        ver_x + 31.0 * unit,
        y + 33.0 * unit,
        small_74,
        ACCENT,
        1,
    );

    let close_text = view.close_hint.as_str();
    let close_w = (width(overlay, close_text, small_82) + 28.0 * unit).max(108.0 * unit);
    let close_h = 34.0 * unit;
    let close_rect = HitRect {
        x: x + panel_w - inset - close_w,
        y: y + 23.0 * unit,
        w: close_w,
        h: close_h,
    };
    hit.close_btn = close_rect;
    rect(
        overlay,
        close_rect.x,
        close_rect.y,
        close_rect.w,
        close_rect.h,
        if hovered(close_rect) {
            ACCENT
        } else {
            PANEL_ALT
        },
        6.0 * unit,
    );
    text(
        overlay,
        close_text,
        close_rect.x + close_rect.w * 0.5,
        close_rect.y + 8.0 * unit,
        small_82,
        if hovered(close_rect) { FOCUS_INK } else { INK },
        1,
    );

    let has_child = !view.queue_open && view.rows.iter().any(|r| r.flags & ROW_CHILD != 0);
    hit.has_child = has_child;
    hit.back_token = view.rows.first().map_or(0, |r| r.token);
    if has_child {
        let back_w = 104.0 * unit;
        let back_rect = HitRect {
            x: close_rect.x - back_w - 10.0 * unit,
            y: close_rect.y,
            w: back_w,
            h: close_h,
        };
        hit.back_btn = back_rect;
        rect(
            overlay,
            back_rect.x,
            back_rect.y,
            back_rect.w,
            back_rect.h,
            if hovered(back_rect) {
                PANEL_HOVER
            } else {
                PANEL_ALT
            },
            6.0 * unit,
        );
        text(
            overlay,
            "< Back",
            back_rect.x + back_rect.w * 0.5,
            back_rect.y + 8.0 * unit,
            small_82,
            INK,
            1,
        );
    }

    // Now Playing interactive header card.
    let playback = &view.playback;
    let title = bounded(&view.info.title);
    let artist = bounded(&view.info.artist);
    let station = bounded(&playback.station);
    let source = bounded(&playback.source_name);
    let lyric = bounded(&playback.lyric);
    let has_media = !title.is_empty() || playback.active != 0;
    let mut tabs_y = y + 82.0 * unit;
    if has_media {
        let card_y = y + 72.0 * unit;
        let card_h = if lyric.is_empty() {
            98.0 * unit
        } else {
            118.0 * unit
        };
        rect(
            overlay,
            inner_x,
            card_y,
            inner_w,
            card_h,
            PANEL_CARD,
            8.0 * unit,
        );
        outline(
            overlay,
            inner_x,
            card_y,
            inner_w,
            card_h,
            PANEL_BORDER,
            8.0 * unit,
            1.0 * unit,
        );

        let art_size = 76.0 * unit;
        let art_x = inner_x + 12.0 * unit;
        let art_y = card_y + (card_h - art_size) * 0.5;
        let _ = crate::wheel::draw_art(overlay, art_x, art_y, art_size, art_size);

        // Transport pill buttons on the right side of the Now Playing card.
        let btn_w = 42.0 * unit;
        let btn_h = 34.0 * unit;
        let btn_gap = 7.0 * unit;
        let controls_w = btn_w * 3.0 + btn_gap * 2.0;
        let controls_x = inner_x + inner_w - 14.0 * unit - controls_w;
        let controls_y = card_y + 14.0 * unit;

        hit.prev_btn = HitRect {
            x: controls_x,
            y: controls_y,
            w: btn_w,
            h: btn_h,
        };
        hit.play_btn = HitRect {
            x: controls_x + btn_w + btn_gap,
            y: controls_y,
            w: btn_w,
            h: btn_h,
        };
        hit.next_btn = HitRect {
            x: controls_x + (btn_w + btn_gap) * 2.0,
            y: controls_y,
            w: btn_w,
            h: btn_h,
        };

        for (r, sym, accent_idle) in [
            (hit.prev_btn, "|<", false),
            (
                hit.play_btn,
                if playback.paused != 0 { ">" } else { "||" },
                true,
            ),
            (hit.next_btn, ">|", false),
        ] {
            let is_hov = hovered(r);
            let bg = if is_hov {
                INK
            } else if accent_idle {
                ACCENT
            } else {
                PANEL_ALT
            };
            let fg = if is_hov || accent_idle {
                FOCUS_INK
            } else {
                INK
            };
            rect(overlay, r.x, r.y, r.w, r.h, bg, 6.0 * unit);
            text(
                overlay,
                sym,
                r.x + r.w * 0.5,
                r.y + 8.0 * unit,
                small_82,
                fg,
                1,
            );
        }

        let info_x = art_x + art_size + 16.0 * unit;
        let info_w = (controls_x - info_x - 18.0 * unit).max(160.0 * unit);
        let top_y = card_y + 12.0 * unit;
        text(overlay, "NOW PLAYING", info_x, top_y, small_74, ACCENT, 0);
        let mut badge_x = info_x + width(overlay, "NOW PLAYING", small_74) + 12.0 * unit;
        if !station.is_empty() {
            let s_txt = fit(overlay, station, small_74, 150.0 * unit);
            text(overlay, s_txt, badge_x, top_y, small_74, MUTED, 0);
            badge_x += width(overlay, s_txt, small_74) + 12.0 * unit;
        }
        if !source.is_empty() && playback.source_index > 0 {
            let src_txt = fit(overlay, source, small_74, 210.0 * unit);
            text(overlay, src_txt, badge_x, top_y, small_74, MUTED, 0);
        }
        if playback.paused != 0 {
            text(
                overlay,
                "PAUSED",
                info_x + info_w,
                top_y,
                small_74,
                ACCENT,
                2,
            );
        }

        let title_y = card_y + 32.0 * unit;
        let shown_title = fit(overlay, title, body_86, info_w * 0.66);
        text(overlay, shown_title, info_x, title_y, body_86, INK, 0);
        if !artist.is_empty() {
            let artist_room =
                (info_w - width(overlay, shown_title, body_86) - 16.0 * unit).max(0.0);
            let shown_artist = fit(overlay, artist, small_scale, artist_room);
            text(
                overlay,
                shown_artist,
                info_x + info_w,
                title_y + 2.0 * unit,
                small_scale,
                MUTED,
                2,
            );
        }

        // Clickable seekable progress bar.
        let bar_x = info_x;
        let bar_w = inner_w - (info_x - inner_x) - 14.0 * unit;
        let bar_y = card_y + 64.0 * unit;
        let bar_hit = HitRect {
            x: bar_x,
            y: bar_y - 8.0 * unit,
            w: bar_w,
            h: 22.0 * unit,
        };
        hit.seek_bar = bar_hit;
        let bar_h = if hovered(bar_hit) {
            7.0 * unit
        } else {
            5.0 * unit
        };
        progress_bar(
            overlay,
            bar_x,
            bar_y,
            bar_w,
            bar_h,
            playback.position,
            playback.duration,
            ACCENT,
        );
        if hovered(bar_hit) && playback.duration > 0.0 {
            let frac = (playback.position / playback.duration).clamp(0.0, 1.0) as f32;
            circle(
                overlay,
                bar_x + bar_w * frac,
                bar_y + bar_h * 0.5,
                6.0 * unit,
                INK,
            );
        }

        let mut left = [0u8; 16];
        let mut right = [0u8; 16];
        let shown_pos = if playback.duration > 0.0 {
            playback.position.clamp(0.0, playback.duration)
        } else {
            playback.position.max(0.0)
        };
        let pos_s = clock_seconds(shown_pos, &mut left);
        let dur_s = clock_seconds(playback.duration, &mut right);
        text(
            overlay,
            pos_s,
            bar_x,
            bar_y + 11.0 * unit,
            small_74,
            MUTED,
            0,
        );
        if playback.duration > 0.0 {
            text(
                overlay,
                dur_s,
                bar_x + bar_w,
                bar_y + 11.0 * unit,
                small_74,
                MUTED,
                2,
            );
        }
        if !lyric.is_empty() {
            let shown_lyric = fit(overlay, lyric, small_82, bar_w);
            text(
                overlay,
                shown_lyric,
                bar_x,
                bar_y + 30.0 * unit,
                small_82,
                INK,
                0,
            );
        }
        tabs_y = card_y + card_h + 14.0 * unit;
    }

    // 7 Tab pills: Playback | Sources | World | Appearance | Controls | Advanced | Queue.
    let tab_gap = 6.0 * unit;
    let tab_h = 40.0 * unit;
    let tab_w = (inner_w - tab_gap * (TABS.len() - 1) as f32) / TABS.len() as f32;
    let active_tab = if view.queue_open {
        QUEUE_TAB
    } else {
        view.header.tab
    };
    for (index, name) in TABS.iter().enumerate() {
        let selected = active_tab == index as i32;
        let tab_rect = HitRect {
            x: inner_x + (tab_w + tab_gap) * index as f32,
            y: tabs_y,
            w: tab_w,
            h: tab_h,
        };
        hit.tabs[index] = tab_rect;
        let bg = if selected {
            INK
        } else if hovered(tab_rect) {
            PANEL_HOVER
        } else {
            PANEL_ALT
        };
        rect(
            overlay,
            tab_rect.x,
            tab_rect.y,
            tab_rect.w,
            tab_rect.h,
            bg,
            6.0 * unit,
        );
        if selected {
            rect(
                overlay,
                tab_rect.x + 8.0 * unit,
                tab_rect.y + tab_rect.h - 3.0 * unit,
                tab_rect.w - 16.0 * unit,
                3.0 * unit,
                ACCENT,
                1.5 * unit,
            );
        }
        let label_buf;
        let tab_label = if index as i32 == QUEUE_TAB && view.tracks_header.total > 0 {
            label_buf = format!("Queue ({})", view.tracks_header.total);
            label_buf.as_str()
        } else {
            *name
        };
        let fitted = fit(overlay, tab_label, small_82, tab_w - 12.0 * unit);
        text(
            overlay,
            fitted,
            tab_rect.x + tab_w * 0.5,
            tab_rect.y + (tab_h - small * 0.85) * 0.5,
            small_82,
            if selected { FOCUS_INK } else { BODY },
            1,
        );
    }

    let list_y = tabs_y + tab_h + 14.0 * unit;
    let footer_h = 50.0 * unit;
    let help_h = if view.queue_open {
        56.0 * unit
    } else {
        134.0 * unit
    };
    let list_h = (panel_h - (list_y - y) - help_h - footer_h).max(110.0 * unit);
    let content_w = inner_w - 14.0 * unit; // room for right scrollbar

    if view.queue_open {
        paint_queue(
            overlay,
            view,
            &mut hit,
            hovered,
            inner_x,
            list_y,
            content_w,
            list_h,
            unit,
            body_scale,
            body_86,
            small_scale,
            small_82,
            small_74,
        );
    } else {
        paint_settings_rows(
            overlay,
            view,
            &mut hit,
            hovered,
            inner_x,
            list_y,
            content_w,
            list_h,
            unit,
            body_scale,
            body_86,
            small_scale,
            small_82,
            small_74,
        );
    }

    // Help / status panel at bottom.
    let help_y = list_y + list_h + 12.0 * unit;
    rect(
        overlay,
        inner_x,
        help_y - 8.0 * unit,
        inner_w,
        unit,
        ACCENT,
        0.0,
    );
    if view.queue_open {
        let summary = if view.tracks_header.flags & TRACKS_MEDIA_APP != 0 {
            "External streaming app controls its own queue (Spotify / Apple Music / TIDAL)."
        } else if view.tracks_header.flags & TRACKS_STREAM != 0 {
            "Internet radio stream: tracks are chosen live by the broadcast station."
        } else if view.tracks_header.flags & TRACKS_LOADING != 0 {
            "Loading playlist tracks from source..."
        } else if view.filtered_tracks.is_empty() && !view.queue_query.is_empty() {
            "No tracks match your filter. Click Clear or press Backspace."
        } else if view.tracks.is_empty() {
            "No tracks loaded for this source yet."
        } else {
            "Click any track or press Enter / A to jump straight to it. Press / or click Search to filter."
        };
        text(
            overlay,
            fit(overlay, summary, small_82, inner_w),
            inner_x,
            help_y + 4.0 * unit,
            small_82,
            BODY,
            0,
        );
    } else {
        let selected = view
            .rows
            .iter()
            .position(|row| row.flags & ROW_FOCUS != 0)
            .unwrap_or(0);
        if let Some(row) = view.rows.get(selected) {
            paragraph(
                overlay,
                bounded(&row.help),
                inner_x,
                help_y,
                inner_w,
                small_82,
                small * 1.32,
                4,
            );
        }
    }

    let legend = if view.header.typing || view.queue_typing {
        "Type to edit    Enter  Apply    Esc / Right-Click  Done"
    } else if view.queue_open {
        "Click / Enter  Play Track    /  Search    Wheel / Up-Down  Scroll    Tab / LB / RB  Tabs    Esc  Close"
    } else {
        "Mouse Click / Drag / Wheel    WASD / D-pad  Navigate    Enter / A  Select    Tab / LB / RB  Tabs    Esc / Right-Click  Back"
    };
    text(
        overlay,
        fit(overlay, legend, small_74, inner_w),
        inner_x,
        y + panel_h - 36.0 * unit,
        small_74,
        MUTED,
        0,
    );

    if let Ok(mut guard) = HITMAP.try_lock() {
        *guard = hit;
    }
}

#[allow(clippy::too_many_arguments)]
fn paint_settings_rows<F: Fn(HitRect) -> bool>(
    overlay: &Overlay,
    view: &View,
    hit: &mut HitMap,
    hovered: F,
    inner_x: f32,
    list_y: f32,
    content_w: f32,
    list_h: f32,
    unit: f32,
    body_scale: f32,
    body_86: f32,
    _small_scale: f32,
    _small_82: f32,
    small_74: f32,
) {
    if view.rows.is_empty() {
        text(
            overlay,
            "No settings available",
            inner_x,
            list_y + 12.0 * unit,
            body_scale,
            MUTED,
            0,
        );
        return;
    }

    let row_h = 48.0 * unit;
    let sec_h = 26.0 * unit;
    let selected = view
        .rows
        .iter()
        .position(|row| row.flags & ROW_FOCUS != 0)
        .unwrap_or(0);
    let first = view.settings_scroll.min(view.rows.len().saturating_sub(1));
    let mut cursor_y = list_y;
    let max_y = list_y + list_h;
    let mut prev_section: &str = "";
    let mut drawn = 0usize;

    for (index, row) in view.rows.iter().enumerate().skip(first) {
        let sec = bounded(&row.section);
        let need_sec = !sec.is_empty() && sec != prev_section;
        let needed = row_h + if need_sec { sec_h } else { 0.0 };
        if cursor_y + needed > max_y && drawn > 0 {
            break;
        }
        if need_sec {
            text(
                overlay,
                fit(overlay, sec, small_74, content_w),
                inner_x + 4.0 * unit,
                cursor_y + 5.0 * unit,
                small_74,
                ACCENT,
                0,
            );
            cursor_y += sec_h;
            prev_section = sec;
        }

        let row_rect = HitRect {
            x: inner_x,
            y: cursor_y,
            w: content_w,
            h: row_h - 4.0 * unit,
        };
        let focused = index == selected;
        let is_hovered = hovered(row_rect);

        if focused {
            rect(
                overlay,
                row_rect.x,
                row_rect.y,
                row_rect.w,
                row_rect.h,
                INK,
                5.0 * unit,
            );
            rect(
                overlay,
                row_rect.x,
                row_rect.y,
                4.0 * unit,
                row_rect.h,
                ACCENT,
                2.0 * unit,
            );
        } else if is_hovered {
            rect(
                overlay,
                row_rect.x,
                row_rect.y,
                row_rect.w,
                row_rect.h,
                PANEL_HOVER,
                5.0 * unit,
            );
        } else {
            rect(
                overlay,
                row_rect.x,
                row_rect.y + row_rect.h,
                row_rect.w,
                unit,
                PANEL_ALT,
                0.0,
            );
        }

        let colour = if focused {
            FOCUS_INK
        } else if row.enabled {
            BODY
        } else {
            MUTED
        };
        let child_indent = if row.flags & ROW_CHILD != 0 {
            16.0 * unit
        } else {
            0.0
        };
        let value_room = content_w * 0.36;
        let label_x = inner_x + 16.0 * unit + child_indent;
        let label_room = content_w - value_room - 36.0 * unit - child_indent;
        let label = fit(overlay, bounded(&row.label), body_86, label_room);
        text(
            overlay,
            label,
            label_x,
            cursor_y + 11.0 * unit,
            body_86,
            colour,
            0,
        );

        let mut slider_hit = None;
        if row.kind == KIND_TOGGLE {
            let on = row.current != 0;
            let pill_w = 64.0 * unit;
            let pill_h = 26.0 * unit;
            let pill_x = inner_x + content_w - 16.0 * unit - pill_w;
            let pill_y = cursor_y + (row_rect.h - pill_h) * 0.5;
            rect(
                overlay,
                pill_x,
                pill_y,
                pill_w,
                pill_h,
                if on { ACCENT } else { SWITCH_OFF },
                pill_h * 0.5,
            );
            text(
                overlay,
                if on { "ON" } else { "OFF" },
                pill_x + pill_w * 0.5,
                pill_y + 5.0 * unit,
                small_74,
                if on { FOCUS_INK } else { MUTED },
                1,
            );
        } else {
            let native_value = bounded(&row.value);
            if row.kind == KIND_SLIDER && row.maximum != 0 {
                let meter_w = (value_room * 0.62).max(110.0 * unit);
                let meter_x = inner_x + content_w - 16.0 * unit - meter_w;
                let meter_y = cursor_y + 30.0 * unit;
                let meter_h = 5.0 * unit;
                let fill = row.current.min(row.maximum) as f32 / row.maximum as f32;
                let val_txt = fit(overlay, native_value, small_74, meter_w);
                text(
                    overlay,
                    val_txt,
                    inner_x + content_w - 16.0 * unit,
                    cursor_y + 7.0 * unit,
                    small_74,
                    colour,
                    2,
                );
                rect(
                    overlay,
                    meter_x,
                    meter_y,
                    meter_w,
                    meter_h,
                    if focused { 0x8e7298ff } else { TRACK },
                    meter_h * 0.5,
                );
                rect(
                    overlay,
                    meter_x,
                    meter_y,
                    meter_w * fill,
                    meter_h,
                    ACCENT,
                    meter_h * 0.5,
                );
                circle(
                    overlay,
                    meter_x + meter_w * fill,
                    meter_y + meter_h * 0.5,
                    6.0 * unit,
                    if focused { FOCUS_INK } else { INK },
                );
                slider_hit = Some(HitRect {
                    x: meter_x - 8.0 * unit,
                    y: cursor_y,
                    w: meter_w + 16.0 * unit,
                    h: row_rect.h,
                });
            } else {
                let val_txt = fit(overlay, native_value, body_86, value_room);
                text(
                    overlay,
                    val_txt,
                    inner_x + content_w - 16.0 * unit,
                    cursor_y + 11.0 * unit,
                    body_86,
                    colour,
                    2,
                );
            }
        }

        hit.rows.push(RowHit {
            rect: row_rect,
            slider: slider_hit,
            view_index: index,
            pane_index: row.slot as u32,
            kind: row.kind,
            current: row.current,
            maximum: row.maximum,
            step: row.step,
            token: row.token,
            enabled: row.enabled,
        });
        cursor_y += row_h;
        drawn += 1;
    }

    paint_scrollbar(
        overlay,
        inner_x + content_w + 6.0 * unit,
        list_y,
        list_h,
        unit,
        first,
        drawn.max(1),
        view.rows.len(),
    );
}

#[allow(clippy::too_many_arguments)]
fn paint_queue<F: Fn(HitRect) -> bool>(
    overlay: &Overlay,
    view: &View,
    hit: &mut HitMap,
    hovered: F,
    inner_x: f32,
    list_y: f32,
    content_w: f32,
    list_h: f32,
    unit: f32,
    body_scale: f32,
    body_86: f32,
    _small_scale: f32,
    small_82: f32,
    small_74: f32,
) {
    // Search bar row at top of Queue tab.
    let search_h = 38.0 * unit;
    let clear_w = 78.0 * unit;
    let search_w = content_w - clear_w - 8.0 * unit;
    let search_rect = HitRect {
        x: inner_x,
        y: list_y,
        w: search_w,
        h: search_h,
    };
    let clear_rect = HitRect {
        x: inner_x + search_w + 8.0 * unit,
        y: list_y,
        w: clear_w,
        h: search_h,
    };
    hit.queue_search = search_rect;
    hit.queue_clear = clear_rect;

    rect(
        overlay,
        search_rect.x,
        search_rect.y,
        search_rect.w,
        search_rect.h,
        if view.queue_typing {
            PANEL_HOVER
        } else {
            PANEL_CARD
        },
        6.0 * unit,
    );
    outline(
        overlay,
        search_rect.x,
        search_rect.y,
        search_rect.w,
        search_rect.h,
        if view.queue_typing {
            ACCENT
        } else {
            PANEL_BORDER
        },
        6.0 * unit,
        1.5 * unit,
    );
    let search_display;
    let (search_text, search_col) = if view.queue_query.is_empty() {
        (
            if view.queue_typing {
                "Type song or artist..."
            } else {
                "Click or press / to filter tracks..."
            },
            MUTED,
        )
    } else {
        search_display = if view.queue_typing {
            format!("{}|", view.queue_query)
        } else {
            view.queue_query.clone()
        };
        (search_display.as_str(), INK)
    };
    text(
        overlay,
        fit(overlay, search_text, small_82, search_w - 24.0 * unit),
        search_rect.x + 12.0 * unit,
        search_rect.y + 10.0 * unit,
        small_82,
        search_col,
        0,
    );

    rect(
        overlay,
        clear_rect.x,
        clear_rect.y,
        clear_rect.w,
        clear_rect.h,
        if hovered(clear_rect) {
            PANEL_HOVER
        } else {
            PANEL_ALT
        },
        6.0 * unit,
    );
    text(
        overlay,
        "Clear",
        clear_rect.x + clear_rect.w * 0.5,
        clear_rect.y + 10.0 * unit,
        small_82,
        if view.queue_query.is_empty() {
            MUTED
        } else {
            INK
        },
        1,
    );

    let rows_y = list_y + search_h + 10.0 * unit;
    let rows_h = (list_h - search_h - 10.0 * unit).max(48.0 * unit);

    if view.filtered_tracks.is_empty() {
        let msg = if view.tracks_header.flags & TRACKS_MEDIA_APP != 0 {
            "Streaming app active (Spotify / Apple Music / TIDAL / Media app)"
        } else if view.tracks_header.flags & TRACKS_STREAM != 0 {
            "Live radio stream active"
        } else if view.tracks_header.flags & TRACKS_LOADING != 0 {
            "Loading playlist..."
        } else if !view.queue_query.is_empty() {
            "No matching tracks found"
        } else {
            "No tracks in current source"
        };
        text(
            overlay,
            msg,
            inner_x + 8.0 * unit,
            rows_y + 14.0 * unit,
            body_scale,
            MUTED,
            0,
        );
        return;
    }

    let row_h = 44.0 * unit;
    let visible = ((rows_h / row_h).floor() as usize).clamp(1, 14);
    QUEUE_VISIBLE_ROWS.store(visible, Ordering::Relaxed);
    let first = view
        .queue_scroll
        .min(view.filtered_tracks.len().saturating_sub(visible));
    let end = (first + visible).min(view.filtered_tracks.len());
    let playing_idx = view.tracks_header.current_index;

    for (offset, &track_slot) in view.filtered_tracks[first..end].iter().enumerate() {
        let Some(track) = view.tracks.get(track_slot) else {
            continue;
        };
        let filtered_index = first + offset;
        let row_rect = HitRect {
            x: inner_x,
            y: rows_y + offset as f32 * row_h,
            w: content_w,
            h: row_h - 4.0 * unit,
        };
        let selected = filtered_index == view.queue_selected;
        let is_playing = playing_idx >= 0 && track.index == playing_idx;
        let is_hovered = hovered(row_rect);

        if selected {
            rect(
                overlay,
                row_rect.x,
                row_rect.y,
                row_rect.w,
                row_rect.h,
                INK,
                5.0 * unit,
            );
            rect(
                overlay,
                row_rect.x,
                row_rect.y,
                4.0 * unit,
                row_rect.h,
                ACCENT,
                2.0 * unit,
            );
        } else if is_hovered {
            rect(
                overlay,
                row_rect.x,
                row_rect.y,
                row_rect.w,
                row_rect.h,
                PANEL_HOVER,
                5.0 * unit,
            );
        } else if is_playing {
            rect(
                overlay,
                row_rect.x,
                row_rect.y,
                row_rect.w,
                row_rect.h,
                ACCENT_SOFT,
                5.0 * unit,
            );
        } else {
            rect(
                overlay,
                row_rect.x,
                row_rect.y + row_rect.h,
                row_rect.w,
                unit,
                PANEL_ALT,
                0.0,
            );
        }

        let primary_col = if selected {
            FOCUS_INK
        } else if is_playing {
            ACCENT
        } else {
            BODY
        };
        let secondary_col = if selected { FOCUS_INK } else { MUTED };

        let num_str = if is_playing {
            ">".to_owned()
        } else {
            format!("{}.", track.index + 1)
        };
        text(
            overlay,
            &num_str,
            inner_x + 14.0 * unit,
            row_rect.y + 10.0 * unit,
            small_82,
            if is_playing && !selected {
                ACCENT
            } else {
                secondary_col
            },
            0,
        );

        let title_x = inner_x + 62.0 * unit;
        let dur_room = if track.duration > 0.0 {
            72.0 * unit
        } else {
            16.0 * unit
        };
        let artist_str = bounded(&track.artist);
        let artist_room = if artist_str.is_empty() {
            0.0
        } else {
            (content_w * 0.28).min(280.0 * unit)
        };
        let title_room =
            (content_w - 62.0 * unit - artist_room - dur_room - 24.0 * unit).max(120.0 * unit);

        text(
            overlay,
            fit(overlay, bounded(&track.title), body_86, title_room),
            title_x,
            row_rect.y + 9.0 * unit,
            body_86,
            primary_col,
            0,
        );

        if !artist_str.is_empty() {
            text(
                overlay,
                fit(overlay, artist_str, small_82, artist_room - 10.0 * unit),
                inner_x + content_w - dur_room - 12.0 * unit,
                row_rect.y + 11.0 * unit,
                small_82,
                secondary_col,
                2,
            );
        }

        if track.duration > 0.0 {
            let mut dbuf = [0u8; 16];
            let dur_txt = clock_seconds(track.duration as f64, &mut dbuf);
            text(
                overlay,
                dur_txt,
                inner_x + content_w - 14.0 * unit,
                row_rect.y + 12.0 * unit,
                small_74,
                secondary_col,
                2,
            );
        }

        hit.queue_rows.push(QueueHit {
            rect: row_rect,
            filtered_index,
            track_index: track.index,
        });
    }

    paint_scrollbar(
        overlay,
        inner_x + content_w + 6.0 * unit,
        rows_y,
        rows_h,
        unit,
        first,
        visible,
        view.filtered_tracks.len(),
    );
}

const HUD_REARM_NS: u64 = 250_000_000;

#[derive(Default)]
struct HudTracker {
    active: bool,
    inactive_since_ns: u64,
    station: u64,
    title: u64,
    source_index: u32,
    shown_until_ns: u64,
}
static HUD: Mutex<HudTracker> = Mutex::new(HudTracker {
    active: false,
    inactive_since_ns: 0,
    station: 0,
    title: 0,
    source_index: 0,
    shown_until_ns: 0,
});

impl HudTracker {
    #[allow(clippy::too_many_arguments)]
    fn step(
        &mut self,
        active: bool,
        show_now: u32,
        show_skip: bool,
        station_hash: u64,
        title_hash: u64,
        source_index: u32,
        has_title: bool,
        now_ns: u64,
        lifetime_ns: u64,
    ) -> u64 {
        if !active {
            if self.inactive_since_ns == 0 {
                self.inactive_since_ns = now_ns.max(1);
            }
            if now_ns.saturating_sub(self.inactive_since_ns) >= HUD_REARM_NS {
                self.active = false;
                self.shown_until_ns = 0;
            }
            return 0;
        }
        self.inactive_since_ns = 0;
        let radio_changed =
            !self.active || self.station != station_hash || self.source_index != source_index;
        let title_changed = self.title != title_hash;
        if show_now > 0 && (radio_changed || (title_changed && (show_now >= 2 || show_skip))) {
            self.shown_until_ns = now_ns.saturating_add(lifetime_ns);
        }
        self.active = true;
        self.station = station_hash;
        self.title = title_hash;
        self.source_index = source_index;
        if show_now > 0 && now_ns < self.shown_until_ns && has_title {
            self.shown_until_ns
        } else {
            0
        }
    }
}

fn fnv_continue(mut value: u64, bytes: &[u8]) -> u64 {
    for byte in bytes {
        value ^= *byte as u64;
        value = value.wrapping_mul(1099511628211);
    }
    value
}

fn fnv(bytes: &[u8]) -> u64 {
    fnv_continue(14695981039346656037, bytes)
}

/// Gameplay HUD drawn outside the modal Settings screen.
pub fn draw_hud(overlay: &Overlay) -> bool {
    std::panic::catch_unwind(|| {
        let Ok(_life) = LIFETIME.try_read() else {
            return false;
        };
        let Some(view) = snapshot_view() else {
            return false;
        };
        if view.header.active || !view.hud_allowed || overlay.width <= 0.0 || overlay.height <= 0.0
        {
            recycle_view(view);
            return false;
        }
        paint_hud(overlay, &view);
        recycle_view(view);
        true
    })
    .unwrap_or(false)
}

fn paint_hud(overlay: &Overlay, view: &View) {
    let playback = &view.playback;
    let title = bounded(&view.info.title);
    let artist = bounded(&view.info.artist);
    let lyric = bounded(&playback.lyric);
    let station = bounded(&playback.station);
    let source = bounded(&playback.source_name);
    let now_ns = backend::now();
    let station_hash = fnv(station.as_bytes());
    let title_hash = {
        let mut value = fnv(title.as_bytes());
        value ^= 0xff;
        value = value.wrapping_mul(1099511628211);
        fnv_continue(value, artist.as_bytes())
    };
    let direct_active = playback.active != 0;
    let unit = (overlay.width / 1920.0).min(overlay.height / 1080.0);
    let card_lifetime = (playback.now_seconds.max(0.5) as f64 * 1_000_000_000.0) as u64;
    let card_until = {
        let mut tracker = HUD.lock().unwrap_or_else(|e| e.into_inner());
        tracker.step(
            direct_active,
            playback.show_now,
            playback.show_skip != 0,
            station_hash,
            title_hash,
            playback.source_index,
            !title.is_empty(),
            now_ns,
            card_lifetime,
        )
    };
    if !direct_active && playback.wheel == 0 {
        return;
    }
    if card_until != 0 {
        let mut opacity = 1.0;
        let left = (card_until - now_ns) as f64 / 1_000_000_000.0;
        if left < 0.35 {
            opacity = (left / 0.35).clamp(0.0, 1.0) as f32;
        }
        let source_px = 11.0 * unit;
        let label_px = (11.0 * unit).max(8.0);
        let title_px = 21.0 * unit;
        let artist_px = 16.0 * unit;
        let source_scale = font_scale(overlay, source_px);
        let label_scale = font_scale(overlay, label_px);
        let title_scale = font_scale(overlay, title_px);
        let artist_scale = font_scale(overlay, artist_px);
        let card_w = 380.0 * unit;
        let card_h = 84.0 * unit;
        let card_x = playback.now_x * overlay.width;
        let card_y = (playback.now_y * overlay.height - card_h)
            .clamp(0.0, (overlay.height - card_h).max(0.0));
        let card_x = card_x.clamp(0.0, (overlay.width - card_w).max(0.0));
        rect(
            overlay,
            card_x,
            card_y,
            card_w,
            card_h,
            fade_colour(PANEL_TOP, opacity * 0.93),
            8.0 * unit,
        );
        rect(
            overlay,
            card_x,
            card_y,
            5.0 * unit,
            card_h,
            fade_colour(ACCENT, opacity),
            2.0 * unit,
        );
        let art = 58.0 * unit;
        crate::wheel::draw_art(
            overlay,
            card_x + 14.0 * unit,
            card_y + 13.0 * unit,
            art,
            art,
        );
        let text_x = card_x + 82.0 * unit;
        let text_w = card_w - 96.0 * unit;
        if !source.is_empty() {
            let shown_source = fit(overlay, source, source_scale, text_w.min(110.0 * unit));
            text(
                overlay,
                shown_source,
                card_x + card_w - 14.0 * unit,
                card_y + 12.0 * unit,
                source_scale,
                fade_colour(MUTED, opacity),
                2,
            );
        }
        text(
            overlay,
            "NOW PLAYING",
            text_x,
            card_y + 12.0 * unit,
            label_scale,
            fade_colour(ACCENT, opacity),
            0,
        );
        let shown_title = fit(overlay, title, title_scale, text_w);
        text(
            overlay,
            shown_title,
            text_x,
            card_y + 31.0 * unit,
            title_scale,
            fade_colour(INK, opacity),
            0,
        );
        let mut time_room = 0.0f32;
        if playback.duration > 0.0 {
            let clamped_pos = playback.position.clamp(0.0, playback.duration);
            let mut lbuf = [0u8; 16];
            let mut rbuf = [0u8; 16];
            let time_label = format!(
                "{} / {}",
                clock_seconds(clamped_pos, &mut lbuf),
                clock_seconds(playback.duration, &mut rbuf)
            );
            time_room = width(overlay, &time_label, source_scale) + 10.0 * unit;
            text(
                overlay,
                &time_label,
                card_x + card_w - 14.0 * unit,
                card_y + 54.0 * unit,
                source_scale,
                fade_colour(INK, opacity * 0.85),
                2,
            );
        }
        if !artist.is_empty() {
            let artist_room = (text_w - time_room).max(40.0 * unit);
            let shown = fit(overlay, artist, artist_scale, artist_room);
            text(
                overlay,
                shown,
                text_x,
                card_y + 52.0 * unit,
                artist_scale,
                fade_colour(MUTED, opacity),
                0,
            );
        }
        if playback.duration > 0.0 {
            progress_bar(
                overlay,
                text_x,
                card_y + card_h - 14.0 * unit,
                text_w,
                3.0 * unit,
                playback.position,
                playback.duration,
                fade_colour(ACCENT, opacity),
            );
        }
    }

    if playback.show_song_bar != 0 && playback.wheel != 0 && playback.duration > 0.0 {
        let bar_x = playback.bar_x * overlay.width;
        let bar_y = playback.bar_y * overlay.height;
        let bar_w = playback.bar_w * overlay.width;
        let bar_h = (playback.bar_h * overlay.height).max(3.0 * unit);
        let fill_color = if playback.bar_color & 0xff == 0 {
            ACCENT
        } else {
            playback.bar_color
        };
        let clamped_pos = playback.position.clamp(0.0, playback.duration);
        let frac = (clamped_pos / playback.duration).clamp(0.0, 1.0) as f32;

        // Outlined track + progress fill + playhead dot for clear contrast over bright/dark sky.
        let rim = (bar_h * 0.25).max(1.5 * unit);
        rect(
            overlay,
            bar_x - rim,
            bar_y - rim,
            bar_w + rim * 2.0,
            bar_h + rim * 2.0,
            0x161420e6,
            (bar_h + rim * 2.0) * 0.5,
        );
        progress_bar(
            overlay,
            bar_x,
            bar_y,
            bar_w,
            bar_h,
            clamped_pos,
            playback.duration,
            fill_color,
        );
        let head_x = bar_x + bar_w * frac;
        let head_y = bar_y + bar_h * 0.5;
        circle(
            overlay,
            head_x,
            head_y,
            (bar_h * 0.95).max(4.5 * unit),
            0x161420f0,
        );
        circle(
            overlay,
            head_x,
            head_y,
            (bar_h * 0.62).max(3.0 * unit),
            fill_color,
        );

        // Elapsed & total duration labels flanking the wheel progress bar (M:SS).
        if playback.bar_text > 0.0 {
            let time_px =
                (playback.bar_text * overlay.height * 0.85).clamp(13.0 * unit, 36.0 * unit);
            let time_scale = font_scale(overlay, time_px);
            let gap = (time_px * 0.5).max(8.0 * unit);
            let text_y = head_y - time_px * 0.52;
            let shadow = (1.5 * unit).max(1.0);
            let mut lbuf = [0u8; 16];
            let mut rbuf = [0u8; 16];
            let left_time = clock_seconds(clamped_pos, &mut lbuf);
            let right_time = clock_seconds(playback.duration, &mut rbuf);

            text(
                overlay,
                left_time,
                bar_x - gap + shadow,
                text_y + shadow,
                time_scale,
                0x0e0a14cc,
                2,
            );
            text(overlay, left_time, bar_x - gap, text_y, time_scale, INK, 2);
            text(
                overlay,
                right_time,
                bar_x + bar_w + gap + shadow,
                text_y + shadow,
                time_scale,
                0x0e0a14cc,
                0,
            );
            text(
                overlay,
                right_time,
                bar_x + bar_w + gap,
                text_y,
                time_scale,
                INK,
                0,
            );
        }
    }

    if direct_active && playback.show_lyrics != 0 && !lyric.is_empty() {
        let lyric_px = (playback.lyrics_size * overlay.height).max(10.0);
        let prefix_px = lyric_px * 0.86;
        let lyric_scale = font_scale(overlay, lyric_px);
        let prefix_scale = font_scale(overlay, prefix_px);
        let colour = if playback.lyrics_color & 0xff == 0 {
            0xf9f9f9e6
        } else {
            playback.lyrics_color
        };
        let room = (overlay.width - 64.0 * unit).max(40.0);
        let center_x = playback.lyrics_x * overlay.width;
        let baseline_y =
            (playback.lyrics_y * overlay.height).clamp(lyric_px, overlay.height - 4.0 * unit);
        if playback.lyrics_track != 0 && !title.is_empty() {
            let has_artist = !artist.is_empty();
            let separator = " - ";
            let title_w = width(overlay, title, prefix_scale);
            let sep_w = if has_artist {
                width(overlay, separator, prefix_scale)
            } else {
                0.0
            };
            let artist_w = if has_artist {
                width(overlay, artist, prefix_scale)
            } else {
                0.0
            };
            let ending = width(overlay, ": ", prefix_scale);
            let lyric_w = width(overlay, lyric, lyric_scale);
            let prefix_w = title_w + sep_w + artist_w + ending;
            let total = prefix_w + lyric_w;
            if total <= room {
                let min_x = 32.0 * unit;
                let max_x = (overlay.width - total - 32.0 * unit).max(min_x);
                let start = (center_x - total * 0.5).clamp(min_x, max_x);
                text(
                    overlay,
                    title,
                    start,
                    baseline_y,
                    prefix_scale,
                    0xc4afc7cc,
                    0,
                );
                let mut cursor = start + title_w;
                if has_artist {
                    text(
                        overlay,
                        separator,
                        cursor,
                        baseline_y,
                        prefix_scale,
                        0xc4afc7cc,
                        0,
                    );
                    cursor += sep_w;
                    text(
                        overlay,
                        artist,
                        cursor,
                        baseline_y,
                        prefix_scale,
                        0xc4afc7cc,
                        0,
                    );
                    cursor += artist_w;
                }
                text(
                    overlay,
                    ": ",
                    cursor,
                    baseline_y,
                    prefix_scale,
                    0xc4afc7cc,
                    0,
                );
                cursor += ending;
                text(overlay, lyric, cursor, baseline_y, lyric_scale, colour, 0);
            } else {
                let available = (room - prefix_w.min(room * 0.35)).max(40.0);
                let shown = fit(overlay, lyric, lyric_scale, available);
                let shown_w = width(overlay, shown, lyric_scale);
                let min_x = 32.0 * unit;
                let max_x = (overlay.width - shown_w - 32.0 * unit).max(min_x);
                let x = (center_x - shown_w * 0.5).clamp(min_x, max_x);
                text(overlay, shown, x, baseline_y, lyric_scale, colour, 0);
            }
        } else {
            let shown = fit(overlay, lyric, lyric_scale, room);
            let shown_w = width(overlay, shown, lyric_scale);
            let min_x = 32.0 * unit;
            let max_x = (overlay.width - shown_w - 32.0 * unit).max(min_x);
            let x = (center_x - shown_w * 0.5).clamp(min_x, max_x);
            text(overlay, shown, x, baseline_y, lyric_scale, colour, 0);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn track(index: i32, title: &str, artist: &str) -> TrackRow {
        let mut row = TrackRow {
            index,
            duration: 180.0,
            ..TrackRow::default()
        };
        let tb = title.as_bytes();
        row.title[..tb.len()].copy_from_slice(tb);
        let ab = artist.as_bytes();
        row.artist[..ab.len()].copy_from_slice(ab);
        row
    }

    #[test]
    fn slider_snap_and_clamping_respect_step_and_bounds() {
        let bar = HitRect {
            x: 100.0,
            y: 0.0,
            w: 200.0,
            h: 20.0,
        };
        assert_eq!(slider_value_from_x(bar, 50.0, 100, 5), 0);
        assert_eq!(slider_value_from_x(bar, 350.0, 100, 5), 100);
        assert_eq!(slider_value_from_x(bar, 200.0, 100, 5), 50);
        assert_eq!(slider_value_from_x(bar, 146.0, 8000, 500), 2000);
    }

    #[test]
    fn clock_seconds_formats_compact_music_timestamps() {
        let mut buf = [0u8; 16];
        assert_eq!(clock_seconds(0.0, &mut buf), "0:00");
        assert_eq!(clock_seconds(42.9, &mut buf), "0:42");
        assert_eq!(clock_seconds(195.0, &mut buf), "3:15");
        assert_eq!(clock_seconds(605.0, &mut buf), "10:05");
        assert_eq!(clock_seconds(3725.0, &mut buf), "1:02:05");
    }

    #[test]
    fn queue_filter_matches_title_and_artist_case_insensitively() {
        let rows = vec![
            track(0, "Midnight City", "M83"),
            track(1, "Blinding Lights", "The Weeknd"),
            track(2, "Nightcall", "Kavinsky"),
        ];
        assert_eq!(filter_tracks(&rows, ""), vec![0, 1, 2]);
        assert_eq!(filter_tracks(&rows, "night"), vec![0, 2]);
        assert_eq!(filter_tracks(&rows, "WEEKND"), vec![1]);
        assert_eq!(filter_tracks(&rows, "nonexistent"), Vec::<usize>::new());
    }

    #[test]
    fn hud_now_playing_requires_direct_listening_and_debounces_brief_flicker() {
        let mut hud = HudTracker::default();
        let life = 4_000_000_000u64;
        let s1 = fnv(b"Custom");
        let t1 = fnv(b"Song A");
        let t2 = fnv(b"Song B");

        // On foot / interior / parked car outside (active == false): never shows.
        assert_eq!(
            hud.step(false, 1, false, s1, t1, 1, true, 1_000_000_000, life),
            0
        );
        assert_eq!(
            hud.step(false, 2, true, s1, t2, 1, true, 2_000_000_000, life),
            0
        );

        // Entering car on Custom: shows once for lifetime.
        let until = hud.step(true, 1, false, s1, t1, 1, true, 10_000_000_000, life);
        assert_eq!(until, 14_000_000_000);

        // After card fades out, a 100 ms blip while driving must NOT re-trigger the popup.
        assert_eq!(
            hud.step(true, 1, false, s1, t1, 1, true, 15_000_000_000, life),
            0
        );
        assert_eq!(
            hud.step(false, 1, false, s1, t1, 1, true, 15_050_000_000, life),
            0
        );
        assert_eq!(
            hud.step(true, 1, false, s1, t1, 1, true, 15_150_000_000, life),
            0
        );

        // Exiting car for >= 250 ms hides immediately and re-arms for next vehicle entry.
        assert_eq!(
            hud.step(false, 1, false, s1, t1, 1, true, 20_000_000_000, life),
            0
        );
        assert_eq!(
            hud.step(false, 1, false, s1, t1, 1, true, 20_300_000_000, life),
            0
        );
        assert_eq!(
            hud.step(true, 1, false, s1, t1, 1, true, 25_000_000_000, life),
            29_000_000_000
        );

        // In mode 1, passive track rollover does not pop up, but skip does.
        assert_eq!(
            hud.step(true, 1, false, s1, t2, 1, true, 30_000_000_000, life),
            0
        );
        assert_eq!(
            hud.step(true, 1, true, s1, t1, 1, true, 31_000_000_000, life),
            35_000_000_000
        );

        // In mode 2, every song change pops up while directly listening, but not on foot.
        assert_eq!(
            hud.step(true, 2, false, s1, t2, 1, true, 36_000_000_000, life),
            40_000_000_000
        );
        assert_eq!(
            hud.step(false, 2, false, s1, t2, 1, true, 37_000_000_000, life),
            0
        );
    }

    #[test]
    fn fit_with_terminates_cleanly_on_multibyte_utf8_boundaries() {
        let by_chars = |s: &str| s.chars().count() as f32 * 10.0;
        // Exact regression counterexample that previously looped infinitely:
        assert_eq!(fit_with("aé", 15.0, by_chars), "a");
        assert_eq!(fit_with("aé", 20.0, by_chars), "aé");
        assert_eq!(fit_with("é", 5.0, by_chars), "");
        assert_eq!(fit_with("é", 10.0, by_chars), "é");
        assert_eq!(fit_with("Track — 日本語", 95.0, by_chars), "Track — 日");
        assert_eq!(fit_with("Track — 日本語", 105.0, by_chars), "Track — 日本");
        assert_eq!(fit_with("😀🎵a", 15.0, by_chars), "😀");
        assert_eq!(fit_with("😀🎵a", 25.0, by_chars), "😀🎵");
        assert_eq!(fit_with("😀🎵a", 0.0, by_chars), "");
        assert_eq!(fit_with("", 50.0, by_chars), "");
    }
}
