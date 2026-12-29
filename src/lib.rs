mod audio;
mod backend;
mod beat_lights;
mod double_tap;
mod entry;
mod input;
mod menu;
mod meta;
mod metadata;
mod monitor;
mod radio_objects;
mod services;
mod station_label;
#[cfg(test)]
mod tests;
mod wheel;
mod wheel_window;
mod world_mix;

unsafe extern "C" {
    fn youtube_set_host_programs(context: usize, run: usize);
}
pub use services::SERVICES;
pub mod title {
    pub use crate::{HOOK_GATE, STATION_KEY, WKTT_KEY};
}
pub const STATION_KEY: u32 = 0xF60CF1EA;
pub const WKTT_KEY: u32 = 0x8AA15692;
pub static HOOK_GATE: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
use audio::Audio;
use backend::{
    CALL, CINEMATIC, DIALOGUE, FOCUSED, INTERIOR, PAUSED, POWERED, SELECTED, State, VALID, Vec3, now,
};
use pengvin_mod::{hooks::Hooks, overlay::Overlay};
use services::{LIFETIME, Services};
use std::{
    ffi::{CStr, c_char, c_void},
    sync::Mutex,
};

const MOD_INFO: &[u8] = br#"{"name":"Custom Radio","author":"kunaiss & giritsu","version":"2.1.0","description":"GTA VI Custom Radio Station, ported natively to PengVIn: local music, custom covers, shuffle/repeat, in-car/world radio. F2 opens the full native Settings screen. Uses ffmpeg for local music decoding."}"#;
#[used]
#[unsafe(link_section = ".pengvin.mod")]
static MOD_METADATA: [u8; MOD_INFO.len()] = {
    let mut bytes = [0; MOD_INFO.len()];
    let mut i = 0;
    while i < bytes.len() {
        bytes[i] = MOD_INFO[i];
        i += 1;
    }
    bytes
};

