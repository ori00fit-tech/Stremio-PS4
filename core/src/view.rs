//! What the screens show, as JSON. Kept small: the console draws it, stremio-core
//! keeps the rest. Read by src/stremio/content.cpp.
use std::borrow::Cow;

use serde::Serialize;
use stremio_core::constants::{GENRES_LINK_CATEGORY, IMDB_LINK_CATEGORY};
use stremio_core::models::addon_details::AddonDetails;
use stremio_core::models::catalogs_with_extra::CatalogsWithExtra;
use stremio_core::models::common::{Loadable, ResourceError};
use stremio_core::models::continue_watching_preview::ContinueWatchingPreview;
use stremio_core::models::ctx::Ctx;
use stremio_core::models::link::Link;
use stremio_core::models::meta_details::MetaDetails;
use stremio_core::models::player::Player;
use stremio_core::runtime::EnvError;
use stremio_core::types::addon::Descriptor;
use stremio_core::types::api::LinkAuthKey;
use stremio_core::types::library::LibraryItem;
use stremio_core::types::resource::{MetaItem, MetaItemPreview, Stream, StreamSource};
use url::Url;

use crate::server::{Server, State};
use crate::AccountState;

/// Without the names stremio-core puts before it.
pub fn reason(error: &impl ToString) -> String {
    let text = error.to_string();
    ["Env: ", "Failed to fetch: "].iter().fold(text.as_str(), |t, name| t.strip_prefix(name).unwrap_or(t)).to_owned()
}

const ITEMS_PER_ROW: usize = 60;
/// Of the library, by type.
const SAVED_PER_ROW: usize = 300;
/// Films left earlier than this start again.
const WORTH_RESUMING_MS: u64 = 10_000;
/// Stremio's server on the same machine: there is none.
const LOCAL_SERVER: &str = "127.0.0.1";

#[derive(Serialize, PartialEq)]
#[serde(rename_all = "lowercase")]
pub enum Progress {
    Waiting, // not asked for yet
    Loading,
    Ready,
    Failed,
}

#[derive(Serialize)]
pub struct Catalogs<'a> {
    query: Option<&'a str>,
    pub rows: Vec<Row<'a>>,
}

#[derive(Serialize)]
pub struct Row<'a> {
    /// Its number for `board_rows`.
    index: usize,
    title: String,
    r#type: &'a str,
    addon: &'a str,
    progress: Progress,
    error: Option<String>,
    items: Vec<Item<'a>>,
}

#[derive(Serialize, Default)]
pub struct Item<'a> {
    id: &'a str,
    r#type: &'a str,
    name: &'a str,
    year: Option<&'a str>,
    poster: Option<&'a Url>,
    /// Percent of it that was seen.
    progress: u32,
    /// Shown instead of the year.
    note: String,
    /// The episode to go on with.
    video: Option<&'a str>,
    /// The user put it into the library.
    saved: bool,
    background: Option<&'a Url>,
    runtime: Option<&'a str>,
    rating: Option<&'a str>,
    /// Its beginning: there are thousands of these.
    description: Option<Cow<'a, str>>,
    genres: Vec<&'a str>,
    /// Only in lists that are looked through.
    countries: Vec<String>,
}

#[derive(Serialize, Default)]
pub struct Details<'a> {
    id: &'a str,
    r#type: &'a str,
    /// The film or episode whose streams are listed.
    video: Option<&'a str>,
    meta_loading: bool,
    meta_error: Option<String>,
    name: &'a str,
    year: Option<&'a str>,
    runtime: Option<&'a str>,
    rating: Option<&'a str>,
    genres: Vec<&'a str>,
    cast: Vec<&'a str>,
    description: Option<&'a str>,
    poster: Option<&'a Url>,
    background: Option<&'a Url>,
    videos: Vec<Video<'a>>,
    streams_loading: bool,
    /// Add-ons that did not answer.
    streams_failed: Vec<&'a str>,
    streams: Vec<StreamView<'a>>,
    /// Where `video` was left, 0: nowhere.
    resume_ms: u64,
    /// In the library.
    saved: bool,
}

