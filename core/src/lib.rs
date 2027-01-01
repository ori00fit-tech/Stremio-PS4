//! stremio-core behind a few C functions, see src/stremio/stremio_core.h.
//!
//! Everything of stremio-core lives on the thread that calls `core_run`. Commands and
//! answers to requests come in from other threads; the screens go out as JSON.
mod discover;
mod env;
mod server;
mod view;

use std::sync::{Mutex, OnceLock};

use env::{Console, Host};
use futures::channel::mpsc::{self, UnboundedReceiver, UnboundedSender};
use futures::executor::LocalPool;
use futures::{select, StreamExt};
use serde::{Deserialize, Serialize};
use stremio_core::constants::*;
use stremio_core::models::addon_details::{AddonDetails, Selected as AddonSelected};
use stremio_core::models::catalog_with_filters::{CatalogWithFilters, Selected as FiltersSelected};
use stremio_core::models::catalogs_with_extra::{CatalogsWithExtra, Selected as CatalogsSelected};
use stremio_core::models::continue_watching_preview::ContinueWatchingPreview;
use stremio_core::models::common::Loadable;
use stremio_core::models::ctx::{Ctx, CtxError};
use stremio_core::models::link::Link;
use stremio_core::models::meta_details::{MetaDetails, Selected as MetaSelected};
use stremio_core::models::player::{Player, Selected as PlayerSelected};
use stremio_core::runtime::msg::{Action, ActionCatalogWithFilters, ActionCatalogsWithExtra, ActionCtx, ActionLink, ActionLoad, ActionMetaDetails, ActionPlayer, Event};
use stremio_core::runtime::{Env, EnvError, Runtime, RuntimeAction, RuntimeEvent};
use stremio_core::types::addon::{Descriptor, ExtraValue, ResourcePath, ResourceResponse};
use stremio_core::types::api::{AuthRequest, LinkAuthKey};
use stremio_core::types::content_settings::ContentSettingsBucket;
use stremio_core::types::events::DismissedEventsBucket;
use stremio_core::types::library::{LibraryBucket, LibraryBucketRef, LibraryItem};
use stremio_core::types::notifications::NotificationsBucket;
use stremio_core::types::player::VideoParams;
use stremio_core::types::profile::{Profile, UID};
use stremio_core::types::resource::MetaItemPreview;
use stremio_core::types::search_history::SearchHistoryBucket;
use stremio_core::types::server_urls::ServerUrlsBucket;
use stremio_core::types::stream_presets::StreamPresetsBucket;
use stremio_core::types::streams::StreamsBucket;
use stremio_core::types::resource::StreamSource;
use stremio_core::Model;
use url::Url;

use server::{Server, State};

#[derive(Model, Clone)]
#[model(Console)]
struct App {
    ctx: Ctx,
    board: CatalogsWithExtra,
    search: CatalogsWithExtra,
    discover: CatalogWithFilters<MetaItemPreview>,
    meta_details: MetaDetails,
    /// An add-on that is looked at before it is installed.
    addon_details: AddonDetails,
    /// The code that is confirmed on a phone. No password comes near the console.
    link: Link<LinkAuthKey>,
    continue_watching: ContinueWatchingPreview,
    /// Only keeps the library up to date; the console plays the film itself.
    player: Player,
}

#[derive(Deserialize)]
#[serde(tag = "command", rename_all = "snake_case")]
enum Command {
    /// Lists the rows of the home screen, still without content.
    Board,
    /// Loads rows `from..=to`.
    BoardRows { from: usize, to: usize },
    Search { query: String },
    /// One list of an add-on, from its beginning.
    Discover { wish: discover::Wish },
    /// Its next page.
    DiscoverMore,
    /// Without `video`, a film's own streams are asked for.
    Details { r#type: String, id: String, video: Option<String> },
    CloseDetails,
    /// In which languages the add-ons have subtitles for a film or an episode, before it is
    /// played. The player asks the same addresses: it finds the answers on the disk.
    Languages { r#type: String, video: String },
    /// What one of them has. None: it did not answer.
    #[serde(skip)]
    LanguagesOf { video: String, found: Option<Vec<String>> },
    /// The sources of what will probably be opened soon. The console keeps the answers for
    /// some minutes; nothing changes on the screens.
    Ahead { r#type: String, id: String, video: String },
    /// Asks again for what failed.
    Retry,
    /// The first picture of a stream of the open title is there.
    PlayStarted { url: String },
    /// Where the film is, in ms. `jumped`: the viewer went there.
    PlayAt { time: u64, duration: u64, jumped: bool },
    PlayEnded { failed: bool },
    /// Takes a title out of the row of unfinished ones.
    StopWatching { id: String },
    /// Takes a title out of the history.
    Forget { id: String },
    /// Asks an address, as people write it, for its add-on.
    CheckAddon { address: String },
    CloseAddon,
    /// The one that was asked for.
    InstallAddon,
    RemoveAddon { url: String },
    /// Installs those of a new console that are missing.
    StandardAddons,
    /// Puts the open title into the library, or takes it out.
    Save { saved: bool },
    /// The same for a title of one of the lists.
    Keep { id: String, saved: bool },
    /// An episode of the open series.
    Watched { id: String, watched: bool },
    /// Asks for a code to sign in with.
    SignIn,
    /// Asks whether the code was confirmed.
    CheckSignIn,
    CancelSignIn,
    SignOut,
    /// Stremio did not hear that the key is not used any more.
    #[serde(skip)]
    NotTold,
    /// The streaming server of the user, "" for none.
    Server { address: String },
    /// Whether the console fetches torrents itself.
    Torrents { on: bool },
    #[serde(skip)]
    ServerChecked { address: Url, result: Result<String, String> },
    /// Exchanges the library and the add-ons with the account.
    Sync,
    Stop,
}

struct Commands {
    sender: UnboundedSender<Command>,
    receiver: Mutex<Option<UnboundedReceiver<Command>>>,
}

fn server_checked(address: Url, result: Result<String, String>) {
    let _ = commands().sender.unbounded_send(Command::ServerChecked { address, result });
}

fn commands() -> &'static Commands {
    static COMMANDS: OnceLock<Commands> = OnceLock::new();
    COMMANDS.get_or_init(|| {
        let (sender, receiver) = mpsc::unbounded();
        Commands { sender, receiver: Mutex::new(Some(receiver)) }
    })
}

/// Films under Creative Commons licences, to try the player with: addon/ in this
/// repository, at the commit that added it.
const OPEN_FILMS_URL: &str =
    "https://cdn.jsdelivr.net/gh/ori00fit-tech/Stremio-PS4@d33988eda503a2f3f33e5060ab0b9c80d04e66ab/addon/manifest.json";

fn open_films() -> Descriptor {
    Descriptor {
        manifest: serde_json::from_str(include_str!("../../addon/manifest.json")).expect("bundled manifest"),
        transport_url: OPEN_FILMS_URL.parse().expect("bundled address"),
        flags: Default::default(),
    }
}

/// `fresh`: there was no list of add-ons yet. In an old one it is only brought up to
/// date: whoever removed it does not want it back. Never for a signed-in user: the list
/// is then theirs, on every device.
fn add_open_films(profile: &mut Profile, fresh: bool) {
    if profile.auth.is_some() {
        return;
    }
    let films = open_films();
    match profile.addons.iter().position(|a| a.manifest.id == films.manifest.id) {
        Some(at) => profile.addons[at] = films,
        None if fresh => profile.addons.insert(0, films),
        None => {}
    }
}

/// Ours is only for the console, not for the account of a user.
fn standard_addons(signed_in: bool) -> impl Iterator<Item = Descriptor> {
    let ours = (!signed_in).then(open_films);
    ours.into_iter().chain(OFFICIAL_ADDONS.iter().cloned())
}

/// The address of a manifest from what people type or copy. The words of an error are for
/// the screen; they never repeat the address, which may contain keys.
fn addon_address(text: &str) -> Result<Url, &'static str> {
    let text = text.trim();
    let text = match text.split_once("://") {
        Some(("stremio" | "https", rest)) => format!("https://{rest}"),
        Some(("http", _)) => return Err("Only addresses with https can be used"),
        Some(_) => return Err("This is not the address of an add-on"),
        None => format!("https://{text}"),
    };
    let mut url: Url = text.parse().map_err(|_| "This is not the address of an add-on")?;
    if !url.host_str().is_some_and(|h| h.contains('.')) || !url.username().is_empty() || url.password().is_some() {
        return Err("This is not the address of an add-on");
    }
    url.set_fragment(None);
    let path = url.path().trim_end_matches('/');
    if !path.ends_with("/manifest.json") {
        let path = format!("{}/manifest.json", path.strip_suffix("/configure").unwrap_or(path));
        url.set_path(&path);
    }
    Ok(url)
}

/// What cannot be read is replaced by a fresh start, and that is in the log.
async fn stored<T: for<'de> Deserialize<'de> + 'static>(key: &str) -> Option<T> {
    Console::get_storage::<T>(key).await.unwrap_or_else(|error| {
        env::log(&format!("storage: {key}: {error}"));
        None
    })
}

