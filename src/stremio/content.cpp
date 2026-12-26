#include "stremio/content.h"

#include "nlohmann/json.hpp"

namespace stremio {
namespace {
using Json = nlohmann::json;

std::string text(const Json& object, const char* key) {
    const auto at = object.find(key);
    return at != object.end() && at->is_string() ? at->get<std::string>() : std::string();
}
bool flag(const Json& object, const char* key) {
    const auto at = object.find(key);
    return at != object.end() && at->is_boolean() && at->get<bool>();
}
int number(const Json& object, const char* key) {
    const auto at = object.find(key);
    return at != object.end() && at->is_number_integer() ? at->get<int>() : 0;
}
const Json& list(const Json& object, const char* key) {
    static const Json* const empty = new Json(Json::array());
    const auto at = object.find(key);
    return at != object.end() && at->is_array() ? *at : *empty;
}
Progress progress(const std::string& s) {
    return s == "ready" ? Progress::Ready : s == "loading" ? Progress::Loading
         : s == "failed" ? Progress::Failed : Progress::Waiting;
}
Addon addon(const Json& a) {
    Addon out{text(a, "url"), text(a, "name"), text(a, "version"), text(a, "description"), {}, flag(a, "protected"), flag(a, "torrents")};
    for (const Json& o : list(a, "offers"))
        if (o.is_string()) out.offers.push_back(o.get<std::string>());
    return out;
}
}  // namespace

bool parse(const std::string& source, Catalogs& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {};
    out.query = text(json, "query");
    for (const Json& r : list(json, "rows")) {
        Row row;
        row.index = number(r, "index");
        row.title = text(r, "title");
        row.type = text(r, "type");
        row.addon = text(r, "addon");
        row.error = text(r, "error");
        row.progress = progress(text(r, "progress"));
        for (const Json& i : list(r, "items"))
            row.items.push_back({text(i, "id"), text(i, "type"), text(i, "name"), text(i, "year"), text(i, "poster"),
                                 text(i, "note"), text(i, "video"), number(i, "progress"), flag(i, "saved")});
        out.rows.push_back(std::move(row));
    }
    return true;
}

bool parse(const std::string& source, Details& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {};
    out.id = text(json, "id");
    out.type = text(json, "type");
    out.video = text(json, "video");
    out.meta_loading = flag(json, "meta_loading");
    out.streams_loading = flag(json, "streams_loading");
    out.saved = flag(json, "saved");
    out.meta_error = text(json, "meta_error");
    if (const auto at = json.find("resume_ms"); at != json.end() && at->is_number_unsigned()) out.resume_ms = at->get<uint64_t>();
    out.name = text(json, "name");
    out.year = text(json, "year");
    out.runtime = text(json, "runtime");
    out.rating = text(json, "rating");
    out.description = text(json, "description");
    out.poster = text(json, "poster");
    out.background = text(json, "background");
    for (const Json& g : list(json, "genres"))
        if (g.is_string()) out.genres.push_back(g.get<std::string>());
    for (const Json& a : list(json, "streams_failed"))
        if (a.is_string()) out.streams_failed.push_back(a.get<std::string>());
    for (const Json& v : list(json, "videos"))
        out.videos.push_back({text(v, "id"), text(v, "title"), text(v, "released"), number(v, "season"), number(v, "episode")});
    for (const Json& s : list(json, "streams")) {
        Stream stream{text(s, "addon"), text(s, "name"), text(s, "description"), text(s, "url"), text(s, "reason"), {}, flag(s, "last"), text(s, "group")};
        for (const Json& t : list(s, "subtitles")) stream.subtitles.push_back({text(t, "language"), text(t, "url"), "", ""});
        out.streams.push_back(std::move(stream));
    }
    return true;
}

bool parse(const std::string& source, AddonSubtitles& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {};
    out.url = text(json, "url");
    out.loading = flag(json, "loading");
    for (const Json& f : list(json, "files"))
        out.files.push_back({text(f, "language"), text(f, "url"), text(f, "addon"), text(f, "label")});
    return true;
}

bool parse(const std::string& source, Addons& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {};
    out.locked = flag(json, "locked");
    out.standard_missing = flag(json, "standard_missing");
    for (const Json& a : list(json, "installed")) out.installed.push_back(addon(a));
    return true;
}

bool parse(const std::string& source, AddonPage& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {};
    out.loading = flag(json, "loading");
    out.needs_configuration = flag(json, "needs_configuration");
    out.installed = flag(json, "installed");
    out.error = text(json, "error");
    if (const auto at = json.find("addon"); at != json.end() && at->is_object()) {
        out.found = true;
        out.addon = addon(*at);
    }
    return true;
}

bool parse(const std::string& source, Account& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {text(json, "user"),    number(json, "saved"), text(json, "code"),
           text(json, "address"), text(json, "picture"), flag(json, "asking"),
           flag(json, "signing_in"), flag(json, "syncing"), text(json, "error")};
    return true;
}

}  // namespace stremio
