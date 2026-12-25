//! What the screens show, as JSON. Kept small: the console draws it, stremio-core
//! keeps the rest. Read by src/stremio/content.cpp.
use serde::Serialize;
use stremio_core::constants::{GENRES_LINK_CATEGORY, IMDB_LINK_CATEGORY};
use stremio_core::models::catalogs_with_extra::CatalogsWithExtra;
use stremio_core::models::common::{Loadable, ResourceError};
use stremio_core::models::ctx::Ctx;
use stremio_core::models::meta_details::MetaDetails;
use stremio_core::runtime::EnvError;
use stremio_core::types::addon::Descriptor;
use stremio_core::types::resource::{MetaItem, MetaItemPreview, Stream, StreamSource};
use url::Url;

const ITEMS_PER_ROW: usize = 60;
/// Stremio's server on the same machine: there is none.
const LOCAL_SERVER: &str = "127.0.0.1";

#[derive(Serialize, PartialEq)]
#[serde(rename_all = "lowercase")]
enum Progress {
    Waiting, // not asked for yet
    Loading,
    Ready,
    Failed,
}

#[derive(Serialize)]
pub struct Catalogs<'a> {
    query: Option<&'a str>,
    rows: Vec<Row<'a>>,
}

#[derive(Serialize)]
struct Row<'a> {
    /// Its number for `board_rows`.
    index: usize,
    title: String,
    r#type: &'a str,
    addon: &'a str,
    progress: Progress,
    error: Option<String>,
    items: Vec<Item<'a>>,
}

#[derive(Serialize)]
struct Item<'a> {
    id: &'a str,
    r#type: &'a str,
    name: &'a str,
    year: Option<&'a str>,
    poster: Option<&'a Url>,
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
    description: Option<&'a str>,
    poster: Option<&'a Url>,
    background: Option<&'a Url>,
    videos: Vec<Video<'a>>,
    streams_loading: bool,
    /// Add-ons that did not answer.
    streams_failed: Vec<&'a str>,
    streams: Vec<StreamView<'a>>,
}

#[derive(Serialize)]
struct Video<'a> {
    id: &'a str,
    title: &'a str,
    /// 0 for specials and what is not in seasons.
    season: u32,
    episode: u32,
    released: Option<String>,
}

#[derive(Serialize)]
struct StreamView<'a> {
    addon: &'a str,
    name: &'a str,
    description: &'a str,
    /// Empty when we cannot play it; then `reason` says why.
    url: &'a str,
    reason: &'static str,
    subtitles: Vec<SubtitlesView<'a>>,
}

#[derive(Serialize)]
struct SubtitlesView<'a> {
    language: &'a str,
    url: &'a str,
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

impl<'a> Item<'a> {
    fn new(meta: &'a MetaItemPreview) -> Self {
        Item {
            id: &meta.id,
            r#type: &meta.r#type,
            name: &meta.name,
            year: meta.release_info.as_deref(),
            poster: meta.poster.as_ref(),
        }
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
            Some(Loadable::Err(error)) => (Progress::Failed, Some(error.to_string())),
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

fn stream<'a>(addon: &'a str, stream: &'a Stream) -> StreamView<'a> {
    let (url, reason) = match &stream.source {
        StreamSource::Url { .. } if stream.behavior_hints.proxy_headers.is_some() => {
            ("", "needs special request headers")
        }
        StreamSource::Url { url } if url.scheme() == "https" => (url.as_str(), ""),
        StreamSource::Url { url } if url.scheme() == "http" => ("", "address without encryption"),
        StreamSource::Url { .. } => ("", "unknown kind of address"),
        StreamSource::YouTube { .. } => ("", "YouTube"),
        StreamSource::Torrent { .. } => ("", "torrent, needs a streaming server"),
        StreamSource::External { .. } => ("", "opens another application"),
        _ => ("", "not supported yet"),
    };
    StreamView {
        addon,
        name: stream.name.as_deref().unwrap_or(""),
        description: stream.description.as_deref().unwrap_or(""),
        url,
        reason,
        subtitles: stream
            .subtitles
            .iter()
            .map(|s| SubtitlesView { language: &s.lang, url: s.url.as_str() })
            .collect(),
    }
}

pub fn details<'a>(model: &'a MetaDetails, ctx: &'a Ctx) -> Details<'a> {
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
                            Some(Loadable::Err(error)) => Some(error.to_string()),
                            _ => None,
                        })
                        .unwrap_or_else(|| "no add-on knows this title".to_owned()),
                );
            }
        }
    }

    for source in model.meta_streams.iter().chain(&model.streams) {
        match &source.content {
            Some(Loadable::Loading) => view.streams_loading = true,
            Some(Loadable::Ready(streams)) => {
                let name = addon_name(ctx, &source.request.base);
                view.streams.extend(streams.iter().map(|s| stream(name, s)));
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
    let link = |category: &'a str| {
        preview.links.iter().filter(move |l| l.category == category).map(|l| l.name.as_str())
    };
    view.name = &preview.name;
    view.year = preview.release_info.as_deref();
    view.runtime = preview.runtime.as_deref();
    view.rating = link(IMDB_LINK_CATEGORY).next();
    view.genres = link(GENRES_LINK_CATEGORY).collect();
    view.description = preview.description.as_deref();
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
            }
        })
        .collect();
    view.videos.sort_by_key(|v| (v.season == 0, v.season, v.episode)); // specials last
}
