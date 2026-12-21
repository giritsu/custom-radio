use crate::services::{self, LIFETIME};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::JoinHandle;
use std::{thread, time::Duration};

unsafe extern "C" {
    fn radio_adapter_pause(handle: usize, paused: i32);
}
pub struct Monitor {
    stop: Arc<(Mutex<bool>, Condvar)>,
    thread: Option<JoinHandle<()>>,
}
impl Monitor {
    pub fn start(runtime: usize) -> Option<Self> {
        let stop = Arc::new((Mutex::new(false), Condvar::new()));
        let worker = stop.clone();
        let thread = thread::Builder::new()
            .name("radio-pause".into())
            .spawn(move || {
                let (lock, wake) = &*worker;
                loop {
                    let guard = lock.lock().unwrap_or_else(|error| error.into_inner());
                    if *guard {
                        break;
                    }
                    drop(guard);
                    if let Ok(_life) = LIFETIME.try_read()
                        && let Some(services) = services::get()
                    {
                        unsafe {
                            radio_adapter_pause(
                                runtime,
                                i32::from(services.paused() != Some(false)),
                            )
                        };
                    }
                    let guard = lock.lock().unwrap_or_else(|error| error.into_inner());
                    if *guard {
                        break;
                    }
                    let _ = wake.wait_timeout(guard, Duration::from_millis(20));
                }
            })
            .ok()?;
        Some(Self {
            stop,
            thread: Some(thread),
        })
    }
}
impl Drop for Monitor {
    fn drop(&mut self) {
        *self
            .stop
            .0
            .lock()
            .unwrap_or_else(|error| error.into_inner()) = true;
        self.stop.1.notify_all();
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}