/// What the console had before somebody signed in. It comes back when they sign out.
const GUEST_STORAGE_KEY: &str = "guest";
#[derive(Serialize, Deserialize)]
struct Guest {
    addons: Vec<Descriptor>,
    library: LibraryBucket,
    streams: StreamsBucket,
}

/// stremio-core writes the place in a film every three minutes and tells Stremio of it.
/// This copy is only for the console, for when its power goes.
const PLACE_STORAGE_KEY: &str = "place";
// The test plays an hour in a moment.
const KEEP_PLACE_EVERY_SECONDS: i64 = if cfg!(test) { 0 } else { 30 };
#[derive(Serialize, Deserialize)]
struct Place {
    uid: UID,
    item: LibraryItem,
}

fn keep_place(core: &Core, watching: &mut Watching) {
    let now = Console::now();
    if watching.kept.is_some_and(|at| (now - at).num_seconds().abs() < KEEP_PLACE_EVERY_SECONDS) {
        return;
    }
    let place = {
        let model = core.model().expect("model");
        let Some(item) = &model.player.library_item else { return };
        Place { uid: model.ctx.profile.uid(), item: LibraryItem { mtime: now, ..item.clone() } }
    };
    watching.kept = Some(now);
    Console::exec_sequential(async move {
        store(PLACE_STORAGE_KEY, Some(&place)).await;
    });
}

/// The newer one counts: what the library knows already stays.
/// Every title the add-ons have listed for the screens.
fn listed(model: &App) -> impl Iterator<Item = &MetaItemPreview> {
    let rows = model.board.catalogs.iter().chain(&model.search.catalogs).flatten();
    rows.chain(&model.discover.catalog).filter_map(|page| page.content.as_ref()?.ready()).flatten()
}

fn add_place(library: &mut LibraryBucket, place: Place) {
    if library.uid == place.uid {
        library.merge_items(vec![place.item]);
    }
}

async fn store<T: Serialize>(key: &str, value: Option<&T>) -> bool {
    let done = Console::set_storage(key, value).await;
    if let Err(error) = &done {
        env::log(&format!("storage: {key}: {error}"));
    }
    done.is_ok()
}

async fn keep_guest(core: &Core) -> bool {
    let guest = {
        let ctx = &core.model().expect("model").ctx;
        Guest { addons: ctx.profile.addons.clone(), library: ctx.library.clone(), streams: ctx.streams.clone() }
    };
    store(GUEST_STORAGE_KEY, Some(&guest)).await
}

async fn forget_guest() {
    store::<Guest>(GUEST_STORAGE_KEY, None).await;
}

/// Puts everything back where stremio-core looks for it. Whatever interrupts this, it is
/// done again at the next start.
async fn restore_guest(guest: Guest, profile: &Profile) {
    let (recent, other) = guest.library.split_items_by_recent();
    let uid = &guest.library.uid;
    if store(PROFILE_STORAGE_KEY, Some(&Profile { addons: guest.addons, ..profile.clone() })).await
        && store(LIBRARY_RECENT_STORAGE_KEY, Some(&LibraryBucketRef::new(uid, &recent))).await
        && store(LIBRARY_STORAGE_KEY, Some(&LibraryBucketRef::new(uid, &other))).await
        && store(STREAMS_STORAGE_KEY, Some(&guest.streams)).await
    {
        env::log("core: the history from before the account is back");
        forget_guest().await;
    }
}

/// `signed_out`: somebody just did.
async fn load_context(signed_out: bool) -> Ctx {
    if let Err(error) = Console::migrate_storage_schema().await {
        env::log(&format!("storage: {error}"));
    }
    let mut old = stored::<Profile>(PROFILE_STORAGE_KEY).await;
    let mut fresh = old.is_none() || signed_out;
    if old.as_ref().is_none_or(|profile| profile.auth.is_none()) {
        if let Some(guest) = stored::<Guest>(GUEST_STORAGE_KEY).await {
            restore_guest(guest, &old.unwrap_or_default()).await;
            old = stored::<Profile>(PROFILE_STORAGE_KEY).await;
            fresh = false;
        }
    }
    let mut profile = old.unwrap_or_default();
    add_open_films(&mut profile, fresh);
    if signed_out {
        store(PROFILE_STORAGE_KEY, Some(&profile)).await;
    }
    let uid = profile.uid();
    let mut library = LibraryBucket::new(uid.clone(), vec![]);
    for key in [LIBRARY_RECENT_STORAGE_KEY, LIBRARY_STORAGE_KEY] {
        if let Some(bucket) = stored::<LibraryBucket>(key).await {
            library.merge_bucket(bucket);
        }
    }
    if signed_out {
        store::<Place>(PLACE_STORAGE_KEY, None).await;
    } else if let Some(place) = stored::<Place>(PLACE_STORAGE_KEY).await {
        add_place(&mut library, place);
        // Before the next film takes its place.
        let (recent, _) = library.split_items_by_recent();
        store(LIBRARY_RECENT_STORAGE_KEY, Some(&LibraryBucketRef::new(&uid, &recent))).await;
    }
    macro_rules! bucket {
        ($key:expr, $new:expr) => {
            stored($key).await.unwrap_or_else(|| $new)
        };
    }
    Ctx::new(
        profile,
        library,
        bucket!(STREAMS_STORAGE_KEY, StreamsBucket::new(uid.clone())),
        bucket!(CONTENT_SETTINGS_STORAGE_KEY, ContentSettingsBucket::new(uid.clone())),
        bucket!(STREAM_PRESETS_STORAGE_KEY, StreamPresetsBucket::new(uid.clone())),
        bucket!(STREAMING_SERVER_URLS_STORAGE_KEY, ServerUrlsBucket::new::<Console>(uid.clone())),
        bucket!(NOTIFICATIONS_STORAGE_KEY, NotificationsBucket::new::<Console>(uid.clone(), vec![])),
        bucket!(SEARCH_HISTORY_STORAGE_KEY, SearchHistoryBucket::new(uid.clone())),
        bucket!(DISMISSED_EVENTS_STORAGE_KEY, DismissedEventsBucket::new(uid.clone())),
    )
}

type Core = Runtime<Console, App>;

fn dispatch(core: &Core, field: AppField, action: Action) {
    core.dispatch(RuntimeAction { field: Some(field), action });
}

fn load_catalogs(core: &Core, field: fn() -> AppField, extra: Vec<ExtraValue>) {
    dispatch(core, field(), Action::Load(ActionLoad::CatalogsWithExtra(CatalogsSelected { r#type: None, extra })));
}

fn load_rows(core: &Core, field: AppField, from: usize, to: usize) {
    // Ends with `to`, although it is written as a half-open range.
    dispatch(core, field, Action::CatalogsWithExtra(ActionCatalogsWithExtra::LoadRange(from..to)));
}

/// How many rows of a search are loaded; the default add-ons have two or three.
const SEARCH_ROWS: usize = 12;

/// What the player model needs to know, from the streams of the open title.
fn playing(details: &MetaDetails, server: &Server, url: &str) -> Option<PlayerSelected> {
    let meta = details.meta_items.iter().find(|m| matches!(m.content, Some(Loadable::Ready(_))))?;
    let (request, stream) = details.meta_streams.iter().chain(&details.streams).find_map(|source| match &source.content {
        Some(Loadable::Ready(streams)) => streams
            .iter()
            .find(|s| match &s.source {
                StreamSource::Url { url: u } => u.as_str() == url,
                StreamSource::Torrent { .. } => server.film(s).is_ok_and(|u| u == url),
                _ => false,
            })
            .map(|s| (source.request.clone(), s.clone())),
        _ => None,
    })?;
    let (request_type, request_id) = (request.path.r#type.clone(), request.path.id.clone());
    Some(PlayerSelected {
        stream,
        stream_request: Some(request),
        meta_request: Some(meta.request.clone()),
        subtitles_path: Some(ResourcePath::without_extra(SUBTITLES_RESOURCE_NAME, &request_type, &request_id)),
    })
}

/// The film that is being played, as far as the library has been told.
#[derive(Default)]
struct Watching {
    /// The library knows where this film was started. Until then it would compare with
    /// where the last one ended.
    placed: bool,
    /// Time and duration that could not be passed on yet: its description is on the way.
    waiting: Option<(u64, u64)>,
    /// `failed`, when it ended before that.
    ended: Option<bool>,
    /// When its place was last written down.
    kept: Option<chrono::DateTime<chrono::Utc>>,
}

/// What stremio-core does not keep for us.
#[derive(Default)]
struct Session {
    watching: Watching,
    /// Address of the film whose subtitles are asked for.
    film: String,
    /// Sent last. The player changes every second, they do not.
    subtitles: String,
    /// Why the address of an add-on was not even asked.
    refused: Option<&'static str>,
    account: AccountState,
    /// None: that page was never opened.
    wish: Option<discover::Wish>,
    languages: Languages,
}

/// How many subtitles there are in each language for `video`.
#[derive(Default, Serialize)]
struct Languages {
    video: String,
    /// Add-ons that have not answered yet.
    waiting: usize,
    /// One of them did not answer at all.
    failed: bool,
    found: std::collections::BTreeMap<String, usize>,
}

fn publish_languages(languages: &Languages) {
    match serde_json::to_string(languages) {
        Ok(json) => env::publish("languages", &json),
        Err(error) => env::log(&format!("view: languages: {error}")),
    }
}

#[derive(Default)]
struct AccountState {
    signing_in: bool,
    syncing: bool,
    /// What went wrong last.
    error: Option<String>,
}

fn sync(core: &Core, session: &mut Session) {
    session.account.syncing = true;
    session.account.error = None;
    dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::PullAddonsFromAPI));
    dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::SyncLibraryWithAPI));
}

/// Signs in once the code was confirmed.
async fn take_key(core: &Core, session: &mut Session, server: &Server) {
    let token = match &core.model().expect("model").link.data {
        Some(Loadable::Ready(LinkAuthKey { auth_key })) => auth_key.clone(),
        _ => return,
    };
    env::log("core: the code was confirmed, signing in");
    dispatch(core, AppField::Link, Action::Unload);
    // The account takes its place on the disk.
    if !keep_guest(core).await {
        let error = "Not signed in: the history of this console could not be put aside.".to_owned();
        session.account = AccountState { error: Some(error), ..Default::default() };
        return publish(core, &AppField::Link, session, server);
    }
    session.account = AccountState { signing_in: true, ..Default::default() };
    dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::Authenticate(AuthRequest::LoginWithToken { token })));
}

