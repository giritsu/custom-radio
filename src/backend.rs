// SPDX-License-Identifier: GPL-3.0-or-later
use std::ffi::{c_char, c_void};
#[repr(C)]
#[derive(Clone, Copy, Default, Debug)]
pub struct Vec3 {
    pub x: f32,
    pub y: f32,
    pub z: f32,
}
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct State {
    pub size: u32,
    pub abi: u32,
    pub flags: u32,
    pub reserved: u32,
    pub timestamp_ns: u64,
    pub source: Vec3,
    pub listener: Vec3,
    pub camera: Vec3,
    pub camera_right: Vec3,
    pub receiver_volume: f32,
    pub radio_volume: f32,
}
pub const VALID: u32 = 1;
pub const SELECTED: u32 = 2;
pub const POWERED: u32 = 4;
pub const PAUSED: u32 = 8;
pub const INTERIOR: u32 = 16;
pub const DIALOGUE: u32 = 128;
pub const CINEMATIC: u32 = 256;
pub const FOCUSED: u32 = 512;
pub const WHEEL: u32 = 1024;
pub const SPEAKER: u32 = 2048;
// Rust-side only: a non-radio quick-select wheel or paused game overlay is up, so the
// gameplay HUD (now playing card, song bar, lyrics) must not paint over it. C++ ignores it.
pub const HUD_BLOCKED: u32 = 4096;
pub const CALL: u32 = 8192;
// UI power follows the selected game receiver, not Spotify's transport status.
pub fn radio_on(flags: u32) -> bool {
    flags & (VALID | SELECTED | POWERED) == VALID | SELECTED | POWERED
}
impl State {
    pub fn new() -> Self {
        Self {
            size: size_of::<Self>() as u32,
            abi: 2,
            timestamp_ns: now(),
            receiver_volume: 1.,
            radio_volume: 1.,
            ..Self::default()
        }
    }
}
#[repr(C)]
#[derive(Clone)]
pub struct Info {
    pub size: u32,
    pub abi: u32,
    pub title: [u8; 512],
    pub artist: [u8; 512],
    pub status: [u8; 256],
    pub captured: u64,
    pub rendered: u64,
    pub underruns: u64,
    pub overruns: u64,
    pub routed: u32,
    pub playing: u32,
    pub artwork_revision: u64,
    pub source_media: u32,
}
impl Default for Info {
    fn default() -> Self {
        Self {
            size: size_of::<Self>() as u32,
            abi: 2,
            title: [0; 512],
            artist: [0; 512],
            status: [0; 256],
            captured: 0,
            rendered: 0,
            underruns: 0,
            overruns: 0,
            routed: 0,
            playing: 0,
            artwork_revision: 0,
            source_media: 0,
        }
    }
}
#[allow(dead_code)]
#[repr(C)]
#[derive(Default)]
pub struct PersonalInput {
    pub now_ms: u64,
    pub label_at: u64,
    pub prompt_at: u64,
    pub flags: u32,
    pub shortcut: u32,
    pub station: u32,
    pub prompt: u32,
    pub volume: u32,
    pub style_off: u32,
}
#[allow(dead_code)]
unsafe extern "C" {
    pub fn spotify_radio_create(
        data: *const c_char,
        output: *const crate::audio::Output,
        error: *mut c_char,
        size: u32,
    ) -> *mut c_void;
    pub fn spotify_radio_publish(runtime: *mut c_void, state: *const State) -> i32;
    pub fn spotify_radio_command(runtime: *mut c_void, command: u32) -> i32;
    pub fn spotify_radio_info(runtime: *mut c_void, info: *mut Info) -> i32;
    #[link_name = "radio_adapter_artwork"]
    pub fn spotify_radio_artwork(
        runtime: *mut c_void,
        revision: u64,
        bytes: *mut u8,
        capacity: usize,
    ) -> usize;
    #[link_name = "radio_adapter_artwork_rgba"]
    pub fn spotify_radio_artwork_rgba(
        runtime: *mut c_void,
        revision: u64,
        bytes: *mut u8,
        capacity: usize,
        width: *mut u32,
        height: *mut u32,
    ) -> usize;
    pub fn spotify_radio_destroy(runtime: *mut c_void);
    pub fn spotify_radio_now() -> u64;
    pub fn sr_personal_create() -> *mut c_void;
    pub fn sr_personal_destroy(p: *mut c_void);
    pub fn sr_personal_step(p: *mut c_void, input: *const PersonalInput, state: *mut State);
}
pub fn now() -> u64 {
    unsafe { spotify_radio_now() }
}