#[repr(C)]
struct NativeBlock {
    context: usize,
    base: u64,
    native: unsafe extern "C" fn(usize, u64, *const u64, usize, *mut u64) -> u64,
    call: unsafe extern "C" fn(usize, u64, *const u64, usize, *mut u64) -> u64,
    read: unsafe extern "C" fn(usize, u64, *mut u8, usize) -> bool,
    write: unsafe extern "C" fn(usize, u64, *const u8, usize) -> bool,
    log: unsafe extern "C" fn(usize, *const c_char, usize),
    resolve: unsafe extern "C" fn(usize, *const c_char, usize) -> u64,
    objects: unsafe extern "C" fn(usize, *mut u64, usize) -> usize,
}
#[repr(C)]
#[derive(Clone, Copy, Default)]
struct RadioSource {
    valid: u32,
    selected: u32,
    powered: u32,
    interior: u32,
    lo: u64,
    hi: u64,
    x: f32,
    y: f32,
    z: f32,
    gain: f32,
    kind: u32,
    no_radio_vehicle: u32,
    station_index: u32,
}
unsafe extern "C" {
    fn radio_adapter_create(
        data: *const c_char,
        output: *const audio::Output,
        engine: *const audio::EngineOutput,
        block: *const NativeBlock,
        error: *mut c_char,
        error_size: u32,
        wheel_room: u32,
    ) -> *mut c_void;
    fn radio_adapter_tick(handle: *mut c_void, block: *const NativeBlock, source: *mut RadioSource);
    fn radio_adapter_vehicle(handle: *mut c_void, source: *const RadioSource);
    fn radio_adapter_destroy(handle: *mut c_void);
}
struct Controller {
    audio: Box<Audio>,
    backend: usize,
    monitor: Option<monitor::Monitor>,
    camera: [f32; 16],
    camera_ok: bool,
    ped: u64,
    coords: u64,
    ped_on_foot: u64,
    cinematic: u64,
    dialogue: u64,
    phone_task: u64,
    phone_active: u64,
    stopped: bool,
}
static CONTROLLER: Mutex<Option<Controller>> = Mutex::new(None);
static INITIALIZING: Mutex<()> = Mutex::new(());
unsafe extern "C" fn call_native(
    ctx: usize,
    hash: u64,
    args: *const u64,
    len: usize,
    out: *mut u64,
) -> u64 {
    let Ok(_life) = LIFETIME.try_read() else {
        return u64::MAX;
    };
    let Some(s) = services::get() else {
        return u64::MAX;
    };
    let args = if len == 0 {
        &[] as &[u64]
    } else {
        unsafe { std::slice::from_raw_parts(args, len) }
    };
    let _ = ctx;
    s.native(hash, args).map_or(u64::MAX, |value| {
        let first = value.first().copied().unwrap_or(0);
        if !out.is_null() {
            for (index, item) in value.iter().take(4).copied().enumerate() {
                unsafe { *out.add(index) = item };
            }
        }
        first
    })
}
unsafe extern "C" fn call_title(
    _: usize,
    target: u64,
    args: *const u64,
    len: usize,
    out: *mut u64,
) -> u64 {
    let Ok(_life) = LIFETIME.try_read() else {
        return u64::MAX;
    };
    let Some(s) = services::get() else {
        return u64::MAX;
    };
    let args = if len == 0 {
        &[] as &[u64]
    } else {
        unsafe { std::slice::from_raw_parts(args, len) }
    };
    let target = if target >= s.host.base as u64 {
        target
    } else {
        s.host.base as u64 + target
    } as usize;
    let mut result = 0;
    let mut signal = 0;
    unsafe {
        (s.memory.call_win64)(
            target as usize,
            args.as_ptr(),
            args.len(),
            &mut result,
            &mut signal,
        )
    }
    .then(|| {
        if !out.is_null() {
            unsafe { *out = result };
        }
        result
    })
    .unwrap_or(u64::MAX)
}
unsafe extern "C" fn read_title(_: usize, address: u64, out: *mut u8, size: usize) -> bool {
    let Some(s) = services::get() else {
        return false;
    };
    if out.is_null() {
        return false;
    }
    s.read(address as usize, unsafe {
        std::slice::from_raw_parts_mut(out, size)
    })
}
unsafe extern "C" fn write_title(_: usize, address: u64, input: *const u8, size: usize) -> bool {
    let Some(s) = services::get() else {
        return false;
    };
    if input.is_null() {
        return false;
    }
    unsafe { (s.memory.write)(address as usize, input, size) }
}
unsafe extern "C" fn resolve_native(_: usize, name: *const c_char, len: usize) -> u64 {
    let Some(s) = services::get() else { return 0 };
    if name.is_null() {
        return 0;
    }
    let bytes = unsafe { std::slice::from_raw_parts(name.cast::<u8>(), len) };
    std::str::from_utf8(bytes).map_or(0, |text| s.native_hash(text))
}
unsafe extern "C" fn list_objects(_: usize, out: *mut u64, capacity: usize) -> usize {
    let objects = radio_objects::list();
    let count = objects.len().min(capacity);
    for (index, entity) in objects.into_iter().take(count).enumerate() {
        unsafe {
            out.add(index * 2).write(entity[0]);
            out.add(index * 2 + 1).write(entity[1]);
        }
    }
    count
}
unsafe extern "C" fn log_native(_: usize, text: *const c_char, len: usize) {
    if !entry::logging_enabled() || text.is_null() {
        return;
    };
    let text = unsafe { std::slice::from_raw_parts(text.cast(), len) };
    let Ok(message) = std::str::from_utf8(text) else {
        return;
    };
    if let Some(s) = services::get() {
        s.host.log(&format!("Custom Radio: {message}"));
    }
}
fn block(s: &Services) -> NativeBlock {
    NativeBlock {
        context: 0,
        base: s.host.base as u64,
        native: call_native,
        call: call_title,
        read: read_title,
        write: write_title,
        log: log_native,
        resolve: resolve_native,
        objects: list_objects,
    }
}
fn vec(s: &Services, hash: u64, ped: [u64; 2]) -> Option<Vec3> {
    let result = s.native(hash, &[ped[0], ped[1], 1])?;
    Some(Vec3 {
        x: f32::from_bits(result[0] as u32),
        y: f32::from_bits((result[0] >> 32) as u32),
        z: f32::from_bits(result[1] as u32),
    })
}
fn sample(s: &Services, c: &mut Controller, source: RadioSource) -> Option<State> {
    if source.valid == 0 {
        return None;
    }
    let p = s.native(c.ped, &[])?;
    let listener = vec(s, c.coords, [p[0], p[1]])?;
    #[repr(C, align(16))]
    struct Camera([f32; 16]);
    let mut camera = Camera(c.camera);
    let mut signal = 0;
    let target = s.host.base + 0x520bd90;
    let args = [camera.0.as_mut_ptr() as u64];
    if unsafe { (s.memory.call_win64)(target, args.as_ptr(), 1, std::ptr::null_mut(), &mut signal) }
    {
        c.camera = camera.0;
        c.camera_ok = true;
    }
    let mut flags = VALID
        | if source.selected != 0 { SELECTED } else { 0 }
        | if source.powered != 0 { POWERED } else { 0 }
        | if source.interior != 0 { INTERIOR } else { 0 }
        | if source.kind == 2 {
            backend::SPEAKER
        } else {
            0
        }
        | if s.window_focused() { FOCUSED } else { 0 };
    let (radio_wheel, other_wheel) = wheel_state(s);
    if radio_wheel {
        flags |= backend::WHEEL;
    }
    if other_wheel {
        flags |= backend::HUD_BLOCKED;
    }
    if s.paused()? {
        flags |= PAUSED
    }
    if c.cinematic != 0
        && s.native(c.cinematic, &[])
            .is_some_and(|result| result[0] & 255 != 0)
    {
        flags |= CINEMATIC
    }
    if c.dialogue != 0
        && s.native(c.dialogue, &[])
            .is_some_and(|result| result[0] & 255 != 0)
    {
        flags |= DIALOGUE
    }
    let phone_in_use = |hash: u64| {
        hash != 0
            && s.native(hash, &[p[0]])
                .is_some_and(|result| result[0] & 255 != 0)
    };
    if phone_in_use(c.phone_task) || phone_in_use(c.phone_active) {
        flags |= CALL;
    }
    Some(State {
        source: Vec3 {
            x: source.x,
            y: source.y,
            z: source.z,
        },
        listener,
        camera: Vec3 {
            x: c.camera[12],
            y: c.camera[13],
            z: c.camera[14],
        },
        camera_right: Vec3 {
            x: c.camera[0],
            y: c.camera[1],
            z: c.camera[2],
        },
        flags,
        reserved: source.station_index,
        receiver_volume: source.gain,
        radio_volume: s.radio_volume()?,
        timestamp_ns: now(),
        ..State::new()
    })
}
fn wheel_state(s: &Services) -> (bool, bool) {
    let quick = s.call(0x12ac20, &[]).is_some_and(|value| value & 255 != 0);
    // The visible radio carousel is the reliable radio-wheel signal even while the
    // radio is off (song queries stop then); weapon/item loadouts keep it hidden.
    let radio = quick && wheel::tile_visible(s);
    (radio, quick && !radio)
}
fn observed_flags(s: &Services) -> u32 {
    let mut flags = if s.window_focused() { FOCUSED } else { 0 };
    if s.paused().unwrap_or(false) {
        flags |= PAUSED;
    }
    let (radio_wheel, other_wheel) = wheel_state(s);
    if radio_wheel {
        flags |= backend::WHEEL;
    }
    if other_wheel {
        flags |= backend::HUD_BLOCKED;
    }
    flags
}