/// The server's word for a key that is no longer good.
const SESSION_GONE: u64 = 1;

/// For the screen; nothing in it comes from an answer that may hold a key.
fn account_error(error: &CtxError) -> String {
    match error {
        CtxError::API(e) if e.code == SESSION_GONE => "Stremio has ended this session. Sign out, then in again.".to_owned(),
        CtxError::API(e) => format!("Stremio says: {}", e.message),
        CtxError::Env(e) => e.message(),
        CtxError::Other(e) => e.message(),
    }
}

/// Keeps what the account page says up to date. True when it changed.
fn follow_account(event: &Event, session: &mut Session) -> bool {
    let account = &mut session.account;
    match event {
        Event::UserAuthenticated { .. } => {
            env::log("core: signed in");
            *account = AccountState::default();
        }
        Event::LibrarySyncWithAPIPlanned { plan: (pull, push), .. } => {
            env::log(&format!("core: library exchange, {} to get, {} to send", pull.len(), push.len()));
            account.syncing = false;
        }
        Event::UserLoggedOut { .. } => {
            env::log("core: signed out");
            *account = AccountState::default();
        }
        Event::Error { error, source } => match (source.as_ref(), error) {
            (Event::UserAuthenticated { .. }, _) => {
                *account = AccountState { error: Some(format!("Could not sign in. {}", account_error(error))), ..Default::default() }
            }
            (
                Event::LibrarySyncWithAPIPlanned { .. }
                | Event::LibraryItemsPulledFromAPI { .. }
                | Event::LibraryItemsPushedToAPI { .. }
                | Event::AddonsPulledFromAPI { .. }
                | Event::AddonsPushedToAPI { .. },
                _,
            ) => {
                account.syncing &= !matches!(**source, Event::LibrarySyncWithAPIPlanned { .. });
                account.error = Some(format!("The last exchange failed. {}", account_error(error)));
            }
            _ => return false,
        },
        _ => return false,
    }
    true
}

fn send_time(core: &Core, time: u64, duration: u64, jumped: bool) {
    let device = "ps4".to_owned();
    let action = if jumped {
        ActionPlayer::Seek { time, duration, device }
    } else {
        ActionPlayer::TimeChanged { time, duration, device }
    };
    dispatch(core, AppField::Player, Action::Player(action));
}

fn end(core: &Core, failed: bool) {
    if failed {
        dispatch(core, AppField::Player, Action::Player(ActionPlayer::PlaybackFailed));
    }
    dispatch(core, AppField::Player, Action::Unload);
}

/// Passes on what has been waiting for the description of the film.
fn catch_up(core: &Core, watching: &mut Watching) {
    let (known, loading) = {
        let player = &core.model().expect("model").player;
        let content = player.meta_item.as_ref().and_then(|m| m.content.as_ref());
        (player.library_item.is_some(), matches!(content, Some(Loadable::Loading)))
    };
    // When the description arrives, the player starts again with what the library knows.
    if loading {
        return;
    }
    if let (true, Some((time, duration))) = (known, watching.waiting) {
        watching.waiting = None;
        watching.placed = true;
        env::log(&format!("core: following the film from {time} ms on"));
        send_time(core, time, duration, true);
        // Says which episode it is, which a jump does not.
        send_time(core, time, duration, false);
    }
    if let Some(failed) = watching.ended.take() {
        end(core, failed);
    }
}

