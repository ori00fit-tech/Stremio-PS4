//! Looks through the lists of the add-ons: type, list, and what a list can be asked for.
//! Read by src/stremio/content.cpp.
use std::collections::{HashMap, HashSet};

use serde::{Deserialize, Serialize};
use stremio_core::constants::CATALOG_RESOURCE_NAME;
use stremio_core::models::catalog_with_filters::CatalogWithFilters;
use stremio_core::models::common::{Loadable, ResourceError};
use stremio_core::models::ctx::Ctx;
use stremio_core::types::addon::{Descriptor, ExtraValue, ManifestCatalog, ResourcePath, ResourceRequest};
use stremio_core::types::content_settings::ContentSettingsGroup;
use stremio_core::types::resource::MetaItemPreview;

use crate::view::{reason, Item, Progress};

const GENRE: &str = "genre";
/// After that many a list is long enough: every page is told again with the next one.
const MOST_PAGES: usize = 20;

/// What the user chose. What a list cannot be asked for is left to the screen.
#[derive(Deserialize, Default, Clone)]
#[serde(default)]
pub struct Wish {
    r#type: String,
    list: String,
    genre: String,
    year: String,
    others: HashMap<String, String>,
}

#[derive(Clone, Copy)]
struct List<'a> {
    addon: &'a Descriptor,
    catalog: &'a ManifestCatalog,
}

/// Add-ons sort by year with the same word as by genre.
fn are_years(options: &[String]) -> bool {
    !options.is_empty() && options.iter().all(|o| o.len() == 4 && o.bytes().all(|b| b.is_ascii_digit()))
}

impl<'a> List<'a> {
    fn key(&self) -> String {
        format!("{}/{}", self.addon.manifest.id, self.catalog.id)
    }
    fn options(&self) -> Vec<String> {
        self.catalog.extra.iter().find(|e| e.name == GENRE).map_or(vec![], |e| e.options.clone())
    }
    fn genres(&self) -> Vec<String> {
        Some(self.options()).filter(|o| !are_years(o)).unwrap_or_default()
    }
    fn years(&self) -> Vec<String> {
        Some(self.options()).filter(|o| are_years(o)).unwrap_or_default()
    }
}

struct Choice<'a> {
    types: Vec<&'a str>,
    lists: Vec<List<'a>>,
    chosen: List<'a>,
    request: ResourceRequest,
}

fn choose<'a>(ctx: &'a Ctx, wish: &Wish) -> Option<Choice<'a>> {
    let all: Vec<List> = ctx
        .profile
        .addons
        .iter()
        .flat_map(|addon| addon.manifest.catalogs.iter().map(move |catalog| List { addon, catalog }))
        .filter(|l| l.catalog.default_required_extra().is_some())
        .filter(|l| !ctx.content_settings.catalog_hidden(&ContentSettingsGroup::Board, l.addon, l.catalog))
        .collect();
    let mut types: Vec<&str> = vec![];
    for list in &all {
        if !types.contains(&list.catalog.r#type.as_str()) {
            types.push(&list.catalog.r#type);
        }
    }
    types.sort_by_key(|t| match *t {
        "movie" => 0,
        "series" => 1,
        _ => 2,
    });
    let kind = types.iter().find(|t| **t == wish.r#type).or(types.first()).copied()?;
    let lists: Vec<List> = all.into_iter().filter(|l| l.catalog.r#type == kind).collect();
    // Without a word about the list: one that can be asked for genres, else any.
    let named = lists.iter().find(|l| l.key() == wish.list);
    let mut chosen = *named.or(lists.iter().find(|l| !l.genres().is_empty())).or(lists.first())?;
    // Another list may know the year; one of the same add-on, if this one was named.
    if !wish.year.is_empty() && !chosen.years().contains(&wish.year) {
        let knows = |l: &&List| l.years().contains(&wish.year);
        let same = lists.iter().filter(|l| l.addon.transport_url == chosen.addon.transport_url).find(knows);
        chosen = same.or(lists.iter().find(knows).filter(|_| named.is_none())).copied().unwrap_or(chosen);
    }
    let mut extra = chosen.catalog.default_required_extra().unwrap_or_default();
    let mut ask = |name: &str, value: &String| {
        extra.retain(|e| e.name != name);
        extra.push(ExtraValue { name: name.to_owned(), value: value.clone() });
    };
    for value in [&wish.genre, &wish.year] {
        if chosen.options().contains(value) {
            ask(GENRE, value);
        }
    }
    for prop in chosen.catalog.extra.iter() {
        if let Some(value) = wish.others.get(&prop.name).filter(|v| prop.name != GENRE && prop.options.contains(v)) {
            ask(&prop.name, value);
        }
    }
    let request = ResourceRequest {
        base: chosen.addon.transport_url.clone(),
        path: ResourcePath {
            resource: CATALOG_RESOURCE_NAME.to_owned(),
            r#type: chosen.catalog.r#type.clone(),
            id: chosen.catalog.id.clone(),
            extra,
        },
    };
    Some(Choice { types, lists, chosen, request })
}

pub fn request(ctx: &Ctx, wish: &Wish) -> Option<ResourceRequest> {
    choose(ctx, wish).map(|c| c.request)
}

#[derive(Serialize)]
struct Named<'a> {
    key: String,
    title: &'a str,
    addon: &'a str,
}

#[derive(Serialize)]
struct Other {
    name: String,
    options: Vec<String>,
    value: String,
    required: bool,
}

#[derive(Serialize, Default)]
pub struct Page<'a> {
    types: Vec<&'a str>,
    r#type: &'a str,
    lists: Vec<Named<'a>>,
    list: String,
    /// What the add-on offers, and what is chosen; `..._asked`: the add-on has done it.
    genres: Vec<String>,
    genre: String,
    genre_asked: bool,
    years: Vec<String>,
    year: String,
    year_asked: bool,
    others: Vec<Other>,
    progress: Option<Progress>,
    error: Option<String>,
    more: bool,
    items: Vec<Item<'a>>,
}

