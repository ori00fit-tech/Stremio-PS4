//! The console as stremio-core sees it: requests, storage and tasks.
use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::ffi::c_void;
use std::future::Future;
use std::sync::{Mutex, OnceLock};

use chrono::{DateTime, Utc};
use futures::channel::{mpsc, oneshot};
use futures::executor::LocalSpawner;
use futures::task::LocalSpawnExt;
use futures::{future, StreamExt};
use http::Request;
use serde::{Deserialize, Serialize};
use stremio_core::constants::{API_URL, LINK_API_URL, USER_LIKES_API_URL};
use stremio_core::models::ctx::Ctx;
use stremio_core::models::streaming_server::StreamingServer;
use stremio_core::runtime::{Env, EnvError, EnvFuture, EnvFutureExt, TryEnvFuture};
use stremio_core::types::remote_config::ClientInfo;

/// See `CoreHost` in stremio_core.h.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Host {
    pub user: *mut c_void,
    pub fetch: extern "C" fn(*mut c_void, u64, *const u8, usize, *const u8, usize, *const u8, usize, bool),
    pub load: extern "C" fn(*mut c_void, *const u8, usize, *mut c_void, extern "C" fn(*mut c_void, *const u8, usize)),
    pub store: extern "C" fn(*mut c_void, *const u8, usize, *const u8, usize) -> bool,
    pub state: extern "C" fn(*mut c_void, *const u8, usize, *const u8, usize),
    pub log: extern "C" fn(*mut c_void, *const u8, usize),
}
// The host's functions are only called on the thread of core_run().
unsafe impl Send for Host {}
unsafe impl Sync for Host {}

static HOST: OnceLock<Host> = OnceLock::new();

type Answer = (u32, Vec<u8>);
static WAITING: Mutex<Option<(u64, HashMap<u64, oneshot::Sender<Answer>>)>> = Mutex::new(None);

type Task = futures::future::LocalBoxFuture<'static, ()>;
thread_local! {
    static SPAWNER: RefCell<Option<(LocalSpawner, mpsc::UnboundedSender<Task>)>> = const { RefCell::new(None) };
}

thread_local! {
    static AHEAD: Cell<bool> = const { Cell::new(false) };
}

/// What `future` asks for is not wanted yet: everything else goes first.
pub async fn ahead<F: Future>(future: F) -> F::Output {
    let mut future = std::pin::pin!(future);
    future::poll_fn(|context| {
        AHEAD.set(true);
        let result = future.as_mut().poll(context);
        AHEAD.set(false);
        result
    })
    .await
}

fn host() -> &'static Host {
    HOST.get().expect("no host")
}

/// Has to be called on the thread that runs the tasks. False: it already was.
pub fn start(new_host: Host, spawner: LocalSpawner) -> bool {
    if HOST.set(new_host).is_err() {
        return false;
    }
    // Sequential tasks wait for each other in here.
    let (queue, mut tasks) = mpsc::unbounded::<Task>();
    let _ = spawner.spawn_local(async move {
        while let Some(task) = tasks.next().await {
            task.await;
        }
    });
    SPAWNER.with(|s| *s.borrow_mut() = Some((spawner, queue)));
    true
}

pub fn log(text: &str) {
    if let Some(host) = HOST.get() {
        (host.log)(host.user, text.as_ptr(), text.len());
    }
}

pub fn publish(part: &str, json: &str) {
    let host = host();
    (host.state)(host.user, part.as_ptr(), part.len(), json.as_ptr(), json.len());
}

pub fn fetch_done(id: u64, answer: Answer) {
    let sender = WAITING.lock().unwrap().as_mut().and_then(|w| w.1.remove(&id));
    if let Some(sender) = sender {
        let _ = sender.send(answer);
    }
}

extern "C" fn take(sink: *mut c_void, data: *const u8, size: usize) {
    let (out, bytes) = unsafe { (&mut *(sink as *mut Option<Vec<u8>>), std::slice::from_raw_parts(data, size)) };
    *out = Some(bytes.to_vec());
}

/// Where titles were made, by id: add-ons say it in their lists and pages, stremio-core leaves it out.
static COUNTRIES: Mutex<Option<HashMap<String, Vec<String>>>> = Mutex::new(None);
const MOST_COUNTRIES: usize = 5000;

fn note_countries(body: &[u8]) {
    #[derive(Deserialize)]
    struct Title {
        #[serde(default)]
        id: String,
        #[serde(default)]
        country: serde_json::Value,
    }
    #[derive(Deserialize)]
    struct Titles {
        #[serde(default)]
        metas: Vec<Title>,
        meta: Option<Title>,
    }
    let Ok(Titles { metas, meta }) = serde_json::from_slice(body) else {
        return;
    };
    let mut known = COUNTRIES.lock().unwrap();
    let known = known.get_or_insert_with(Default::default);
    if known.len() > MOST_COUNTRIES {
        known.clear();
    }
    for title in metas.into_iter().chain(meta) {
        let names: Vec<&str> = match &title.country {
            serde_json::Value::String(text) => text.split(',').collect(),
            serde_json::Value::Array(all) => all.iter().filter_map(|c| c.as_str()).collect(),
            _ => continue,
        };
        let names = names.into_iter().map(|name| match name.trim() {
            "USA" | "US" => "United States",
            "UK" => "United Kingdom",
            other => other,
        });
        known.insert(title.id, names.filter(|n| !n.is_empty()).take(4).map(str::to_owned).collect());
    }
}