#[derive(Serialize)]
struct Video<'a> {
    id: &'a str,
    title: &'a str,
    /// 0 for specials and what is not in seasons.
    season: u32,
    episode: u32,
    released: Option<String>,
    watched: bool,
    /// Only while episodes are chosen, or of the chosen one: with the streams this is told
    /// again for every add-on that answers.
    overview: Option<Cow<'a, str>>,
    thumbnail: Option<&'a str>,
}

#[derive(Serialize)]
struct StreamView<'a> {
    addon: &'a str,
    name: &'a str,
    description: &'a str,
    /// Empty when we cannot play it; then `reason` says why.
    url: Cow<'a, str>,
    reason: &'static str,
    /// It comes from the streaming server.
    server: bool,
    /// The console gets it from others who share it.
    torrent: bool,
    subtitles: Vec<SubtitlesView<'a>>,
    /// Played last time.
    last: bool,
    /// The same in every episode of one release.
    group: &'a str,
    /// Bytes, when the add-on says it.
    size: Option<u64>,
}

#[derive(Serialize)]
struct SubtitlesView<'a> {
    language: &'a str,
    url: &'a str,
}

/// What the add-ons have for the film that is being played.
#[derive(Serialize)]
pub struct AddonSubtitles<'a> {
    /// Of the film.
    url: Option<&'a str>,
    loading: bool,
    files: Vec<AddonSubtitlesFile<'a>>,
}

#[derive(Serialize)]
struct AddonSubtitlesFile<'a> {
    language: &'a str,
    url: &'a str,
    addon: &'a str,
    label: Option<&'a str>,
}

pub fn subtitles<'a>(player: &'a Player, ctx: &'a Ctx, film: &'a str) -> AddonSubtitles<'a> {
    let mut view = AddonSubtitles { url: None, loading: false, files: vec![] };
    if player.selected.is_some() {
        view.url = Some(film);
    }
    for source in &player.subtitles {
        match &source.content {
            Some(Loadable::Loading) => view.loading = true,
            Some(Loadable::Ready(files)) => view.files.extend(files.iter().filter(|f| f.url.scheme() == "https").map(|f| {
                AddonSubtitlesFile {
                    language: &f.lang,
                    url: f.url.as_str(),
                    addon: addon_name(ctx, &source.request.base),
                    label: f.label.as_deref(),
                }
            })),
            _ => {}
        }
    }
    view
}

#[derive(Serialize)]
pub struct Addons<'a> {
    installed: Vec<AddonView<'a>>,
    /// One of those of a new console was removed.
    standard_missing: bool,
    /// The list of the account is not known: it must not be replaced.
    locked: bool,
}

#[derive(Serialize)]
struct AddonView<'a> {
    url: &'a str,
    name: &'a str,
    version: String,
    description: &'a str,
    /// What it has, in the order of the manifest: "catalog", "stream"...
    offers: Vec<&'a str>,
    /// stremio-core refuses to remove it.
    protected: bool,
    /// Its streams are torrents, which need the streaming server.
    torrents: bool,
}

/// An add-on that is not installed yet, or the reason why there is none.
#[derive(Serialize, Default)]
pub struct AddonPage<'a> {
    loading: bool,
    error: Option<String>,
    /// It cannot be installed as it is.
    needs_configuration: bool,
    installed: bool,
    addon: Option<AddonView<'a>>,
}

impl<'a> AddonView<'a> {
    fn new(addon: &'a Descriptor) -> Self {
        let manifest = &addon.manifest;
        AddonView {
            url: addon.transport_url.as_str(),
            name: &manifest.name,
            version: manifest.version.to_string(),
            description: manifest.description.as_deref().unwrap_or(""),
            offers: manifest.resources.iter().map(|r| r.name()).collect(),
            protected: addon.flags.protected,
            torrents: manifest.behavior_hints.p2p,
        }
    }
}

pub fn addons(ctx: &Ctx, standard_missing: bool) -> Addons<'_> {
    let ours = ctx.profile.addons.iter().filter(|a| a.transport_url.host_str() != Some(LOCAL_SERVER));
    Addons { installed: ours.map(AddonView::new).collect(), standard_missing, locked: ctx.profile.addons_locked }
}