pub fn page<'a>(model: &'a CatalogWithFilters<MetaItemPreview>, ctx: &'a Ctx, wish: &'a Wish) -> Page<'a> {
    let Some(Choice { types, lists, chosen, request }) = choose(ctx, wish) else {
        return Page { progress: Some(Progress::Ready), ..Default::default() }; // no add-on has a list
    };
    let asked = |name: &str, options: &[String]| {
        let value = request.path.extra.iter().find(|e| e.name == name)?;
        options.iter().find(|o| **o == value.value).cloned()
    };
    let from_the_same = |options: fn(&List<'a>) -> Vec<String>| {
        let same = lists.iter().filter(|l| l.addon.transport_url == chosen.addon.transport_url);
        std::iter::once(&chosen).chain(same).map(options).find(|o| !o.is_empty()).unwrap_or_default()
    };
    let (genre, year) = (asked(GENRE, &chosen.genres()), asked(GENRE, &chosen.years()));

    let mut seen = HashSet::new();
    let (mut items, mut last_was_new) = (vec![], true);
    let (mut progress, mut error) = (Progress::Ready, None);
    for page in &model.catalog {
        match &page.content {
            Some(Loadable::Ready(found)) => {
                let before = items.len();
                items.extend(found.iter().filter(|m| seen.insert(&m.id)).map(Item::made));
                last_was_new = items.len() > before;
            }
            None | Some(Loadable::Loading) => progress = Progress::Loading,
            Some(Loadable::Err(ResourceError::EmptyContent)) => {} // the end
            Some(Loadable::Err(e)) => (progress, error) = (Progress::Failed, Some(reason(e))),
        }
    }
    Page {
        r#type: &chosen.catalog.r#type,
        list: chosen.key(),
        genres: from_the_same(List::genres),
        genre_asked: genre.is_some(),
        genre: genre.unwrap_or_else(|| wish.genre.clone()),
        years: from_the_same(List::years),
        year_asked: year.is_some(),
        year: year.unwrap_or_else(|| wish.year.clone()),
        others: chosen
            .catalog
            .extra
            .iter()
            .filter(|e| e.name != GENRE && e.name != "skip" && e.name != "search" && !e.options.is_empty())
            .map(|e| Other { name: e.name.clone(), options: e.options.clone(), value: asked(&e.name, &e.options).unwrap_or_default(), required: e.is_required })
            .collect(),
        progress: Some(progress),
        error,
        // Add-ons that do not know pages send the first one again and again.
        more: model.selectable.next_page.is_some() && last_was_new && model.catalog.len() < MOST_PAGES,
        items,
        lists: lists
            .iter()
            .map(|l| Named { key: l.key(), title: l.catalog.name.as_deref().unwrap_or(&l.catalog.id), addon: &l.addon.manifest.name })
            .collect(),
        types,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn years_are_not_genres() {
        let list = |names: &[&str]| names.iter().map(|n| n.to_string()).collect::<Vec<_>>();
        assert!(are_years(&list(&["2026", "1999"])));
        assert!(!are_years(&list(&["2026", "Drama"])) && !are_years(&[]));
    }
}