fn cstr_field(bytes: &[u8]) -> &str {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    std::str::from_utf8(&bytes[..end]).unwrap_or("")
}

fn sync_appearance(playback: &backend::PlaybackInfo) {
    let station = cstr_field(&playback.station);
    if !station.is_empty() {
        station_label::set_name(station);
    }
    let active = cstr_field(&playback.active_station);
    metadata::set_station_name(if active.is_empty() { station } else { active });
    let count = (playback.extra_count as usize).min(playback.extra_hashes.len());
    for index in 0..count {
        let hash = playback.extra_hashes[index];
        if hash != 0 {
            station_label::set_station_name(hash, cstr_field(&playback.extra_names[index]));
        }
    }
    wheel::sync_custom_logo(cstr_field(&playback.custom_logo));
    let logo_count = (playback.extra_count as usize).min(playback.extra_logos.len());
    wheel::sync_station_logos(
        cstr_field(&playback.custom_logo_base),
        &playback.extra_logos[..logo_count],
        playback.show_custom != 0,
    );
    wheel::set_active_station(playback.active_station_index, playback.show_custom != 0);
    wheel::set_wheel_cover_mode(playback.wheel_cover);
}

fn process_input(
    s: &Services,
    runtime: usize,
    flags: u32,
    source: Option<&RadioSource>,
) -> (backend::Info, backend::PlaybackInfo) {
    let before = backend::menu_header(runtime);
    let mut snapshot = input::sample(s, menu::wants_text(before.typing));
    match snapshot.menu_request {
        input::MenuRequest::Toggle => backend::menu_open(runtime, !before.active),
        input::MenuRequest::Open => {
            if !before.active {
                backend::menu_open(runtime, true);
            }
        }
        input::MenuRequest::None => {}
    }
    let after_toggle = backend::menu_header(runtime);
    let skip_native = menu::pre_input(runtime, s, after_toggle, &mut snapshot);
    if !skip_native {
        backend::input(runtime, snapshot.packet(), flags);
    }
    let info = backend::info(runtime);
    let playback = backend::playback(runtime);
    sync_appearance(&playback);
    double_tap::tick(
        s,
        &snapshot,
        flags,
        source,
        after_toggle.active,
        playback.double_tap != 0,
        playback.double_tap_hash as u64,
        playback.double_tap_index,
    );
    let header = menu::update(
        runtime,
        &info,
        playback,
        flags & (PAUSED | backend::HUD_BLOCKED) == 0,
    );
    menu::capture(s, header);
    (info, playback)
}

