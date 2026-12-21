// SPDX-License-Identifier: GPL-3.0-or-later
use crate::Services;
use std::{ffi::c_void, sync::Mutex};

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Output {
    context: *mut c_void,
    write: unsafe extern "C" fn(*mut c_void, *const f32, usize) -> usize,
    flush: unsafe extern "C" fn(*mut c_void),
}

// The C backend borrows this box until its joined destruction completes.
pub struct Audio {
    services: &'static Services,
    handle: u32,
    lock: Mutex<()>,
    engine: Mutex<Vec<Stream>>,
}

struct Stream {
    handle: u32,
    gain: f32,
    channels: u16,
}

#[repr(C)]
pub struct EngineOutput {
    context: *mut c_void,
    open: unsafe extern "C" fn(*mut c_void, u32, u16) -> u32,
    write: unsafe extern "C" fn(*mut c_void, u32, *const f32, usize) -> usize,
    queued: unsafe extern "C" fn(*mut c_void, u32) -> usize,
    flush: unsafe extern "C" fn(*mut c_void, u32),
    volume: unsafe extern "C" fn(*mut c_void, u32, f32),
    close: unsafe extern "C" fn(*mut c_void, u32),
}

impl Audio {
    pub fn open(services: &'static Services) -> Option<Box<Self>> {
        Some(Box::new(Self {
            services,
            handle: services.stream_open(48000, 2, 1.)?,
            lock: Mutex::new(()),
            engine: Mutex::new(Vec::new()),
        }))
    }

    pub fn engine_output(&self) -> EngineOutput {
        EngineOutput {
            context: (self as *const Self).cast_mut().cast(),
            open: engine_open,
            write: engine_write,
            queued: engine_queued,
            flush: engine_flush,
            volume: engine_volume,
            close: engine_close,
        }
    }

    pub fn output(&self) -> Output {
        Output {
            context: (self as *const Self).cast_mut().cast(),
            write,
            flush,
        }
    }
}

impl Drop for Audio {
    fn drop(&mut self) {
        for stream in self
            .engine
            .get_mut()
            .unwrap_or_else(|e| e.into_inner())
            .drain(..)
        {
            self.services.stream_flush(stream.handle);
            self.services.stream_close(stream.handle);
        }
        self.services.stream_close(self.handle);
    }
}

unsafe extern "C" fn engine_open(context: *mut c_void, rate: u32, channels: u16) -> u32 {
    if context.is_null() || !(8_000..=192_000).contains(&rate) || !(1..=2).contains(&channels) {
        return 0;
    }
    let audio = unsafe { &*context.cast::<Audio>() };
    let mut guard = audio.engine.lock().unwrap_or_else(|e| e.into_inner());
    if guard.len() >= 16 {
        return 0;
    }
    let handle = audio.services.stream_open(rate, channels, 1.).unwrap_or(0);
    if handle != 0 {
        guard.push(Stream {
            handle,
            gain: 1.,
            channels,
        });
    }
    handle
}

unsafe extern "C" fn engine_write(
    context: *mut c_void,
    handle: u32,
    data: *const f32,
    len: usize,
) -> usize {
    if context.is_null() || data.is_null() || len > 19_200 {
        return 0;
    }
    let audio = unsafe { &*context.cast::<Audio>() };
    let guard = audio.engine.lock().unwrap_or_else(|e| e.into_inner());
    if !guard.iter().any(|stream| stream.handle == handle) {
        return 0;
    }
    audio
        .services
        .stream_write(handle, unsafe { std::slice::from_raw_parts(data, len) })
}

unsafe extern "C" fn engine_queued(context: *mut c_void, handle: u32) -> usize {
    if context.is_null() {
        return 0;
    }
    let audio = unsafe { &*context.cast::<Audio>() };
    let guard = audio.engine.lock().unwrap_or_else(|e| e.into_inner());
    let Some(stream) = guard.iter().find(|stream| stream.handle == handle) else {
        return 0;
    };
    // The host reports queued frames; AudioOps counts interleaved samples.
    audio
        .services
        .stream_queued(stream.handle)
        .saturating_mul(usize::from(stream.channels))
}

unsafe extern "C" fn engine_flush(context: *mut c_void, handle: u32) {
    if context.is_null() {
        return;
    }
    let audio = unsafe { &*context.cast::<Audio>() };
    let guard = audio.engine.lock().unwrap_or_else(|e| e.into_inner());
    if guard.iter().any(|stream| stream.handle == handle) {
        audio.services.stream_flush(handle);
    }
}

unsafe extern "C" fn engine_volume(context: *mut c_void, handle: u32, gain: f32) {
    if context.is_null() {
        return;
    }
    let audio = unsafe { &*context.cast::<Audio>() };
    let mut guard = audio.engine.lock().unwrap_or_else(|e| e.into_inner());
    let Some(stream) = guard.iter_mut().find(|stream| stream.handle == handle) else {
        return;
    };
    let target = if gain.is_finite() {
        gain.clamp(0., 1.)
    } else {
        1.
    };
    if stream.gain != target {
        stream.gain = target;
        audio.services.stream_volume(handle, target);
    }
}