pub fn addon_page<'a>(model: &'a AddonDetails, refused: Option<&str>) -> AddonPage<'a> {
    let mut page = AddonPage { error: refused.map(str::to_owned), ..Default::default() };
    if refused.is_some() {
        return page;
    }
    match model.remote_addon.as_ref().map(|a| &a.content) {
        None => {}
        Some(Loadable::Loading) => page.loading = true,
        Some(Loadable::Ready(addon)) => {
            page.needs_configuration = addon.manifest.behavior_hints.configuration_required;
            page.installed = model.local_addon.is_some();
            page.addon = Some(AddonView::new(addon));
        }
        Some(Loadable::Err(EnvError::Fetch(error))) => page.error = Some(error.clone()),
        Some(Loadable::Err(_)) => page.error = Some("There is no add-on at this address".to_owned()),
    }
    page
}

/// Some add-ons say it this way when they have nothing for a title.
fn is_missing(error: &EnvError) -> bool {
    matches!(error, EnvError::Fetch(text) if text == "HTTP 404")
}

fn addon<'a>(ctx: &'a Ctx, base: &Url) -> Option<&'a Descriptor> {
    ctx.profile.addons.iter().find(|a| a.transport_url == *base)
}

fn addon_name<'a>(ctx: &'a Ctx, base: &Url) -> &'a str {
    addon(ctx, base).map_or("", |a| &a.manifest.name)
}

fn links<'a>(meta: &'a MetaItemPreview, category: &'a str) -> impl Iterator<Item = &'a str> {
    meta.links.iter().filter(move |l| l.category == category).map(|l| l.name.as_str())
}

/// About `most` characters, whole words.
fn beginning(text: &str, most: usize) -> Cow<'_, str> {
    let Some((end, _)) = text.char_indices().nth(most) else {
        return text.into();
    };
    let cut = &text[..end];
    let cut = cut.rfind(char::is_whitespace).map_or(cut, |space| cut[..space].trim_end());
    format!("{cut}...").into()
}

impl<'a> Item<'a> {
    fn new(meta: &'a MetaItemPreview) -> Self {
        Item {
            id: &meta.id,
            r#type: &meta.r#type,
            name: &meta.name,
            year: meta.release_info.as_deref(),
            poster: meta.poster.as_ref(),
            background: meta.background.as_ref(),
            runtime: meta.runtime.as_deref(),
            rating: links(meta, IMDB_LINK_CATEGORY).next(),
            description: meta.description.as_deref().map(|text| beginning(text, 280)),
            genres: links(meta, GENRES_LINK_CATEGORY).take(3).collect(),
            ..Default::default()
        }
    }

    /// With where it was made.
    pub fn made(meta: &'a MetaItemPreview) -> Self {
        Item { countries: crate::env::countries(&meta.id), ..Item::new(meta) }
    }

    fn kept(item: &'a LibraryItem, note: String) -> Self {
        Item {
            id: &item.id,
            r#type: &item.r#type,
            name: &item.name,
            poster: item.poster.as_ref(),
            progress: item.progress().min(100.0) as u32,
            note,
            video: item.state.video_id.as_deref().filter(|v| *v != item.id),
            saved: is_saved(item),
            ..Default::default()
        }
    }
}

/// "2x5" from "tt0123456:2:5".
fn episode(video: &str) -> Option<String> {
    let mut parts = video.rsplit(':');
    let (episode, season) = (parts.next()?.parse::<u32>().ok()?, parts.next()?.parse::<u32>().ok()?);
    parts.next()?;
    Some(format!("{season}x{episode}"))
}

/// `r#type` "continue" tells the screen which row it is.
pub fn continue_watching(model: &ContinueWatchingPreview) -> Row<'_> {
    let items = model.items.iter().map(|item| {
        let item = &item.library_item;
        let left = item.state.duration.saturating_sub(item.state.time_offset) / 60_000;
        // stremio-core puts 1 ms when an episode is over and the next one is due.
        let state = if item.state.time_offset <= 1 { "next".to_owned() } else { format!("{} min left", left.max(1)) };
        let episode = item.state.video_id.as_deref().filter(|v| *v != item.id).and_then(episode);
        let note = episode.map_or_else(|| state.clone(), |e| format!("{e}, {state}"));
        Item::kept(item, note)
    });
    Row {
        index: 0,
        title: "Continue watching".to_owned(),
        r#type: "continue",
        addon: "",
        progress: Progress::Ready,
        error: None,
        items: items.collect(),
    }
}