pub(crate) fn draw(overlay: &Overlay) {
    if !menu::draw(overlay) {
        wheel::draw(overlay);
        menu::draw_hud(overlay);
    }
}

pub(crate) fn tick(_frame: u32, _dt: f64, player: bool) {
    let Some(_life) = services::hook_guard() else {
        return;
    };
    let Ok(mut guard) = CONTROLLER.try_lock() else {
        return;
    };
    let Some(c) = guard.as_mut() else { return };
    if c.stopped {
        return;
    }
    let Some(s) = services::get() else { return };
    entry::set_logging(backend::logging_enabled());
    if !player || s.script_thread() == 0 {
        backend::publish(c.backend, &State::new());
        let (info, playback) = process_input(s, c.backend, observed_flags(s), None);
        world_mix::sync_playback(c.backend as *mut c_void, &playback);
        beat_lights::sync_playback(&playback);
        wheel::publish(c.backend as *mut _, Some(&info), 0);
        metadata::publish(Some(info), 0);
        return;
    }
    let mut source = RadioSource::default();
    unsafe { radio_adapter_tick(c.backend as *mut _, &block(s), &mut source) };
    unsafe { radio_adapter_vehicle(c.backend as *mut _, &source) };
    {
        let mut entries = [backend::StationEntry::default(); 90];
        let count = backend::stations_into(c.backend as usize, &mut entries);
        let mut pairs = [(0u32, 0usize); 90];
        let mut objects = [0u64; 90];
        let mut object_count = 0usize;
        for index in 0..count {
            pairs[index] = (entries[index].hash, entries[index].settings as usize);
            if entries[index].station != 0 && object_count < objects.len() {
                objects[object_count] = entries[index].station;
                object_count += 1;
            }
        }
        meta::set_station_entries(&pairs[..count]);
        beat_lights::sync_stations(&objects[..object_count]);
    }
    let Some(state) = sample(s, c, source) else {
        backend::publish(c.backend, &State::new());
        let (info, playback) = process_input(s, c.backend, observed_flags(s), None);
        world_mix::sync_playback(c.backend as *mut c_void, &playback);
        beat_lights::sync_playback(&playback);
        wheel::publish(c.backend as *mut _, Some(&info), 0);
        metadata::publish(Some(info), 0);
        return;
    };
    backend::publish(c.backend, &state);
    let (info, playback) = process_input(s, c.backend, state.flags, Some(&source));
    world_mix::sync_playback(c.backend as *mut c_void, &playback);
    beat_lights::sync_playback(&playback);
    if let Some(ped) = s.native(c.ped, &[]) {
        let on_foot = source.no_radio_vehicle != 0
            || s.native(c.ped_on_foot, &[ped[0], ped[1]])
                .is_some_and(|result| result[0] & 255 != 0);
        metadata::set_on_foot(on_foot);
    }
    wheel::publish(c.backend as *mut _, Some(&info), state.flags);
    metadata::publish(Some(info), state.flags);
}

pub(crate) fn shutdown() {
    let _life = LIFETIME.write().unwrap_or_else(|error| error.into_inner());
    let services_ref = services::get();
    world_mix::shutdown();
    wheel_window::shutdown();
    beat_lights::shutdown();
    double_tap::reset();
    HOOK_GATE.store(0, std::sync::atomic::Ordering::Release);
    if let Some(s) = services_ref {
        menu::release(s);
        input::stop(s);
    } else {
        menu::clear();
    }
    if let Some(mut c) = CONTROLLER.lock().unwrap_or_else(|e| e.into_inner()).take() {
        c.monitor.take();
        unsafe { radio_adapter_destroy(c.backend as *mut _) };
        drop(c.audio);
    }
    services::mark_shutdown();
}