unsafe extern "C" {
    fn radio_adapter_publish(runtime: *mut c_void, state: *const State) -> i32;
    fn radio_adapter_info(runtime: *mut c_void, info: *mut Info) -> i32;
    fn radio_adapter_command(runtime: *mut c_void, command: u32) -> i32;
    fn radio_logging_enabled() -> i32;
}
pub fn logging_enabled() -> bool {
    unsafe { radio_logging_enabled() != 0 }
}
pub fn publish(runtime: usize, state: &State) {
    unsafe { radio_adapter_publish(runtime as *mut _, state) };
}
pub fn info(runtime: usize) -> Info {
    let mut info = Info::default();
    unsafe { radio_adapter_info(runtime as *mut _, &mut info) };
    info
}
pub fn command(runtime: usize, cmd: u32) -> i32 {
    unsafe { radio_adapter_command(runtime as *mut _, cmd) }
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MenuHeader {
    pub revision: u32,
    pub tab: i32,
    pub row_count: u32,
    pub active: bool,
    pub typing: bool,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct PlaybackInfo {
    pub position: f64,
    pub duration: f64,
    pub active: u32,
    pub playing: u32,
    pub paused: u32,
    pub source_index: u32,
    pub source_count: u32,
    pub show_now: u32,
    pub show_skip: u32,
    pub show_lyrics: u32,
    pub show_song_bar: u32,
    pub lyrics_track: u32,
    pub wheel: u32,
    pub now_seconds: f32,
    pub now_x: f32,
    pub now_y: f32,
    pub lyrics_x: f32,
    pub lyrics_y: f32,
    pub lyrics_size: f32,
    pub bar_x: f32,
    pub bar_y: f32,
    pub bar_w: f32,
    pub bar_h: f32,
    pub bar_text: f32,
    pub bar_color: u32,
    pub lyrics_color: u32,
    pub world_mode: i32,
    pub world_share: i32,
    pub car_share: i32,
    pub place_share: i32,
    pub place_music: u32,
    pub wheel_cover: u32,
    pub double_tap: u32,
    pub club_lights: u32,
    pub app_source: u32,
    pub app_yours: u32,
    pub place_keep: [u8; 128],
    pub station: [u8; 256],
    pub active_station: [u8; 256],
    pub source_name: [u8; 256],
    pub lyric: [u8; 1024],
    pub custom_logo: [u8; 128],
    pub custom_logo_base: [u8; 128],
    pub extra_count: u32,
    pub extra_hashes: [u32; 90],
    pub extra_names: [[u8; 64]; 90],
    pub extra_logos: [[u8; 24]; 90],
    pub double_tap_hash: u32,
    pub double_tap_index: u32,
    pub show_custom: u32,
    pub separate_stations: u32,
    pub extra_objects: [u64; 90],
    pub extra_world_modes: [u32; 90],
    pub extra_world_shares: [i32; 90],
    pub extra_world_ready: [u32; 90],
    pub active_station_index: u32,
}
impl Default for PlaybackInfo {
    fn default() -> Self {
        Self {
            position: 0.0,
            duration: 0.0,
            active: 0,
            playing: 0,
            paused: 0,
            source_index: 0,
            source_count: 0,
            show_now: 0,
            show_skip: 0,
            show_lyrics: 0,
            show_song_bar: 0,
            lyrics_track: 0,
            wheel: 0,
            now_seconds: 0.0,
            now_x: 0.0,
            now_y: 0.0,
            lyrics_x: 0.0,
            lyrics_y: 0.0,
            lyrics_size: 0.0,
            bar_x: 0.0,
            bar_y: 0.0,
            bar_w: 0.0,
            bar_h: 0.0,
            bar_text: 0.025,
            bar_color: 0,
            lyrics_color: 0,
            world_mode: 0,
            world_share: 0,
            car_share: -1,
            place_share: -1,
            place_music: 0,
            wheel_cover: 1,
            double_tap: 1,
            club_lights: 0,
            app_source: 0,
            app_yours: 0,
            place_keep: [0; 128],
            station: [0; 256],
            active_station: [0; 256],
            source_name: [0; 256],
            lyric: [0; 1024],
            custom_logo: [0; 128],
            custom_logo_base: [0; 128],
            extra_count: 0,
            extra_hashes: [0; 90],
            extra_names: [[0; 64]; 90],
            extra_logos: [[0; 24]; 90],
            double_tap_hash: 0,
            double_tap_index: 0,
            show_custom: 1,
            separate_stations: 0,
            extra_objects: [0; 90],
            extra_world_modes: [1; 90],
            extra_world_shares: [-1; 90],
            extra_world_ready: [0; 90],
            active_station_index: 0,
        }
    }
}
pub const CMD_NEXT: u32 = 1;
pub const CMD_PREVIOUS: u32 = 2;
pub const CMD_TOGGLE: u32 = 3;

#[repr(C)]
#[derive(Clone)]
pub struct MenuRow {
    pub kind: u32,
    pub current: u32,
    pub maximum: u32,
    pub minimum: u32,
    pub step: u32,
    pub flags: u32,
    pub token: u32,
    pub slot: u64,
    pub enabled: bool,
    pub section: [u8; 64],
    pub label: [u8; 128],
    pub value: [u8; 256],
    pub help: [u8; 256],
}
impl Default for MenuRow {
    fn default() -> Self {
        Self {
            kind: 0,
            current: 0,
            maximum: 0,
            minimum: 0,
            step: 0,
            flags: 0,
            token: 0,
            slot: 0,
            enabled: false,
            section: [0; 64],
            label: [0; 128],
            value: [0; 256],
            help: [0; 256],
        }
    }
}

pub const TRACKS_MEDIA_APP: u32 = 1;
pub const TRACKS_STREAM: u32 = 2;
pub const TRACKS_LOADING: u32 = 4;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct TrackListHeader {
    pub station: i32,
    pub current_index: i32,
    pub total: u32,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone)]
pub struct TrackRow {
    pub index: i32,
    pub duration: f32,
    pub title: [u8; 192],
    pub artist: [u8; 128],
}
impl Default for TrackRow {
    fn default() -> Self {
        Self {
            index: 0,
            duration: 0.0,
            title: [0; 192],
            artist: [0; 128],
        }
    }
}

unsafe extern "C" {
    fn radio_adapter_input(runtime: *mut c_void, packet: *const crate::input::Packet, flags: u32);
    fn radio_adapter_playback(runtime: *mut c_void, playback: *mut PlaybackInfo) -> i32;
    fn radio_adapter_station(runtime: *mut c_void) -> u64;
    fn radio_adapter_menu_header(runtime: *mut c_void) -> MenuHeader;
    fn radio_adapter_menu_rows(runtime: *mut c_void, rows: *mut MenuRow, capacity: usize) -> usize;
    fn radio_adapter_menu_open(runtime: *mut c_void, active: i32);
    fn radio_adapter_menu_tab(runtime: *mut c_void, tab: i32);
    fn radio_adapter_menu_focus(runtime: *mut c_void, pane_index: u32);
    fn radio_adapter_menu_action(
        runtime: *mut c_void,
        row: u32,
        value: i32,
        token: u32,
        command: i32,
    );
    fn radio_adapter_seek(runtime: *mut c_void, delta_ms: i32);
    fn radio_adapter_tracks(
        runtime: *mut c_void,
        rows: *mut TrackRow,
        capacity: usize,
        header: *mut TrackListHeader,
    ) -> usize;
    fn radio_adapter_jump_track(runtime: *mut c_void, station: i32, index: i32) -> i32;
    fn radio_adapter_station_count(runtime: *mut c_void) -> usize;
    fn radio_adapter_station_entry(
        runtime: *mut c_void,
        index: usize,
        hash: *mut u32,
        station: *mut u64,
        settings: *mut u64,
    );
}
#[repr(C)]
#[derive(Clone, Copy, Default, Debug)]
pub struct StationEntry {
    pub hash: u32,
    pub station: u64,
    pub settings: u64,
}
/// Live controller clones (Custom first, then separate wheel stations): hash, station object, settings.
pub fn stations_into(runtime: usize, out: &mut [StationEntry]) -> usize {
    let count = unsafe { radio_adapter_station_count(runtime as *mut _) }.min(out.len());
    for (index, entry) in out.iter_mut().enumerate().take(count) {
        *entry = StationEntry::default();
        unsafe {
            radio_adapter_station_entry(
                runtime as *mut _,
                index,
                &mut entry.hash,
                &mut entry.station,
                &mut entry.settings,
            )
        };
    }
    count
}

pub fn input(runtime: usize, packet: &crate::input::Packet, flags: u32) {
    unsafe { radio_adapter_input(runtime as *mut _, packet, flags) }
}

pub fn playback(runtime: usize) -> PlaybackInfo {
    let mut playback = PlaybackInfo::default();
    unsafe { radio_adapter_playback(runtime as *mut _, &mut playback) };
    playback
}

pub fn station(runtime: usize) -> u64 {
    unsafe { radio_adapter_station(runtime as *mut _) }
}

pub fn menu_header(runtime: usize) -> MenuHeader {
    unsafe { radio_adapter_menu_header(runtime as *mut _) }
}

/// Copies only the rows returned by the bounded native snapshot call.
pub fn menu_rows(runtime: usize, rows: &mut [MenuRow]) -> usize {
    if rows.is_empty() {
        return 0;
    }
    unsafe { radio_adapter_menu_rows(runtime as *mut _, rows.as_mut_ptr(), rows.len()) }
        .min(rows.len())
}

pub fn menu_open(runtime: usize, active: bool) {
    unsafe { radio_adapter_menu_open(runtime as *mut _, active.into()) }
}

pub fn menu_tab(runtime: usize, tab: i32) {
    unsafe { radio_adapter_menu_tab(runtime as *mut _, tab) }
}

pub fn menu_focus(runtime: usize, pane_index: u32) {
    unsafe { radio_adapter_menu_focus(runtime as *mut _, pane_index) }
}

pub fn menu_action(runtime: usize, row: u32, value: i32, token: u32, command: i32) {
    unsafe { radio_adapter_menu_action(runtime as *mut _, row, value, token, command) }
}

pub fn seek(runtime: usize, delta_ms: i32) {
    unsafe { radio_adapter_seek(runtime as *mut _, delta_ms) }
}

pub fn tracks(runtime: usize, rows: &mut [TrackRow]) -> (TrackListHeader, usize) {
    let mut header = TrackListHeader::default();
    if rows.is_empty() {
        unsafe { radio_adapter_tracks(runtime as *mut _, std::ptr::null_mut(), 0, &mut header) };
        return (header, 0);
    }
    let count = unsafe {
        radio_adapter_tracks(
            runtime as *mut _,
            rows.as_mut_ptr(),
            rows.len(),
            &mut header,
        )
    }
    .min(rows.len());
    (header, count)
}

pub fn jump_track(runtime: usize, station: i32, index: i32) -> bool {
    unsafe { radio_adapter_jump_track(runtime as *mut _, station, index) == 0 }
}