unsafe extern "C" fn engine_close(context: *mut c_void, handle: u32) {
    if context.is_null() {
        return;
    }
    let audio = unsafe { &*context.cast::<Audio>() };
    let mut guard = audio.engine.lock().unwrap_or_else(|e| e.into_inner());
    if guard.iter().any(|stream| stream.handle == handle) {
        audio.services.stream_flush(handle);
        audio.services.stream_close(handle);
        guard.retain(|stream| stream.handle != handle);
    }
}

unsafe extern "C" fn write(context: *mut c_void, data: *const f32, len: usize) -> usize {
    if context.is_null() || data.is_null() || len > 16384 || !len.is_multiple_of(2) {
        return 0;
    }
    let audio = unsafe { &*context.cast::<Audio>() };
    let _lock = audio.lock.lock().unwrap_or_else(|e| e.into_inner());
    // Bound latency after device stalls; never replay an old vehicle's audio.
    if audio.services.stream_queued(audio.handle).saturating_mul(2) > 1920 {
        audio.services.stream_flush(audio.handle);
    }
    audio.services.stream_write(audio.handle, unsafe {
        std::slice::from_raw_parts(data, len)
    })
}

unsafe extern "C" fn flush(context: *mut c_void) {
    if context.is_null() {
        return;
    }
    let audio = unsafe { &*context.cast::<Audio>() };
    let _lock = audio.lock.lock().unwrap_or_else(|e| e.into_inner());
    audio.services.stream_flush(audio.handle);
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    #[derive(Default)]
    struct Probe {
        opened: AtomicUsize,
        written: AtomicUsize,
        queued: AtomicUsize,
        flushed: AtomicUsize,
        closed: AtomicUsize,
    }

    unsafe fn probe(context: usize) -> &'static Probe {
        unsafe { &*(context as *const Probe) }
    }

    unsafe extern "C" fn open(ctx: usize, rate: u32, channels: u16, gain: f32) -> u32 {
        assert_eq!((rate, channels, gain), (48000, 2, 1.));
        unsafe { probe(ctx) }.opened.fetch_add(1, Ordering::Relaxed);
        7
    }

    unsafe extern "C" fn write_pcm(ctx: usize, handle: u32, data: *const f32, len: usize) -> usize {
        assert_eq!(handle, 7);
        assert_eq!(
            unsafe { std::slice::from_raw_parts(data, len) },
            &[0.25, -0.25]
        );
        unsafe { probe(ctx) }
            .written
            .fetch_add(len, Ordering::Relaxed);
        len
    }

    unsafe extern "C" fn queued(ctx: usize, _: u32) -> usize {
        unsafe { probe(ctx) }.queued.load(Ordering::Relaxed)
    }

    unsafe extern "C" fn volume(_: usize, _: u32, _: f32) {}

    unsafe extern "C" fn close(ctx: usize, handle: u32) {
        assert_eq!(handle, 7);
        unsafe { probe(ctx) }.closed.fetch_add(1, Ordering::Relaxed);
    }

    unsafe extern "C" fn flush_pcm(ctx: usize, handle: u32) -> bool {
        assert_eq!(handle, 7);
        let p = unsafe { probe(ctx) };
        p.flushed.fetch_add(1, Ordering::Relaxed);
        p.queued.store(0, Ordering::Relaxed);
        true
    }

    #[test]
    fn pcm_uses_host_stream_and_flushes_stale_audio_before_closing() {
        let probe = Box::leak(Box::<Probe>::default());
        let ctx = probe as *const Probe as usize;
        let mut services = crate::tests::registry_services();
        services.audio.ctx = ctx;
        services.audio.stream_open = open;
        services.audio.stream_write = write_pcm;
        services.audio.stream_queued = queued;
        services.audio.stream_set_volume = volume;
        services.audio.stream_flush = flush_pcm;
        services.audio.stream_close = close;
        let services = Box::leak(Box::new(services));
        let audio = Audio::open(services).unwrap();
        let output = audio.output();
        let samples = [0.25, -0.25];
        unsafe {
            assert_eq!(
                (output.write)(output.context, samples.as_ptr(), samples.len()),
                2
            );
        }
        probe.queued.store(1921, Ordering::Relaxed);
        unsafe {
            assert_eq!(
                (output.write)(output.context, samples.as_ptr(), samples.len()),
                2
            );
        }
        assert_eq!(probe.flushed.load(Ordering::Relaxed), 1);
        unsafe {
            (output.flush)(output.context);
        }
        drop(audio);
        assert_eq!(probe.opened.load(Ordering::Relaxed), 1);
        assert_eq!(probe.written.load(Ordering::Relaxed), 4);
        assert_eq!(probe.flushed.load(Ordering::Relaxed), 2);
        assert_eq!(probe.closed.load(Ordering::Relaxed), 1);
    }
}