fn execute(core: &Core, command: Command, session: &mut Session, server: &mut Server) {
    let watching = &mut session.watching;
    match command {
        Command::Board => load_catalogs(core, || AppField::Board, vec![]),
        Command::BoardRows { from, to } => load_rows(core, AppField::Board, from, to),
        Command::Search { query } => {
            load_catalogs(
                core,
                || AppField::Search,
                vec![ExtraValue { name: SEARCH_EXTRA_NAME.to_owned(), value: query }],
            );
            load_rows(core, AppField::Search, 0, SEARCH_ROWS);
        }
        Command::Discover { wish } => {
            let selected = discover::request(&core.model().expect("model").ctx, &wish).map(|request| FiltersSelected { request });
            session.wish = Some(wish);
            match selected {
                Some(_) => dispatch(core, AppField::Discover, Action::Load(ActionLoad::CatalogWithFilters(selected))),
                None => dispatch(core, AppField::Discover, Action::Unload),
            }
            publish(core, &AppField::Discover, session, server);
        }
        Command::DiscoverMore => {
            let loading = core.model().expect("model").discover.catalog.iter().any(|p| matches!(p.content, None | Some(Loadable::Loading)));
            if !loading {
                dispatch(core, AppField::Discover, Action::CatalogWithFilters(ActionCatalogWithFilters::LoadNextPage));
            }
        }
        Command::Details { r#type, id, video } => {
            // The computer may have been switched on meanwhile.
            if server.state == State::Failed {
                server.check();
            }
            let film = (r#type == "movie").then(|| id.clone());
            let stream_path =
                video.or(film).map(|v| ResourcePath::without_extra(STREAM_RESOURCE_NAME, &r#type, &v));
            let meta_path = ResourcePath::without_extra(META_RESOURCE_NAME, &r#type, &id);
            dispatch(
                core,
                AppField::MetaDetails,
                Action::Load(ActionLoad::MetaDetails(MetaSelected { meta_path, stream_path, guess_stream: false })),
            );
        }
        Command::Languages { r#type, video } => {
            let path = ResourcePath::without_extra(SUBTITLES_RESOURCE_NAME, &r#type, &video);
            session.languages = Languages { video: video.clone(), ..Default::default() };
            let addons = core.model().expect("model").ctx.profile.addons.clone();
            for addon in addons.iter().filter(|a| a.manifest.is_resource_supported(&path)) {
                session.languages.waiting += 1;
                let answer = Console::addon_transport(&addon.transport_url).resource(&path);
                let video = video.clone();
                Console::exec_concurrent(async move {
                    let found = match answer.await {
                        // As the player: only https.
                        Ok(ResourceResponse::Subtitles { subtitles }) => {
                            Some(subtitles.into_iter().filter(|s| s.url.scheme() == "https").map(|s| s.lang).collect())
                        }
                        Ok(_) => None,
                        // It does not know this title.
                        Err(EnvError::Fetch(why)) if why == "HTTP 404" => Some(vec![]),
                        Err(_) => None,
                    };
                    let _ = commands().sender.unbounded_send(Command::LanguagesOf { video, found });
                });
            }
            publish_languages(&session.languages);
        }
        Command::LanguagesOf { video, found } => {
            let languages = &mut session.languages;
            if languages.video != video || languages.waiting == 0 {
                return;
            }
            languages.waiting -= 1;
            match found {
                Some(all) => all.into_iter().for_each(|l| *languages.found.entry(l).or_default() += 1),
                None => languages.failed = true,
            }
            publish_languages(languages);
        }
        Command::Ahead { r#type, id, video } => {
            let video = if video.is_empty() { &id } else { &video };
            let paths = [
                ResourcePath::without_extra(META_RESOURCE_NAME, &r#type, &id),
                ResourcePath::without_extra(STREAM_RESOURCE_NAME, &r#type, video),
            ];
            let addons = core.model().expect("model").ctx.profile.addons.clone();
            for path in &paths {
                for addon in addons.iter().filter(|a| a.manifest.is_resource_supported(path)) {
                    let (transport, path) = (Console::addon_transport(&addon.transport_url), path.clone());
                    Console::exec_concurrent(env::ahead(async move {
                        let _ = transport.resource(&path).await;
                    }));
                }
            }
        }
        Command::CloseDetails => dispatch(core, AppField::MetaDetails, Action::Unload),
        Command::Retry => {
            dispatch(core, AppField::Board, Action::Unload);
            load_catalogs(core, || AppField::Board, vec![]);
        }
        Command::PlayStarted { url } => {
            if let Some(failed) = watching.ended {
                end(core, failed);
            }
            *watching = Watching::default();
            let selected = playing(&core.model().expect("model").meta_details, server, &url);
            session.film = url;
            match selected {
                Some(selected) => {
                    dispatch(core, AppField::Player, Action::Load(ActionLoad::Player(Box::new(selected))));
                    // Without a word about the file the add-ons would not be asked for subtitles.
                    let video_params = Some(VideoParams {
                        hash: None,
                        size: None,
                        filename: None,
                        fps_milli: None,
                        embedded_subtitle_signature: None,
                    });
                    dispatch(core, AppField::Player, Action::Player(ActionPlayer::VideoParamsChanged { video_params }));
                }
                None => env::log("core: this film cannot be kept in the history"),
            }
        }
        Command::PlayAt { time, duration, jumped } => {
            if watching.placed {
                send_time(core, time, duration, jumped);
            } else {
                watching.waiting = Some((time, duration));
                catch_up(core, watching);
            }
            if watching.placed {
                keep_place(core, watching);
            }
        }
        Command::PlayEnded { failed } => {
            watching.ended = Some(failed);
            catch_up(core, watching);
        }
        Command::StopWatching { id } => dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::RewindLibraryItem(id))),
        Command::Forget { id } => dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::RemoveFromLibrary(id))),
        Command::CheckAddon { address } => match addon_address(&address) {
            Ok(transport_url) => {
                session.refused = None;
                let action = Action::Load(ActionLoad::AddonDetails(AddonSelected { transport_url }));
                dispatch(core, AppField::AddonDetails, action);
            }
            Err(error) => {
                session.refused = Some(error);
                publish(core, &AppField::AddonDetails, session, server);
            }
        },
        Command::CloseAddon => {
            session.refused = None;
            dispatch(core, AppField::AddonDetails, Action::Unload);
        }
        Command::InstallAddon => {
            let found = core.model().expect("model").addon_details.remote_addon.clone();
            if let Some(Loadable::Ready(addon)) = found.map(|a| a.content) {
                env::log(&format!("core: installing '{}'", addon.manifest.name));
                dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::InstallAddon(addon)));
            }
        }
        Command::RemoveAddon { url } => {
            let addons = core.model().expect("model").ctx.profile.addons.clone();
            if let Some(addon) = addons.into_iter().find(|a| a.transport_url.as_str() == url) {
                env::log(&format!("core: removing '{}'", addon.manifest.name));
                dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::UninstallAddon(addon)));
            }
        }
        Command::StandardAddons => {
            let installed = core.model().expect("model").ctx.profile.addons.clone();
            let signed_in = core.model().expect("model").ctx.profile.auth.is_some();
            for addon in standard_addons(signed_in).filter(|a| installed.iter().all(|i| i.manifest.id != a.manifest.id)) {
                dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::InstallAddon(addon)));
            }
        }
        Command::Watched { id, watched } => {
            let video = core.model().expect("model").meta_details.meta_items.iter().find_map(|m| match &m.content {
                Some(Loadable::Ready(meta)) => meta.videos.iter().find(|v| v.id == id).cloned(),
                _ => None,
            });
            if let Some(video) = video {
                let action = ActionMetaDetails::MarkVideoAsWatched(video, watched);
                dispatch(core, AppField::MetaDetails, Action::MetaDetails(action));
            }
        }
        Command::Save { saved } => {
            let (meta, id) = {
                let details = &core.model().expect("model").meta_details;
                let meta = details.meta_items.iter().find_map(|m| match &m.content {
                    Some(Loadable::Ready(meta)) => Some(meta.preview.clone()),
                    _ => None,
                });
                (meta, details.selected.as_ref().map(|s| s.meta_path.id.clone()))
            };
            match (saved, meta, id) {
                (true, Some(meta), _) => dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::AddToLibrary(meta))),
                (false, _, Some(id)) => dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::RemoveFromLibrary(id))),
                _ => {}
            }
        }
        Command::Keep { id, saved: false } => dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::RemoveFromLibrary(id))),
        Command::Keep { id, saved: true } => {
            let meta = {
                let model = core.model().expect("model");
                let found = listed(&model).find(|meta| meta.id == id).cloned();
                found
            };
            match meta {
                Some(meta) => dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::AddToLibrary(meta))),
                None => env::log("core: this title is in no list any more"),
            }
        }
        Command::SignIn => {
            session.account = AccountState::default();
            dispatch(core, AppField::Link, Action::Load(ActionLoad::Link));
        }
        Command::CheckSignIn => {
            let asking = matches!(core.model().expect("model").link.data, Some(Loadable::Loading));
            if !asking {
                dispatch(core, AppField::Link, Action::Link(ActionLink::ReadData));
            }
        }
        Command::CancelSignIn => dispatch(core, AppField::Link, Action::Unload),
        Command::SignOut => dispatch(core, AppField::Ctx, Action::Ctx(ActionCtx::Logout)),
        Command::Sync => {
            sync(core, session);
            publish(core, &AppField::Link, session, server);
        }
        Command::NotTold => {
            session.account.error = Some("Signed out here, but Stremio could not be told.".to_owned());
            publish(core, &AppField::Link, session, server);
        }
        Command::Server { address } => {
            server.set(&address);
            publish_server(core, session, server);
        }
        Command::Torrents { on } => {
            server.inside = on;
            publish(core, &AppField::MetaDetails, session, server);
        }
        Command::ServerChecked { address, result } => {
            if server.checked(&address, result) {
                publish_server(core, session, server);
            }
        }
        Command::Stop => {}
    }
}

/// The server, and the page that says what it can play.
fn publish_server(core: &Core, session: &mut Session, server: &Server) {
    match serde_json::to_string(server) {
        Ok(json) => env::publish("server", &json),
        Err(error) => env::log(&format!("view: server: {error}")),
    }
    publish(core, &AppField::MetaDetails, session, server);
}

fn publish(core: &Core, field: &AppField, session: &mut Session, server: &Server) {
    let model = core.model().expect("model");
    if *field == AppField::Ctx {
        let profile = &model.ctx.profile;
        let missing = standard_addons(profile.auth.is_some()).any(|s| profile.addons.iter().all(|a| a.manifest.id != s.manifest.id));
        for (part, json) in [
            ("addons", serde_json::to_string(&view::addons(&model.ctx, missing))),
            ("library", serde_json::to_string(&view::library(&model.ctx))),
            ("account", serde_json::to_string(&view::account(&model.ctx, &model.link, &session.account))),
        ] {
            match json {
                Ok(json) => env::publish(part, &json),
                Err(error) => env::log(&format!("view: {part}: {error}")),
            }
        }
    }
    if *field == AppField::Discover && session.wish.is_none() {
        return;
    }
    let (part, json) = match field {
        AppField::Board | AppField::ContinueWatching => {
            let mut board = view::catalogs(&model.board, &model.ctx);
            // Always there, so that the other rows keep their places; empty ones are hidden.
            board.rows.insert(0, view::continue_watching(&model.continue_watching));
            ("board", serde_json::to_string(&board))
        }
        AppField::Search => ("search", serde_json::to_string(&view::catalogs(&model.search, &model.ctx))),
        AppField::Discover => {
            let wish = session.wish.as_ref().expect("a wish");
            ("discover", serde_json::to_string(&discover::page(&model.discover, &model.ctx, wish)))
        }
        AppField::MetaDetails => ("details", serde_json::to_string(&view::details(&model.meta_details, &model.ctx, server))),
        AppField::AddonDetails => ("addon", serde_json::to_string(&view::addon_page(&model.addon_details, session.refused))),
        AppField::Link => ("account", serde_json::to_string(&view::account(&model.ctx, &model.link, &session.account))),
        AppField::Ctx => ("history", serde_json::to_string(&view::history(&model.ctx))),
        AppField::Player => ("subtitles", serde_json::to_string(&view::subtitles(&model.player, &model.ctx, &session.film))),
    };
    match json {
        Ok(json) if part == "subtitles" && json == session.subtitles => {}
        Ok(json) => {
            env::publish(part, &json);
            if part == "subtitles" {
                session.subtitles = json;
            }
        }
        Err(error) => env::log(&format!("view: {part}: {error}")),
    }
}