/// Everything that was played, the last first, films and series apart.
pub fn history(ctx: &Ctx) -> Catalogs<'_> {
    let mut seen: Vec<_> = ctx
        .library
        .items
        .values()
        .filter(|item| !item.removed || item.temp)
        .filter_map(|item| item.state.last_watched.map(|at| (at, item)))
        .collect();
    seen.sort_by(|a, b| b.0.cmp(&a.0));
    let items = seen.into_iter().map(|(at, item)| (item, at.format("%-d %b %Y").to_string()));
    Catalogs { query: None, rows: by_type("Watched", items, ITEMS_PER_ROW) }
}

fn is_saved(item: &LibraryItem) -> bool {
    !item.removed && !item.temp && item.r#type != "other"
}

/// What the user put there, the last added or played first.
pub fn library(ctx: &Ctx) -> Catalogs<'_> {
    let mut saved: Vec<_> = ctx.library.items.values().filter(|item| is_saved(item)).collect();
    saved.sort_by_key(|item| (std::cmp::Reverse(item.state.last_watched.max(item.ctime)), &item.id));
    let items = saved.into_iter().map(|item| (item, String::new()));
    Catalogs { query: None, rows: by_type("Library", items, SAVED_PER_ROW) }
}

fn by_type<'a>(title: &str, items: impl Iterator<Item = (&'a LibraryItem, String)>, most: usize) -> Vec<Row<'a>> {
    let mut rows: Vec<Row> = vec![];
    for (item, note) in items {
        let row = match rows.iter().position(|r| r.r#type == item.r#type) {
            Some(row) => row,
            None => {
                rows.push(Row {
                    index: rows.len(),
                    title: title.to_owned(),
                    r#type: &item.r#type,
                    addon: "",
                    progress: Progress::Ready,
                    error: None,
                    items: vec![],
                });
                rows.len() - 1
            }
        };
        if rows[row].items.len() < most {
            rows[row].items.push(Item::kept(item, note));
        }
    }
    rows
}

#[derive(Serialize)]
pub struct Account<'a> {
    /// Only enough of the address to know which one it is: people send photos of the screen.
    user: Option<String>,
    saved: usize,
    /// To confirm at `address`; `picture` is that as a QR code.
    code: Option<&'a str>,
    address: Option<&'a str>,
    picture: Option<&'a str>,
    /// Waiting for an answer about the code.
    asking: bool,
    signing_in: bool,
    syncing: bool,
    error: Option<String>,
}

fn masked(email: &str) -> String {
    let (name, server) = email.split_once('@').unwrap_or((email, ""));
    let start: String = name.chars().take(2).collect();
    if server.is_empty() { format!("{start}***") } else { format!("{start}***@{server}") }
}

pub fn account<'a>(ctx: &'a Ctx, link: &'a Link<LinkAuthKey>, state: &AccountState) -> Account<'a> {
    let code = match &link.code {
        Some(Loadable::Ready(code)) => Some(code),
        _ => None,
    };
    let failed = match &link.code {
        Some(Loadable::Err(error)) => Some(reason(error)),
        _ => None,
    };
    Account {
        user: ctx.profile.auth.as_ref().map(|a| masked(&a.user.email)),
        saved: ctx.library.items.values().filter(|item| is_saved(item)).count(),
        code: code.map(|c| c.code.as_str()),
        address: code.map(|c| c.link.trim_start_matches("https://").trim_end_matches(&c.code).trim_end_matches('/')),
        picture: code.map(|c| c.qrcode.as_str()),
        asking: matches!(link.code, Some(Loadable::Loading)) || matches!(link.data, Some(Loadable::Loading)),
        signing_in: state.signing_in,
        syncing: state.syncing,
        error: failed.or_else(|| state.error.clone()),
    }
}