pub(crate) fn initialize(s: Services, hooks: &Hooks) -> bool {
    let Ok(_init) = INITIALIZING.try_lock() else {
        return false;
    };
    if services::get().is_some() {
        return false;
    }
    if s.host.timestamp != 1794606036
        || s.host.image_size != 0x0b06d000
        || !radio_objects::validate(&s)
    {
        return false;
    }
    if !meta::validate(&s)
        || !station_label::validate(&s)
        || !metadata::validate(&s)
        || !radio_objects::stage(&s, hooks)
        || !meta::stage(&s, hooks)
        || !station_label::stage(&s, hooks)
        || !metadata::stage(&s, hooks)
        || !beat_lights::stage(&s, hooks)
        || !wheel_window::stage(&s, hooks)
        || !world_mix::stage(&s, hooks)
    {
        return false;
    }
    services::set(s);
    let Some(s) = services::get() else {
        return false;
    };
    let config_path = std::path::PathBuf::from(
        unsafe { CStr::from_ptr(s.data.as_ptr()) }
            .to_string_lossy()
            .as_ref(),
    )
    .join("config.ini");
    if !config_path.is_empty() {
        let home = std::env::var("HOME").unwrap_or_default();
        let music_dir = if home.is_empty() {
            String::new()
        } else {
            format!("{home}/Music")
        };
        if let Ok(config) = std::fs::read_to_string(&config_path)
            && !config.contains("music_dir")
        {
            _ = std::fs::write(
                &config_path,
                format!(
                    "source = local\nmusic_dir = {music_dir}\nshuffle = true\nrepeat = all\n{config}"
                ),
            );
        } else if !std::path::Path::new(&config_path).exists() {
            _ = std::fs::write(
                &config_path,
                format!("source = local\nmusic_dir = {music_dir}\nshuffle = true\nrepeat = all\n"),
            );
        }
    }
    let data_dir = std::path::PathBuf::from(
        unsafe { CStr::from_ptr(s.data.as_ptr()) }
            .to_string_lossy()
            .as_ref(),
    );
    let indexes: [(&str, &[u8]); 2] = [
        (
            "custom-index.lsix",
            include_bytes!("../upstream/package/plugins/gta6-custom-radio/custom-index.lsix"),
        ),
        (
            "dj-index.lsix",
            include_bytes!("../upstream/package/plugins/gta6-custom-radio/dj-index.lsix"),
        ),
    ];
    for (name, contents) in indexes {
        let path = data_dir.join(name);
        if std::fs::read(&path).ok().as_deref() == Some(contents) {
            continue;
        }
        if let Err(error) =
            std::fs::create_dir_all(&data_dir).and_then(|()| std::fs::write(&path, contents))
        {
            s.host.log(&format!(
                "Custom Radio: cannot install game-audio index: {}: {}",
                path.display(),
                error
            ));
        }
    }
    let Some(audio) = Audio::open(s) else {
        return false;
    };
    let mut error = [0i8; 256];
    let output = audio.output();
    let engine_output = audio.engine_output();
    let runtime = unsafe {
        radio_adapter_create(
            s.data.as_ptr(),
            &output,
            &engine_output,
            &block(s),
            error.as_mut_ptr(),
            256,
            wheel_window::room(),
        )
    } as usize;
    if runtime == 0 {
        s.host.log_error(&format!(
            "Custom Radio: native backend failed: {}",
            unsafe { CStr::from_ptr(error.as_ptr()) }.to_string_lossy()
        ));
        return false;
    }
    wheel::set_data_dir(&data_dir);
    sync_appearance(&backend::playback(runtime));
    input::start(s);
    *CONTROLLER.lock().unwrap_or_else(|e| e.into_inner()) = Some(Controller {
        audio,
        backend: runtime,
        camera: [0.; 16],
        camera_ok: false,
        ped: resolve("PLAYER::PLAYER_PED_ID"),
        coords: resolve("ENTITY::GET_ENTITY_COORDS"),
        ped_on_foot: resolve("PED::IS_PED_ON_FOOT"),
        cinematic: resolve("CAMERA::IS_CINEMATIC_CAM_RENDERING"),
        dialogue: resolve("AUDIO::_IS_ANY_SPEECH_OR_CONVERSATION_PLAYING"),
        phone_task: resolve("PED::IS_PED_RUNNING_MOBILE_PHONE_TASK"),
        phone_active: resolve("MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE"),
        monitor: monitor::Monitor::start(runtime),
        stopped: false,
    });
    HOOK_GATE.store(1, std::sync::atomic::Ordering::Release);
    true
}
fn resolve(name: &str) -> u64 {
    services::get().map_or(0, |s| s.native_hash(name))
}