fn not_told(event: &RuntimeEvent<Console, App>) -> bool {
    matches!(event, RuntimeEvent::CoreEvent(Event::Error { source, .. }) if matches!(**source, Event::SessionDeleted { .. }))
}

async fn run(mut commands: UnboundedReceiver<Command>) {
    let mut signed_out = false;
    let mut server = Server::default();
    while run_until_signed_out(&mut commands, signed_out, &mut server).await {
        signed_out = true;
    }
}

/// False when the application ends. stremio-core cannot be given another library while it
/// runs, so signing out starts it again.
async fn run_until_signed_out(commands: &mut UnboundedReceiver<Command>, signed_out: bool, server: &mut Server) -> bool {
    let ctx = load_context(signed_out).await;
    env::log(&format!(
        "core: {} add-ons: {}",
        ctx.profile.addons.len(),
        ctx.profile.addons.iter().map(|a| a.manifest.name.as_str()).collect::<Vec<_>>().join(", ")
    ));
    let (continue_watching, _) = ContinueWatchingPreview::new(&ctx.library, &ctx.notifications);
    env::log(&format!("core: {} titles in the library, {} unfinished", ctx.library.items.len(), continue_watching.items.len()));
    let model = App {
        ctx,
        continue_watching,
        player: Default::default(),
        board: Default::default(),
        search: Default::default(),
        discover: Default::default(),
        meta_details: Default::default(),
        addon_details: Default::default(),
        link: Default::default(),
    };
    let (core, events) = Core::new(model, vec![], 1000);
    // Several changes often come at once; each part is only sent on once then.
    let mut events = events.ready_chunks(64).fuse();
    let mut session = Session::default();
    if core.model().expect("model").ctx.profile.auth.is_some() {
        sync(&core, &mut session);
    }
    publish(&core, &AppField::Ctx, &mut session, server);
    if signed_out {
        load_catalogs(&core, || AppField::Board, vec![]);
    }
    loop {
        select! {
            command = commands.next() => match command {
                None | Some(Command::Stop) => return false,
                Some(command) => execute(&core, command, &mut session, server),
            },
            batch = events.next() => {
                let mut changed: Vec<AppField> = vec![];
                let mut rest = batch.unwrap_or_default().into_iter();
                while let Some(event) = rest.next() {
                    match event {
                        RuntimeEvent::NewState(fields) => {
                            for field in fields {
                                if !changed.contains(&field) {
                                    changed.push(field);
                                }
                            }
                        }
                        RuntimeEvent::CoreEvent(event) => {
                            if let Event::Error { error, .. } = &event {
                                env::log(&format!("core: {}", serde_json::to_string(error).unwrap_or_default()));
                            }
                            if let Event::Error { source, .. } = &event {
                                if matches!(**source, Event::UserAuthenticated { .. }) {
                                    forget_guest().await;
                                }
                            }
                            let ended = matches!(event, Event::UserLoggedOut { .. });
                            if follow_account(&event, &mut session) && !changed.contains(&AppField::Link) {
                                changed.push(AppField::Link);
                            }
                            if ended {
                                // What is still under way there: Stremio is being told.
                                let mut left = futures::stream::iter(rest).chain(events.map(futures::stream::iter).flatten());
                                Console::exec_concurrent(async move {
                                    while let Some(event) = left.next().await {
                                        if not_told(&event) {
                                            env::log("core: Stremio could not be told of the sign-out");
                                            let _ = self::commands().sender.unbounded_send(Command::NotTold);
                                        }
                                    }
                                });
                                return true;
                            }
                        }
                    }
                }
                if changed.contains(&AppField::Player) {
                    catch_up(&core, &mut session.watching);
                }
                if changed.contains(&AppField::Link) {
                    take_key(&core, &mut session, server).await;
                }
                // The page of a title says where its film was left.
                if changed.contains(&AppField::Ctx) {
                    for field in [AppField::MetaDetails, AppField::AddonDetails] {
                        if !changed.contains(&field) {
                            changed.push(field);
                        }
                    }
                }
                changed.iter().for_each(|field| publish(&core, field, &mut session, server));
            },
        }
    }
}

/// # Safety
/// `host` must point to a complete `CoreHost`.
#[no_mangle]
pub unsafe extern "C" fn core_run(host: *const Host) {
    let mut pool = LocalPool::new();
    if !env::start(*host, pool.spawner()) {
        return;
    }
    // The process ends after this. In a test it would hide what failed.
    #[cfg(not(test))]
    std::panic::set_hook(Box::new(|info| env::log(&format!("core: PANIC {info}"))));
    let receiver = commands().receiver.lock().unwrap().take();
    if let Some(receiver) = receiver {
        pool.run_until(run(receiver));
    }
}

#[no_mangle]
pub extern "C" fn core_stop() {
    let _ = commands().sender.unbounded_send(Command::Stop);
}

/// # Safety
/// `json` must point to `size` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn core_command(json: *const u8, size: usize) {
    // Only our own screens write these.
    if let Ok(command) = serde_json::from_slice(std::slice::from_raw_parts(json, size)) {
        let _ = commands().sender.unbounded_send(command);
    }
}