pub fn countries(id: &str) -> Vec<String> {
    COUNTRIES.lock().unwrap().as_ref().and_then(|known| known.get(id)).cloned().unwrap_or_default()
}

pub enum Console {}

impl Env for Console {
    fn fetch<IN: Serialize + 'static, OUT: for<'de> Deserialize<'de> + 'static>(
        request: Request<IN>,
    ) -> TryEnvFuture<OUT> {
        let (method, url) = (request.method().as_str().to_owned(), request.uri().to_string());
        // Has the key of the account in its address, for something no screen shows.
        if url.starts_with(USER_LIKES_API_URL.as_str()) {
            return future::err(EnvError::Fetch("not used".to_owned())).boxed_env();
        }
        let body = if method == "GET" {
            String::new()
        } else {
            match serde_json::to_string(request.body()) {
                Ok(body) => body,
                Err(error) => return future::err(EnvError::Serde(error.to_string())).boxed_env(),
            }
        };
        let (sender, receiver) = oneshot::channel();
        let id = {
            let mut waiting = WAITING.lock().unwrap();
            let (last, senders) = waiting.get_or_insert_with(Default::default);
            *last += 1;
            senders.insert(*last, sender);
            *last
        };
        // What these servers say contains the key of an account; errors end up in the log.
        let private = [&*API_URL, &*LINK_API_URL].iter().any(|server| url.starts_with(server.as_str()));
        let host = host();
        (host.fetch)(
            host.user, id, method.as_ptr(), method.len(), url.as_ptr(), url.len(), body.as_ptr(), body.len(), AHEAD.get(),
        );
        async move {
            let (status, body) = receiver.await.map_err(|_| EnvError::Fetch("dropped".to_owned()))?;
            match status {
                200 => {
                    if url.contains("/catalog/") || url.contains("/meta/") {
                        note_countries(&body);
                    }
                    let mut json = serde_json::Deserializer::from_slice(&body);
                    serde_path_to_error::deserialize(&mut json).map_err(|e| {
                        EnvError::Serde(if private { format!("unexpected answer at {}", e.path()) } else { e.to_string() })
                    })
                }
                0 => Err(EnvError::Fetch(String::from_utf8_lossy(&body).into_owned())),
                _ => Err(EnvError::Fetch(format!("HTTP {status}"))),
            }
        }
        .boxed_env()
    }

    fn get_storage<T: for<'de> Deserialize<'de> + 'static>(key: &str) -> TryEnvFuture<Option<T>> {
        let host = host();
        let mut data: Option<Vec<u8>> = None;
        (host.load)(host.user, key.as_ptr(), key.len(), &mut data as *mut _ as *mut c_void, take);
        future::ready(match data {
            None => Ok(None),
            Some(bytes) => {
                serde_json::from_slice(&bytes).map(Some).map_err(|e| EnvError::StorageReadError(e.to_string()))
            }
        })
        .boxed_env()
    }

    fn set_storage<T: Serialize>(key: &str, value: Option<&T>) -> TryEnvFuture<()> {
        let host = host();
        let done = match value {
            None => (host.store)(host.user, key.as_ptr(), key.len(), std::ptr::null(), 0),
            Some(value) => match serde_json::to_vec(value) {
                Ok(json) => (host.store)(host.user, key.as_ptr(), key.len(), json.as_ptr(), json.len()),
                Err(error) => return future::err(EnvError::Serde(error.to_string())).boxed_env(),
            },
        };
        future::ready(if done { Ok(()) } else { Err(EnvError::StorageWriteError(key.to_owned())) }).boxed_env()
    }

    fn exec_concurrent<F: Future<Output = ()> + 'static>(future: F) {
        SPAWNER.with(|s| {
            let s = s.borrow();
            let (spawner, _) = s.as_ref().expect("wrong thread");
            let _ = spawner.spawn_local(future);
        });
    }

    fn exec_sequential<F: Future<Output = ()> + 'static>(future: F) {
        SPAWNER.with(|s| {
            let s = s.borrow();
            let (_, queue) = s.as_ref().expect("wrong thread");
            let _ = queue.unbounded_send(Box::pin(future));
        });
    }

    fn now() -> DateTime<Utc> {
        Utc::now()
    }

    fn flush_analytics() -> EnvFuture<'static, ()> {
        future::ready(()).boxed_env()
    }

    fn client_info() -> ClientInfo {
        ClientInfo {
            platform: "ps4".to_owned(),
            app_version: Some(env!("CARGO_PKG_VERSION").to_owned()),
            ..Default::default()
        }
    }

    // We send none.
    fn analytics_context(_: &Ctx, _: &StreamingServer, _: &str) -> serde_json::Value {
        serde_json::Value::Null
    }

    #[cfg(debug_assertions)]
    fn log(message: String) {
        log(&message);
    }
}