pub fn catalogs<'a>(model: &'a CatalogsWithExtra, ctx: &'a Ctx) -> Catalogs<'a> {
    let query = model.selected.as_ref().and_then(|s| s.extra.iter().find(|e| e.name == "search"));
    let rows = model.catalogs.iter().enumerate().filter_map(|(index, pages)| {
        let first = pages.first()?;
        if first.request.base.host_str() == Some(LOCAL_SERVER) {
            return None;
        }
        let path = &first.request.path;
        let descriptor = addon(ctx, &first.request.base);
        let title = descriptor
            .and_then(|a| a.manifest.catalogs.iter().find(|c| c.id == path.id && c.r#type == path.r#type))
            .and_then(|c| c.name.clone())
            .unwrap_or_else(|| path.id.clone());
        let (progress, error) = match &first.content {
            None => (Progress::Waiting, None),
            Some(Loadable::Loading) => (Progress::Loading, None),
            Some(Loadable::Ready(_)) => (Progress::Ready, None),
            // The add-on answered, with nothing; the screen leaves such rows out.
            Some(Loadable::Err(ResourceError::EmptyContent)) => (Progress::Ready, None),
            Some(Loadable::Err(error)) => (Progress::Failed, Some(reason(error))),
        };
        let items = pages
            .iter()
            .filter_map(|page| match &page.content {
                Some(Loadable::Ready(items)) => Some(items),
                _ => None,
            })
            .flatten()
            .take(ITEMS_PER_ROW)
            .map(Item::new)
            .collect();
        Some(Row {
            index,
            title,
            r#type: &path.r#type,
            addon: descriptor.map_or("", |a| &a.manifest.name),
            progress,
            error,
            items,
        })
    });
    Catalogs { query: query.map(|e| e.value.as_str()), rows: rows.collect() }
}

fn stream<'a>(addon: &'a str, stream: &'a Stream, server: &Server) -> StreamView<'a> {
    let film = matches!(stream.source, StreamSource::Torrent { .. }).then(|| server.film(stream));
    let (url, reason) = match &stream.source {
        StreamSource::Url { .. } if stream.behavior_hints.proxy_headers.is_some() => {
            ("", "needs special request headers")
        }
        StreamSource::Url { url } if url.scheme() == "https" => (url.as_str(), ""),
        StreamSource::Url { url } if url.scheme() == "http" => ("", "address without encryption"),
        StreamSource::Url { .. } => ("", "unknown kind of address"),
        StreamSource::YouTube { .. } => ("", "YouTube"),
        StreamSource::Torrent { .. } => ("", film.as_ref().and_then(|f| f.as_ref().err()).copied().unwrap_or("")),
        StreamSource::External { .. } => ("", "opens another application"),
        _ => ("", "not supported yet"),
    };
    StreamView {
        addon,
        name: stream.name.as_deref().unwrap_or(""),
        description: stream.description.as_deref().unwrap_or(""),
        server: matches!(film, Some(Ok(_))) && server.state != State::None,
        torrent: matches!(film, Some(Ok(_))) && server.state == State::None,
        url: film.and_then(Result::ok).map_or(Cow::Borrowed(url), Cow::Owned),
        reason,
        subtitles: stream
            .subtitles
            .iter()
            .map(|s| SubtitlesView { language: &s.lang, url: s.url.as_str() })
            .collect(),
        last: false,
        group: stream.behavior_hints.binge_group.as_deref().unwrap_or(""),
        size: stream.behavior_hints.video_size,
    }
}

pub fn details<'a>(model: &'a MetaDetails, ctx: &'a Ctx, server: &Server) -> Details<'a> {
    let Some(selected) = &model.selected else {
        return Details::default();
    };
    let mut view = Details {
        id: &selected.meta_path.id,
        r#type: &selected.meta_path.r#type,
        video: selected.stream_path.as_ref().map(|p| p.id.as_str()),
        ..Default::default()
    };

    // The first add-on that knows it; the errors only count when none does.
    let ready = model.meta_items.iter().find_map(|m| match &m.content {
        Some(Loadable::Ready(meta)) => Some(meta),
        _ => None,
    });
    match ready {
        Some(meta) => fill(&mut view, meta),
        None => {
            view.meta_loading = model.meta_items.iter().any(|m| matches!(m.content, Some(Loadable::Loading)));
            if !view.meta_loading {
                view.meta_error = Some(
                    model
                        .meta_items
                        .iter()
                        .find_map(|m| match &m.content {
                            Some(Loadable::Err(error)) => Some(reason(error)),
                            _ => None,
                        })
                        .unwrap_or_else(|| "no add-on knows this title".to_owned()),
                );
            }
        }
    }

    if let Some(watched) = &model.watched {
        view.videos.iter_mut().for_each(|v| v.watched = watched.get_video(v.id));
    }
    view.saved = ctx.library.items.get(view.id).is_some_and(is_saved);
    let state = ctx.library.items.get(view.id).filter(|item| !item.removed || item.temp).map(|item| &item.state);
    if let Some(state) = state.filter(|s| s.video_id.as_deref() == view.video && s.time_offset >= WORTH_RESUMING_MS) {
        view.resume_ms = state.time_offset;
    }
    let last = model.last_used_stream.as_ref().and_then(|l| match &l.content {
        Some(Loadable::Ready(Some(stream))) => Some((&l.request.base, stream)),
        _ => None,
    });

    for source in model.meta_streams.iter().chain(&model.streams) {
        match &source.content {
            Some(Loadable::Loading) => view.streams_loading = true,
            Some(Loadable::Ready(streams)) => {
                let name = addon_name(ctx, &source.request.base);
                view.streams.extend(streams.iter().map(|s| StreamView {
                    last: last == Some((&source.request.base, s)),
                    ..stream(name, s, server)
                }));
            }
            Some(Loadable::Err(ResourceError::Env(error)))
                if source.request.base.host_str() != Some(LOCAL_SERVER) && !is_missing(error) =>
            {
                view.streams_failed.push(addon_name(ctx, &source.request.base));
            }
            _ => {} // not asked, or it has none
        }
    }
    view.streams.sort_by_key(|s| s.url.is_empty()); // stable: keeps the add-ons' order
    view
}

fn fill<'a>(view: &mut Details<'a>, meta: &'a MetaItem) {
    let preview = &meta.preview;
    view.name = &preview.name;
    view.year = preview.release_info.as_deref();
    view.runtime = preview.runtime.as_deref();
    view.rating = links(preview, IMDB_LINK_CATEGORY).next();
    view.genres = links(preview, GENRES_LINK_CATEGORY).collect();
    view.cast = links(preview, "Cast").take(4).collect();
    view.description = preview.description.as_deref();
    let chosen = view.video;
    view.poster = preview.poster.as_ref();
    view.background = preview.background.as_ref();
    view.videos = meta
        .videos
        .iter()
        .map(|v| {
            let (season, episode) = v.series_info.as_ref().map_or((0, 0), |s| (s.season, s.episode));
            Video {
                id: &v.id,
                title: &v.title,
                season,
                episode,
                released: v.released.map(|d| d.format("%Y-%m-%d").to_string()),
                watched: false,
                overview: v.overview.as_deref().filter(|_| chosen.map_or(true, |id| id == v.id)).map(|text| beginning(text, 220)),
                thumbnail: v.thumbnail.as_deref().filter(|_| chosen.map_or(true, |id| id == v.id)),
            }
        })
        .collect();
    view.videos.sort_by_key(|v| (v.season == 0, v.season, v.episode)); // specials last
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn whole_words() {
        assert_eq!(beginning("Short", 10), "Short");
        assert_eq!(beginning("One two three", 9), "One two...");
        assert_eq!(beginning("\u{645}\u{631}\u{62d}\u{628}\u{627}", 3), "\u{645}\u{631}\u{62d}...");
    }

    #[test]
    fn episodes_tell_what_is_shown() {
        let meta: MetaItem = serde_json::from_value(serde_json::json!({"id": "tt1", "type": "series", "name": "Show", "videos": [
            {"id": "tt1:1:1", "title": "One", "season": 1, "episode": 1, "overview": "First", "thumbnail": "https://p/1", "released": "2024-01-01T00:00:00Z"},
            {"id": "tt1:1:2", "title": "Two", "season": 1, "episode": 2, "overview": "Second", "thumbnail": "https://p/2", "released": "2024-01-02T00:00:00Z"}]}))
        .unwrap();
        let mut view = Details::default();
        fill(&mut view, &meta);
        assert_eq!((view.videos[1].overview.as_deref(), view.videos[1].thumbnail), (Some("Second"), Some("https://p/2")));
        let mut view = Details { video: Some("tt1:1:1"), ..Default::default() };
        fill(&mut view, &meta);
        assert_eq!((view.videos[0].overview.as_deref(), view.videos[1].overview.as_deref()), (Some("First"), None));
    }
}