/// # Safety
/// `body` must point to `size` readable bytes, or be null when `size` is 0.
#[no_mangle]
pub unsafe extern "C" fn core_fetch_done(id: u64, status: u32, body: *const u8, size: usize) {
    let body = if size == 0 { vec![] } else { std::slice::from_raw_parts(body, size).to_vec() };
    env::fetch_done(id, (status, body));
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;
    use std::ffi::c_void;

    // A console whose servers know one film and one series.
    #[derive(Default)]
    struct Console {
        stored: HashMap<String, Vec<u8>>,
        states: Vec<(String, serde_json::Value)>,
        logs: Vec<String>,
        /// `stored`, before there was an account.
        before: HashMap<String, Vec<u8>>,
        guest: Vec<u8>,
        /// `stored`, had the power gone after twenty minutes of the film: the library is as it was when it began.
        cut: HashMap<String, Vec<u8>>,
        /// How far the sign-in is that finds no room for `guest`.
        full_disk: u8,
        /// Address and body.
        requests: Vec<(String, String)>,
        step: usize,
    }

    unsafe fn text<'a>(data: *const u8, size: usize) -> &'a str {
        std::str::from_utf8(std::slice::from_raw_parts(data, size)).unwrap()
    }
    unsafe fn console<'a>(user: *mut c_void) -> &'a mut Console {
        &mut *(user as *mut Console)
    }

    fn answer(url: &str) -> (u32, &'static str) {
        if url.ends_with("/catalog/movie/top.json") {
            return (200, r#"{"metas":[{"id":"tt2285752","type":"movie","name":"A film","poster":"https://pictures/1","releaseInfo":"1999","background":"https://pictures/2","description":"Text","imdbRating":"8"}]}"#);
        }
        if url.ends_with("/catalog/movie/year/genre=1999.json") {
            return (200, r#"{"metas":[{"id":"tt1","type":"movie","name":"One","country":"USA, France"},{"id":"tt2","type":"movie","name":"Two","country":null}]}"#);
        }
        if url.ends_with("/catalog/movie/year/skip=2&genre=1999.json") {
            return (200, r#"{"metas":[{"id":"tt2","type":"movie","name":"Two"},{"id":"tt3","type":"movie","name":"Three","country":["Egypt"]}]}"#);
        }
        if url.ends_with("/catalog/movie/year/skip=4&genre=1999.json") {
            return (200, r#"{"metas":[{"id":"tt3","type":"movie","name":"Three"}]}"#);
        }
        if url.ends_with("/meta/movie/tt2285752.json") {
            return (200, r#"{"meta":{"id":"tt2285752","type":"movie","name":"A film","description":"Text","runtime":"90 min","country":"Egypt, USA",
                "links":[{"name":"7.5","category":"imdb","url":"https://imdb.com/"},{"name":"Drama","category":"Genres","url":"stremio:///x"},{"name":"An actor","category":"Cast","url":"stremio:///y"}]}}"#);
        }
        if url.contains("cdn.jsdelivr.net") && url.ends_with("/stream/movie/tt2285752.json") {
            return (200, r#"{"streams":[{"infoHash":"0123456789012345678901234567890123456789","name":"T"},
                {"url":"http://plain/a.mp4"},{"url":"https://films/a.mp4","name":"720p","behaviorHints":{"bingeGroup":"g"},"subtitles":[{"id":"1","lang":"ara","url":"https://films/a.srt"}]},
                {"url":"https://films/b.mp4","behaviorHints":{"notWebReady":true,"videoSize":734003200,"proxyHeaders":{"request":{"Referer":"x"}}}}]}"#);
        }
        if url.ends_with("/subtitles/movie/tt2285752.json") {
            return (200, r#"{"subtitles":[{"id":"7","lang":"ara","url":"https://subs/7","m":"i"},{"id":"8","lang":"eng","url":"https://subs/8","label":"Eight"}]}"#);
        }
        if url == "http://192.168.1.5:11470/settings" {
            return (200, r#"{"options":[],"values":{"serverVersion":"4.20.12"}}"#);
        }
        if url == "https://mine.example/key/manifest.json" {
            return (200, r#"{"id":"mine","version":"1.2.3","name":"Mine","types":["movie"],"resources":["catalog",{"name":"stream","types":["movie"]}],"catalogs":[{"type":"movie","id":"mine"}]}"#);
        }
        if url.contains("watchhub") {
            return (0, "no network");
        }
        (404, "")
    }

    /// Stremio's servers, as far as an account needs them. What comes from them is private.
    fn private_answer(url: &str, requests: &[(String, String)]) -> Option<String> {
        let path = url.strip_prefix("https://api.strem.io/api/").or(url.strip_prefix("https://link.stremio.com/api/v2/"))?;
        let item = |id: &str| {
            serde_json::json!({"_id": id, "name": "Kept", "type": "series", "removed": false, "temp": false,
                "_ctime": "2024-01-01T00:00:00Z", "_mtime": "2024-01-01T00:00:00Z",
                "state": {"lastWatched": null, "timeWatched": 0, "timeOffset": 0, "overallTimeWatched": 0, "timesWatched": 0,
                          "flaggedWatched": 0, "duration": 0, "video_id": null, "watched": null, "noNotif": false}})
        };
        let result = match path.split('?').next().unwrap() {
            "create" => serde_json::json!({"success": true, "code": "ABCD", "link": "https://link.stremio.com/ABCD", "qrcode": "https://link.stremio.com/qr?data=ABCD"}),
            "read" if requests.iter().filter(|r| r.0 == url).count() == 1 => {
                return Some(r#"{"error":{"code":101,"message":"Invalid or expired token"}}"#.to_owned());
            }
            "read" => serde_json::json!({"authKey": "SECRET-1"}),
            "loginWithToken" => serde_json::json!({"authKey": "SECRET-2", "user": {"_id": "u", "email": "someone@example.com",
                "lastModified": "2024-01-01T00:00:00Z", "dateRegistered": "2024-01-01T00:00:00Z", "premium_expire": null, "parent_id": null,
                "gdpr_consent": {"tos": true, "privacy": true, "marketing": false, "from": "web"}}}),
            "addonCollectionGet" => serde_json::json!({"addons": *OFFICIAL_ADDONS, "lastModified": "2024-01-01T00:00:00Z"}),
            "datastoreGet" => serde_json::json!([item("tt1")]),
            "datastoreMeta" => serde_json::json!([["tt1", 1704067200000u64]]),
            _ => serde_json::json!({"success": true}),
        };
        Some(serde_json::json!({ "result": result }).to_string())
    }

    extern "C" fn fetch(user: *mut c_void, id: u64, _: *const u8, _: usize, url: *const u8, n: usize, sent: *const u8, sent_size: usize, ahead: bool) {
        let (console, url, sent) = unsafe { (console(user), text(url, n), text(sent, sent_size)) };
        console.requests.push((url.to_owned(), sent.to_owned()));
        // Of what is asked for ahead, and only of that.
        assert_eq!(ahead, url.contains("tt9"), "{url}");
        if url.ends_with("/logout") && console.step == 20 {
            core_stop();
        }
        let private = private_answer(url, &console.requests);
        let (status, body) = private.as_ref().map_or_else(|| answer(url), |body| (200, body));
        unsafe { core_fetch_done(id, status, body.as_ptr(), body.len()) };
    }
    extern "C" fn load(user: *mut c_void, key: *const u8, n: usize, sink: *mut c_void, take: extern "C" fn(*mut c_void, *const u8, usize)) {
        if let Some(data) = unsafe { console(user).stored.get(text(key, n)) } {
            take(sink, data.as_ptr(), data.len());
        }
    }
    /// Only the first time.
    fn console_full(user: *mut c_void) -> bool {
        let step = unsafe { &mut console(user).full_disk };
        *step += u8::from(*step < 4);
        *step == 1
    }
    extern "C" fn store(user: *mut c_void, key: *const u8, n: usize, data: *const u8, size: usize) -> bool {
        let (stored, key) = unsafe { (&mut console(user).stored, text(key, n).to_owned()) };
        if data.is_null() {
            stored.remove(&key);
        } else {
            let data = unsafe { std::slice::from_raw_parts(data, size) }.to_vec();
            if key == "guest" {
                if console_full(user) {
                    return false;
                }
                unsafe { console(user) }.guest = data.clone();
            }
            let twenty = key == "place" && String::from_utf8_lossy(&data).contains("\"timeOffset\":1200000");
            if twenty {
                unsafe { console(user) }.cut.insert(key.clone(), data.clone());
            }
            stored.insert(key, data);
        }
        true
    }
    extern "C" fn log(user: *mut c_void, line: *const u8, n: usize) {
        let (console, line) = unsafe { (console(user), text(line, n)) };
        console.logs.push(line.to_owned());
        if line.starts_with("core: following") && console.step == 3 {
            console.cut = console.stored.clone();
        }
        // The film goes on once the library follows it.
        let on: &[(u64, bool)] = match (line.starts_with("core: following"), console.step) {
            (true, 3) => &[(1_200_000, false), (3_000_000, true), (3_060_000, false)],
            (true, 4) => &[(5_300_000, false)],
            _ => return,
        };
        for (time, jumped) in on {
            command(&format!(r#"{{"command":"play_at","time":{time},"duration":5400000,"jumped":{jumped}}}"#));
        }
        command(r#"{"command":"play_ended","failed":false}"#);
    }
    fn command(json: &str) {
        unsafe { core_command(json.as_ptr(), json.len()) };
    }
    // Goes through the application like a user, one step whenever the last is done.
    extern "C" fn state(user: *mut c_void, part: *const u8, n: usize, json: *const u8, size: usize) {
        let (console, part) = unsafe { (console(user), text(part, n)) };
        let json: serde_json::Value = serde_json::from_str(unsafe { text(json, size) }).unwrap();
        if part == "discover" && json["more"] == true {
            command(r#"{"command":"discover_more"}"#);
        }
        let done = match console.step {
            0 => part == "board" && json["rows"].as_array().is_some_and(|r| r.len() > 4),
            1 => part == "board" && json["rows"][2]["progress"] == "ready",
            2 => part == "details" && json["meta_loading"] == false && json["streams_loading"] == false,
            3 => part == "details" && json["resume_ms"] == 3_060_000,
            4 => part == "history" && json["rows"][0]["items"][0]["progress"] == 0,
            5 => part == "history" && json["rows"][0]["items"][0]["progress"] == 1,
            6 => part == "history" && json["rows"].as_array().is_some_and(|r| r.is_empty()),
            7 => part == "addon" && json["error"] != serde_json::Value::Null,
            8 => part == "addon" && json["addon"]["name"] == "Mine",
            // Its row comes last, and nothing of the others is asked for again.
            9 => part == "board" && json["rows"].as_array().unwrap().last().unwrap()["addon"] == "Mine",
            10 => part == "addons" && json["installed"][0]["name"] != "Open Films",
            11 => part == "addons" && json["standard_missing"] == false,
            12 => part == "account" && json["code"] == "ABCD",
            // Not confirmed yet.
            13 => part == "account" && json["asking"] == false,
            14 => part == "account" && json["user"] == "so***@example.com",
            15 => part == "details" && json["name"] == "A film" && json["saved"] == false,
            16 => part == "details" && json["saved"] == true,
            17 => part == "account" && json["syncing"] == false && json["error"] == serde_json::Value::Null,
            18 => part == "library" && json["rows"].as_array().unwrap().len() == 1,
            19 => part == "addons" && json["installed"].as_array().unwrap().iter().any(|a| a["name"] == "Open Films"),
            _ => false,
        };
        if console.step == 14 && part == "account" {
            // Nobody is signed in without their history put aside; then once more.
            if console.full_disk == 1 && json["error"].as_str().is_some_and(|e| e.starts_with("Not signed in")) {
                assert!(json["user"].is_null() && !console.requests.iter().any(|r| r.0.ends_with("/loginWithToken")));
                console.full_disk = 2;
                command(r#"{"command":"sign_in"}"#);
            } else if console.full_disk == 2 && json["code"] == "ABCD" {
                console.full_disk = 3;
                command(r#"{"command":"check_sign_in"}"#);
            }
        }
        console.states.push((part.to_owned(), json));
        if done {
            match console.step {
                0 => command(r#"{"command":"board_rows","from":0,"to":2}"#),
                1 => {
                    command(r#"{"command":"languages","type":"movie","video":"tt2285752"}"#);
                    command(r#"{"command":"ahead","type":"series","id":"tt9","video":"tt9:1:2"}"#);
                    command(r#"{"command":"details","type":"movie","id":"tt2285752"}"#)
                }
                // Until 51 minutes; then again from the beginning, nearly to the end; then a
                // moment only, over before its description is there. See log().
                2 | 3 => {
                    command(r#"{"command":"play_started","url":"https://films/a.mp4"}"#);
                    command(r#"{"command":"play_at","time":5000,"duration":5400000,"jumped":false}"#);
                }
                4 => {
                    command(r#"{"command":"play_started","url":"https://films/a.mp4"}"#);
                    command(r#"{"command":"play_at","time":54000,"duration":5400000,"jumped":false}"#);
                    command(r#"{"command":"play_ended","failed":false}"#);
                    // Without the server at home the console gets torrents itself, for a while.
                    command(r#"{"command":"server","address":""}"#);
                    command(r#"{"command":"torrents","on":true}"#);
                    command(r#"{"command":"server","address":"192.168.1.5"}"#);
                }
                5 => {
                    command(r#"{"command":"discover","wish":{"type":"movie","genre":"Crime","year":"1999"}}"#);
                    command(r#"{"command":"forget","id":"tt2285752"}"#)
                }
                6 => {
                    command(r#"{"command":"close_addon"}"#);
                    command(r#"{"command":"check_addon","address":"http://mine.example"}"#);
                }
                7 => command(r#"{"command":"check_addon","address":" stremio://mine.example/key/configure "}"#),
                8 => command(r#"{"command":"install_addon"}"#),
                9 => {
                    command(r#"{"command":"remove_addon","url":"https://v3-cinemeta.strem.io/manifest.json"}"#); // refused
                    command(&format!(r#"{{"command":"remove_addon","url":"{OPEN_FILMS_URL}"}}"#));
                }
                10 => command(r#"{"command":"standard_addons"}"#),
                11 => {
                    console.before = console.stored.clone();
                    command(r#"{"command":"sign_in"}"#);
                }
                12 | 13 => command(r#"{"command":"check_sign_in"}"#),
                14 => command(r#"{"command":"details","type":"movie","id":"tt2285752"}"#),
                15 => {
                    command(r#"{"command":"keep","id":"nowhere","saved":true}"#);
                    command(r#"{"command":"keep","id":"tt2285752","saved":true}"#)
                }
                16 => command(r#"{"command":"sync"}"#),
                17 => command(r#"{"command":"keep","id":"tt2285752","saved":false}"#),
                18 => command(r#"{"command":"sign_out"}"#),
                _ if console.requests.iter().any(|r| r.0.ends_with("/logout")) => core_stop(),
                _ => {}
            }
            console.step += 1;
        }
    }

    #[test]
    fn addresses_of_addons() {
        let ok = |text: &str| addon_address(text).unwrap().to_string();
        for text in ["a.b/manifest.json", "https://a.b", " stremio://a.b/configure ", "https://a.b/configure/", "a.b/manifest.json#x"] {
            assert_eq!(ok(text), "https://a.b/manifest.json", "{text}");
        }
        assert_eq!(ok("https://a.b/k=v%7C/manifest.json?x=1"), "https://a.b/k=v%7C/manifest.json?x=1");
        for text in ["", " ", "http://a.b", "ftp://a.b", "a", "https://", "https://u:p@a.b", "two words.x", "javascript:x"] {
            assert!(addon_address(text).is_err(), "{text}");
        }
    }

    #[test]
    fn removed_films_stay_away() {
        let mut profile = Profile::default();
        add_open_films(&mut profile, true);
        assert_eq!(profile.addons[0].manifest.name, "Open Films");
        profile.addons.swap(0, 1);
        add_open_films(&mut profile, false);
        assert_eq!(profile.addons[1].manifest.name, "Open Films");
        profile.addons.remove(1);
        add_open_films(&mut profile, false);
        assert!(profile.addons.iter().all(|a| a.manifest.name != "Open Films"));
    }

    /// Nothing is lost on the way to the disk and back.
    #[test]
    fn guest_is_kept_whole() {
        let item: LibraryItem = serde_json::from_value(serde_json::json!({"_id": "tt9", "name": "Mine", "type": "movie",
            "removed": false, "temp": false, "_ctime": null, "_mtime": "2024-01-01T00:00:00Z",
            "state": {"lastWatched": null, "timeWatched": 0, "timeOffset": 5, "overallTimeWatched": 0, "timesWatched": 0,
                      "flaggedWatched": 0, "duration": 9, "video_id": null, "watched": null, "noNotif": false}})).unwrap();
        let mut library = LibraryBucket::new(None, vec![item.clone()]);
        let later = |seconds: i64, uid: UID| {
            let mut item = item.clone();
            item.mtime += chrono::Duration::seconds(seconds);
            item.state.time_offset = 77;
            Place { uid, item }
        };
        // The place that was written down last, unless the library knows a newer one or it is another account's.
        for (place, want) in [(later(-1, None), 5), (later(1, serde_json::from_str("\"u\"").unwrap()), 5), (later(1, None), 77)] {
            let place = serde_json::from_slice(&serde_json::to_vec(&place).unwrap()).unwrap();
            add_place(&mut library, place);
            assert_eq!(library.items["tt9"].state.time_offset, want);
        }
        let guest = Guest { addons: vec![open_films()], library: LibraryBucket::new(None, vec![item]), streams: StreamsBucket::new(None) };
        let again: Guest = serde_json::from_slice(&serde_json::to_vec(&guest).unwrap()).unwrap();
        assert!(again.library == guest.library && again.addons == guest.addons && again.streams == guest.streams);
        assert_eq!(again.library.split_items_by_recent().0[0].state.time_offset, 5);
    }

    #[test]
    fn whole_way_to_a_stream() {
        let mut console = Console::default();
        let user = &mut console as *mut Console as *mut c_void;
        // The layout is that of CoreHost in stremio_core.h.
        let host = Host { user, fetch, load, store, state, log };
        command(r#"{"command":"no such thing"}"#);
        command(r#"{"command":"server","address":"192.168.1.5"}"#);
        command(r#"{"command":"board"}"#);
        unsafe { core_run(&host) };

        assert_eq!(console.step, 20, "{:?}", console.logs);
        // Before the add-ons changed.
        let earlier = |part: &str| {
            let states = console.states.iter().take_while(|s| s.0 != "addon" || s.1["error"].is_null());
            &states.filter(|s| s.0 == part).last().unwrap().1
        };
        let board = earlier("board");
        let row = &board["rows"][2];
        assert_eq!((&row["addon"], &row["index"]), (&"Cinemeta".into(), &1.into()));
        assert_eq!(row["items"][0]["poster"], "https://pictures/1");
        assert_eq!(row["items"][0]["background"], "https://pictures/2");
        assert_eq!(row["items"][0]["description"], "Text");
        assert_eq!(row["items"][0]["year"], "1999");
        assert!(board["rows"].as_array().unwrap().iter().all(|r| r["addon"] != "Local Files (without catalog support)"));
        // The last row asked for is loaded too, and none after it: the screen counts on it.
        assert_ne!(board["rows"][3]["progress"], "waiting");
        assert_eq!(board["rows"][4]["progress"], "waiting");
        assert_eq!(board["rows"][1]["progress"], "failed"); // its server says 404

        // The film was in the first row while it was unfinished.
        let unfinished = console.states.iter().filter(|s| s.0 == "board").map(|s| &s.1["rows"][0]);
        let film = unfinished.clone().find(|r| r["items"][0]["progress"] == 56).expect("unfinished film");
        assert_eq!((&film["type"], &film["items"][0]["note"]), (&"continue".into(), &"39 min left".into()));
        assert_eq!(unfinished.last().unwrap()["items"], serde_json::json!([]));
        let library: serde_json::Value = serde_json::from_slice(&console.before["library_recent"]).unwrap();
        assert_eq!(library["items"]["tt2285752"]["removed"], true);
        assert!(console.before["streams"].len() > 100);

        // A year leads to the list that knows it; every page until one brings nothing new.
        let discover = &console.states.iter().filter(|s| s.0 == "discover").last().unwrap().1;
        assert_eq!((&discover["list"], &discover["year_asked"], &discover["genre_asked"]), (&"com.linvo.cinemeta/year".into(), &true.into(), &false.into()));
        assert_eq!((&discover["genre"], &discover["types"][1], &discover["more"]), (&"Crime".into(), &"series".into(), &false.into()));
        assert!(discover["genres"].as_array().unwrap().iter().any(|g| g == "Drama"));
        let found: Vec<_> = discover["items"].as_array().unwrap().iter().map(|i| (&i["id"], &i["countries"])).collect();
        let made = serde_json::json!([["United States", "France"], [], ["Egypt"]]);
        assert_eq!(found, [(&"tt1".into(), &made[0]), (&"tt2".into(), &made[1]), (&"tt3".into(), &made[2])]);
        // What was asked for ahead: its description and its sources, once from each add-on that has them.
        let ahead: Vec<_> = console.requests.iter().filter(|r| r.0.contains("tt9")).map(|r| r.0.as_str()).collect();
        assert!(ahead.iter().any(|u| u.ends_with("/meta/series/tt9.json")));
        assert!(ahead.iter().any(|u| u.ends_with("/stream/series/tt9%3A1%3A2.json")));
        assert!(ahead.iter().all(|u| u.contains("/meta/") || u.contains("/stream/")));
        assert!(ahead.iter().all(|u| ahead.iter().filter(|v| v == &u).count() == 1));
        let languages: Vec<_> = console.states.iter().filter(|s| s.0 == "languages").map(|s| &s.1).collect();
        assert_eq!((&languages[0]["waiting"], &languages[0]["found"]), (&1.into(), &serde_json::json!({})));
        assert_eq!(*languages[1], serde_json::json!({"video":"tt2285752","waiting":0,"failed":false,"found":{"ara":1,"eng":1}}));
        let details = earlier("details");
        assert_eq!(details["resume_ms"], 0);
        assert_eq!((&details["rating"], &details["genres"][0]), (&"7.5".into(), &"Drama".into()));
        assert_eq!(details["cast"], serde_json::json!(["An actor"]));
        assert_eq!(details["countries"], serde_json::json!(["Egypt", "United States"]));
        let streams = details["streams"].as_array().unwrap();
        assert_eq!(streams.len(), 4);
        // The playable ones come first. The torrent comes from the server at home.
        let torrent = "http://192.168.1.5:11470/0123456789012345678901234567890123456789/-1?";
        assert_eq!((&streams[0]["url"], &streams[0]["server"], &streams[0]["reason"]), (&torrent.into(), &true.into(), &"".into()));
        assert_eq!(streams[0]["torrent"], false);
        let torrents: Vec<_> = console.states.iter().filter(|s| s.0 == "details").filter_map(|s| s.1["streams"].as_array()).flatten()
            .filter(|s| s["name"] == "T").map(|s| (s["torrent"] == true, s["url"].as_str().unwrap())).collect();
        assert!(torrents.contains(&(true, "torrent:0123456789012345678901234567890123456789/-1?")) && torrents.contains(&(false, "")));
        assert_eq!((&streams[1]["url"], &streams[1]["server"], &streams[1]["last"]), (&"https://films/a.mp4".into(), &false.into(), &true.into()));
        assert_eq!(streams[1]["subtitles"][0]["language"], "ara");
        assert_eq!((&streams[1]["group"], &streams[0]["group"]), (&"g".into(), &"".into()));
        let sizes: Vec<_> = streams.iter().filter_map(|s| s["size"].as_u64()).collect();
        assert_eq!(sizes, [734003200]);
        assert!(streams[2..].iter().all(|s| s["url"] == "" && s["reason"] != ""));
        assert_eq!(details["streams_failed"], serde_json::json!(["WatchHub"])); // others said 404
        assert!(console.stored.contains_key("schema_version"));
        let servers: Vec<_> = console.states.iter().filter(|s| s.0 == "server").map(|s| &s.1).collect();
        assert_eq!((&servers[0]["state"], &servers[1]["state"], &servers[1]["version"]), (&"checking".into(), &"ready".into(), &"4.20.12".into()));

        let last = |part: &str| &console.states.iter().filter(|s| s.0 == part).last().unwrap().1;
        let card = console.states.iter().find(|s| s.0 == "addon" && s.1["installed"] == true).unwrap();
        assert_eq!(card.1["addon"]["offers"][1], "stream");
        let names: Vec<_> = last("addons")["installed"].as_array().unwrap().iter().map(|a| a["name"].as_str().unwrap()).collect();
        assert!(names.contains(&"Cinemeta") && names.contains(&"Mine") && names.last() == Some(&"Open Films"), "{names:?}");
        assert!(!names.iter().any(|n| n.starts_with("Local Files")));
        assert!(console.stored.contains_key("profile"));
        // A refusal stays until the next address.
        let pages = console.states.iter().filter(|s| s.0 == "addon").map(|s| &s.1).skip_while(|p| p["error"].is_null());
        let next = pages.skip_while(|p| !p["error"].is_null()).next().unwrap();
        assert!(next["loading"] == true || next["addon"] != serde_json::Value::Null);
        // The addresses of add-ons may contain keys.
        assert!(console.logs.iter().all(|l| !l.contains("/key")), "{:?}", console.logs);

        // The account: its key goes to Stremio and into the profile, and is gone afterwards.
        let sent = |path: &str| console.requests.iter().filter(|r| r.0.ends_with(path)).map(|r| r.1.as_str()).collect::<Vec<_>>();
        assert!(sent("/loginWithToken")[0].contains("SECRET-1") && sent("/logout")[0].contains("SECRET-2"));
        let saved: serde_json::Value = serde_json::from_str(sent("/datastorePut")[0]).unwrap();
        assert_eq!((&saved["changes"][0]["_id"], &saved["changes"][0]["temp"]), (&"tt2285752".into(), &false.into()));
        assert!(console.requests.iter().all(|r| !r.0.contains("SECRET")));
        assert!(console.requests.iter().all(|r| !r.1.contains("SECRET") || r.0.starts_with("https://api.strem.io/api/")));
        assert!(console.requests.iter().all(|r| !r.1.contains("openfilms") && !r.1.contains("jsdelivr"))); // not in the account
        let logs = console.logs.join("\n");
        assert!(logs.contains("core: signed out") && !logs.contains("SECRET") && !logs.contains("ABCD") && !logs.contains("someone"), "{logs}");
        assert!(console.states.iter().all(|s| !s.1.to_string().contains("SECRET") && !s.1.to_string().contains("someone")));
        let stored: String = console.stored.values().map(|v| String::from_utf8_lossy(v)).collect();
        assert!(!stored.contains("SECRET") && !stored.contains("someone") && !stored.contains("tt1\""));
        assert_eq!(console.full_disk, 4);
        // What the console had before is back.
        assert!(console.before.contains_key("place") && !console.stored.contains_key("place"));
        assert!(!console.stored.contains_key("guest") && logs.contains("before the account is back"));
        let json = |stored: &HashMap<String, Vec<u8>>, key: &str| serde_json::from_slice::<serde_json::Value>(&stored[key]).unwrap();
        assert_eq!(json(&console.stored, "library_recent"), json(&console.before, "library_recent"));
        let guest: serde_json::Value = serde_json::from_slice(&console.guest).unwrap();
        assert_eq!(json(&console.stored, "streams"), guest["streams"]);
        assert_eq!(json(&console.stored, "profile")["addons"], json(&console.before, "profile")["addons"]);
        let library = console.states.iter().filter(|s| s.0 == "library").map(|s| &s.1);
        assert!(library.clone().any(|l| l["rows"][0]["items"][0]["id"] == "tt2285752" && l["rows"][0]["items"][1]["name"] == "Kept"));
        assert_eq!(library.last().unwrap()["rows"], serde_json::json!([]));

        // The add-on's own subtitles, asked for once per film and gone after it.
        let subtitles: Vec<_> = console.states.iter().filter(|s| s.0 == "subtitles").map(|s| &s.1).collect();
        let full = subtitles.iter().find(|s| s["files"].as_array().unwrap().len() == 2).expect("subtitles");
        assert_eq!((&full["url"], &full["loading"]), (&"https://films/a.mp4".into(), &false.into()));
        assert_eq!(full["files"][0], serde_json::json!({"language":"ara","url":"https://subs/7","addon":"OpenSubtitles v3","label":null}));
        assert_eq!(full["files"][1]["label"], "Eight");
        assert_eq!(*subtitles.last().unwrap(), &serde_json::json!({"url":null,"loading":false,"files":[]}));
        assert!(console.logs[0].contains("Open Films"));

        // The power went in the middle of the film: it goes on from there, also if another one is started first.
        let offset = |stored: &HashMap<String, Vec<u8>>| {
            stored.get("library_recent").and_then(|_| json(stored, "library_recent")["items"]["tt2285752"]["state"]["timeOffset"].as_u64())
        };
        assert!(offset(&console.cut).unwrap_or(0) < 1_200_000 && console.cut.contains_key("place"));
        console.stored = console.cut.clone();
        let ctx = LocalPool::new().run_until(load_context(false));
        assert_eq!(ctx.library.items["tt2285752"].state.time_offset, 1_200_000);
        assert_eq!(offset(&console.stored), Some(1_200_000));
    }
}
