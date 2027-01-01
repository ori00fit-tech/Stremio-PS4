#include "stremio/content.h"

#include <algorithm>
#include <cctype>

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
uint64_t size_of(const Json& stream) {
    const auto at = stream.find("size");
    return at != stream.end() && at->is_number_unsigned() ? at->get<uint64_t>() : 0;
}

struct Word {
    std::string text;  // small letters, digits, and points between digits
    size_t end = 0;
};
std::vector<Word> words_of(const std::string& text) {
    std::vector<Word> words;
    const auto digit = [&](size_t i) { return i < text.size() && text[i] >= '0' && text[i] <= '9'; };
    std::string word;
    for (size_t i = 0; i <= text.size(); ++i) {
        const char c = i < text.size() ? text[i] : ' ';
        const char low = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
        if ((low >= 'a' && low <= 'z') || digit(i)) word += low;
        else if ((c == '.' || c == ',') && i > 0 && digit(i - 1) && digit(i + 1)) word += '.';
        else if (!word.empty()) words.push_back({std::move(word), i}), word.clear();
    }
    return words;
}
// Also without the points: "x264.10bit" is one word otherwise.
std::vector<std::string> pieces_of(const std::string& text) {
    std::vector<std::string> pieces;
    for (const Word& w : words_of(text))
        for (size_t from = 0, to; from < w.text.size(); from = to + 1) {
            to = std::min(w.text.find('.', from), w.text.size());
            pieces.push_back(w.text.substr(from, to - from));
        }
    return pieces;
}
}  // namespace

int stated_height(const std::string& text) {
    int guess = 0;
    for (const Word& w : words_of(text)) {
        // "Film.2020.1080p" is one word here.
        const std::string last = w.text.substr(w.text.rfind('.') + 1);
        for (const int height : {4320, 2160, 1440, 1080, 720, 576, 540, 480, 360, 240})
            if (last == std::to_string(height) + "p" || last == std::to_string(height) + "i") return height;
        if (guess) continue;
        if (last == "4k" || last == "uhd") guess = 2160;
        if (last == "fhd" || last == "fullhd") guess = 1080;
        // Without its black bars it is lower: "1920x800".
        for (const auto& [width, height] : {std::pair{"3840x", 2160}, {"1920x", 1080}, {"1280x", 720}})
            if (last.compare(0, 5, width) == 0 && last.size() > 7 && last.find_first_not_of("0123456789", 5) == std::string::npos) guess = height;
    }
    return guess;
}

uint64_t stated_size(const std::string& text) {
    const auto words = words_of(text);
    for (size_t i = 0; i < words.size(); ++i) {
        const std::string& word = words[i].text;
        size_t digits = word.find_first_not_of("0123456789.");
        std::string unit = digits == std::string::npos ? "" : word.substr(digits);
        size_t end = words[i].end;
        if (digits == std::string::npos && i + 1 < words.size() && words[i + 1].end - words[i + 1].text.size() <= end + 1)
            unit = words[i + 1].text, end = words[i + 1].end;
        if (digits == 0 || (unit != "gb" && unit != "gib" && unit != "mb" && unit != "mib")) continue;
        if (end < text.size() && text[end] == '/' && end + 1 < text.size() && (text[end + 1] == 's' || text[end + 1] == 'S')) continue;  // a speed
        double value = 0, place = 0;
        for (const char c : word.substr(0, digits)) {
            if (c == '.') {
                if (place > 0) break;
                place = 1;
            } else if (place > 0) value += (c - '0') * (place /= 10);
            else value = value * 10 + (c - '0');
        }
        if (value <= 0 || value > 100000) continue;
        return static_cast<uint64_t>(value * (unit[0] == 'g' ? 1e9 : 1e6));
    }
    return 0;
}

std::string stated_wrong_codec(const std::string& text) {
    const auto letter = [&](size_t i) { return i < text.size() && std::isalnum(static_cast<unsigned char>(text[i])); };
    for (const char* name : {"AV1", "VP9"})
        for (size_t i = 0; i + 3 <= text.size(); ++i)
            if ((text[i] & ~32) == name[0] && (text[i + 1] & ~32) == name[1] && text[i + 2] == name[2] && !letter(i + 3) &&
                (i == 0 || !letter(i - 1)))
                return name;
    return "";
}

// Add-ons for torrents write it after a symbol.
int stated_sharing(const std::string& text) {
    for (const char* symbol : {"\U0001F464", "\U0001F465", "\U0001F331"}) {
        const size_t found = text.find(symbol);
        if (found == std::string::npos) continue;
        size_t at = text.find_first_not_of(": ", found + std::char_traits<char>::length(symbol));
        int value = -1;
        for (; at < text.size() && text[at] >= '0' && text[at] <= '9'; ++at) value = std::min(std::max(value, 0) * 10 + (text[at] - '0'), 999999);
        if (value >= 0) return value;
    }
    return -1;
}

std::string stated_format(const std::string& text, bool* ten_bits) {
    const auto pieces = pieces_of(text);
    std::string format;
    bool ten = false;
    for (size_t i = 0; i < pieces.size(); ++i) {
        const std::string& w = pieces[i];
        const std::string next = i + 1 < pieces.size() ? pieces[i + 1] : "";
        if (w == "hevc" || w == "x265" || w == "h265" || (w == "h" && next == "265")) format = "HEVC";
        const bool hi10 = w == "hi10p" || w == "hi10";
        if (format.empty() && (hi10 || w == "avc" || w == "x264" || w == "h264" || (w == "h" && next == "264"))) format = "H.264";
        ten = ten || hi10 || w == "10bit" || w == "10bits" || (w == "10" && (next == "bit" || next == "bits"));
    }
    if (ten_bits) *ten_bits = ten;
    return format;
}

std::string stated_flaw(const std::string& text) {
    const auto pieces = pieces_of(text);
    const auto one_of = [](const std::string& piece, std::initializer_list<const char*> names) {
        return std::any_of(names.begin(), names.end(), [&](const char* n) { return piece == n; });
    };
    bool filmed = false, twice = false, dolby = false, hdr = false;
    for (size_t i = 0; i < pieces.size(); ++i) {
        const std::string& p = pieces[i];
        const std::string next = i + 1 < pieces.size() ? pieces[i + 1] : "";
        filmed |= one_of(p, {"cam", "hdcam", "camrip", "hdts", "hdtc", "telesync", "telecine", "tsrip"}) || (p == "hd" && one_of(next, {"ts", "tc", "cam"}));
        // Alone "ts" may be the kind of file.
        filmed |= one_of(p, {"ts", "tc"}) && one_of(next, {"x264", "h264", "x265", "h265", "hevc", "avc", "h"});
        twice |= one_of(p, {"hsbs", "sbs", "htab", "hou", "halfsbs", "fullsbs"}) || (p == "3d" && one_of(next, {"half", "full", "tab", "ou", "bluray", "1080p"}));
        dolby |= one_of(p, {"dv", "dovi", "dolbyvision"}) || (p == "dolby" && next == "vision");
        hdr |= p.compare(0, 3, "hdr") == 0 && p != "hdrip";
    }
    if (filmed) return "filmed in a cinema";
    if (twice) return "3D, the picture is there twice";
    // Its colours can only be shown by devices that know Dolby Vision.
    if (dolby && !hdr) return "Dolby Vision, colours may be wrong";
    return "";
}

int stated_minutes(const std::string& runtime) {
    int total = 0, value = -1;
    for (const char c : runtime + " ") {
        if (c >= '0' && c <= '9') {
            value = std::min(std::max(value, 0) * 10 + (c - '0'), 100000);
        } else if (value >= 0 && c != ' ') {
            total += c == 'h' || c == 'H' ? std::min(value, 100) * 60 : c == 'm' || c == 'M' ? value : 0;
            value = -1;
        }
    }
    if (total == 0 && value > 0) total = value;  // a number alone
    return total <= 600 ? total : 0;
}

double needed_rate(const Stream& s, int minutes) {
    const double rate = minutes > 0 ? static_cast<double>(s.size) * 8 / 1e6 / (minutes * 60) : 0;
    return rate <= 60 ? rate : 0;
}

std::string source_of(const Stream& s) { return s.addon + (s.server ? " / server" : s.torrent ? " / torrent" : " / link"); }

int away_from(int wish, int height) {
    // 540 and 576 lines are as good as 480.
    const auto kind = [](int h) { return h > kMostHeight ? 4 : h >= 1080 ? 3 : h >= 720 ? 2 : h >= 480 ? 1 : 0; };
    const int is = kind(height), wished = kind(wish);
    if (wish == 0 || is == wished) return 0;
    return is == 0 ? 9 : is < wished ? wished - is : 3 + is - wished;
}

int suggested(const std::vector<Stream>& streams, int minutes, double line, const std::vector<std::string>& tried, const Lessons& lessons, int wish) {
    // Until it is measured, what a console has shown to work. Above the second one nothing
    // has been, unless it played well here: heavier films are not suggested, whatever the line.
    constexpr double kUnmeasured = 8, kProven = 12;
    double most = line > 0 ? std::min(line * 8 / 1e6 * 0.6, std::max(kProven, lessons.smooth)) : std::max(kUnmeasured, lessons.smooth);
    if (lessons.rough > 0) most = std::min(most, lessons.rough * 0.9);
    const auto poor = [&](const Stream& s) { return std::find(lessons.poor.begin(), lessons.poor.end(), source_of(s)) != lessons.poor.end(); };
    const auto fits = [&](const Stream& s) {
        const double rate = needed_rate(s, minutes);
        return rate <= 0 ? 1 : rate <= most ? 2 : 0;
    };
    const auto wanted = [&](const Stream& s) {
        if (s.url.empty() || !s.codec.empty() || s.height > kMostHeight) return false;
        if (std::find(tried.begin(), tried.end(), s.url) != tried.end()) return false;
        return s.last || (s.height > 0 && s.flaw.empty() && !((s.server || s.torrent) && s.sharing >= 0 && s.sharing < kFewSharing));
    };
    const auto better = [&](const Stream& a, const Stream& b) {
        if (a.last != b.last) return a.last;
        const int fits_a = fits(a), fits_b = fits(b);
        if (wish == 0 ? fits_a != fits_b : (fits_a == 0) != (fits_b == 0)) return fits_a > fits_b;
        if (poor(a) != poor(b)) return poor(b);
        if (const int far_a = away_from(wish, a.height), far_b = away_from(wish, b.height); far_a != far_b) return far_a < far_b;
        if (fits_a != fits_b) return fits_a > fits_b;
        if (a.height != b.height) return a.height > b.height;
        const bool shared_a = a.server || a.torrent, shared_b = b.server || b.torrent;
        if (shared_a != shared_b) return shared_b;
        if (a.sharing != b.sharing) return a.sharing > b.sharing;
        if (a.size == 0 || b.size == 0) return a.size > b.size;
        return a.size < b.size;
    };
    int best = -1;
    for (size_t i = 0; i < streams.size(); ++i)
        if (wanted(streams[i]) && (best < 0 || better(streams[i], streams[static_cast<size_t>(best)]))) best = static_cast<int>(i);
    return best;
}

void order_streams(std::vector<Stream>& streams, StreamOrder order, int wish) {
    const auto group = [&](const Stream& s) { 
        const bool weak = (s.server || s.torrent) && s.sharing >= 0 && s.sharing < kFewSharing;
        return s.url.empty() ? 2 : order != StreamOrder::AsListed && (weak || s.height > kMostHeight || !s.codec.empty()) ? 1 : 0;
    };
    std::stable_sort(streams.begin(), streams.end(), [&](const Stream& a, const Stream& b) {
        if (group(a) != group(b)) return group(a) < group(b);
        if (group(a) == 2 || order == StreamOrder::AsListed) return false;
        if (order == StreamOrder::Best && a.height > 0 && b.height > 0)
            if (const int far_a = away_from(wish, a.height), far_b = away_from(wish, b.height); far_a != far_b) return far_a < far_b;
        if (order == StreamOrder::Best && a.height != b.height) return a.height > b.height;
        if (a.size == b.size) return false;
        if (a.size == 0 || b.size == 0) return b.size == 0;
        return order == StreamOrder::Best ? a.size > b.size : a.size < b.size;
    });
}

static std::vector<std::string> texts(const Json& json, const char* key) {
    std::vector<std::string> out;
    for (const Json& t : list(json, key))
        if (t.is_string()) out.push_back(t.get<std::string>());
    return out;
}

// The library only knows the poster. Stremio's own server has all of them under one name.
static std::string beside_poster(const Item& item, const char* kind) {
    static const std::string kServer = "https://images.metahub.space/", kPosters = kServer + "poster/";
    if (item.poster.compare(0, kPosters.size(), kPosters) != 0) return "";
    const size_t name = item.poster.find('/', kPosters.size());
    return name == std::string::npos ? "" : kServer + kind + "/medium" + item.poster.substr(name);
}

std::string wide_picture(const Item& item) { return item.background.empty() ? beside_poster(item, "background") : item.background; }
std::string logo_picture(const Item& item) { return item.logo.empty() ? beside_poster(item, "logo") : item.logo; }

std::vector<Item> similar_titles(const Details& to, const Catalogs& lists, size_t most) {
    std::vector<std::pair<int, const Item*>> found;
    const int needed = to.genres.size() > 1 ? 2 : 1;
    for (const Row& row : lists.rows)
        for (const Item& item : row.items) {
            if (row.type == kContinue || row.type == kForYou || row.type == kGenres) break;
            if (item.id == to.id || item.type != to.type || item.poster.empty()) continue;
            const auto common = std::count_if(item.genres.begin(), item.genres.end(), [&](const auto& g) { return std::find(to.genres.begin(), to.genres.end(), g) != to.genres.end(); });
            if (common < needed || std::any_of(found.begin(), found.end(), [&](const auto& f) { return f.second->id == item.id; })) continue;
            found.push_back({static_cast<int>(common), &item});
        }
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<Item> out;
    for (size_t i = 0; i < std::min(most, found.size()); ++i) out.push_back(*found[i].second);
    return out;
}

static Item item_of(const Json& i) {
    return {text(i, "id"), text(i, "type"), text(i, "name"), text(i, "year"), text(i, "poster"),
            text(i, "note"), text(i, "video"), number(i, "progress"), flag(i, "saved"),
            text(i, "background"), text(i, "runtime"), text(i, "rating"), text(i, "description"), texts(i, "genres"), texts(i, "countries"), text(i, "logo")};
}

bool parse(const std::string& source, Discover& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {};
    out.types = texts(json, "types");
    out.genres = texts(json, "genres");
    out.years = texts(json, "years");
    for (const Json& l : list(json, "lists")) out.lists.push_back({text(l, "key"), text(l, "title"), text(l, "addon")});
    for (const Json& o : list(json, "others")) out.others.push_back({text(o, "name"), text(o, "value"), texts(o, "options"), flag(o, "required")});
    out.type = text(json, "type");
    out.list = text(json, "list");
    out.genre = text(json, "genre");
    out.year = text(json, "year");
    out.genre_asked = flag(json, "genre_asked");
    out.year_asked = flag(json, "year_asked");
    out.progress = progress(text(json, "progress"));
    out.error = text(json, "error");
    out.more = flag(json, "more");
    for (const Json& i : list(json, "items")) out.items.push_back(item_of(i));
    return true;
}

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
        for (const Json& i : list(r, "items")) row.items.push_back(item_of(i));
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
    out.logo = text(json, "logo");
    out.genres = texts(json, "genres");
    out.cast = texts(json, "cast");
    out.countries = texts(json, "countries");
    for (const Json& a : list(json, "streams_failed"))
        if (a.is_string()) out.streams_failed.push_back(a.get<std::string>());
    for (const Json& v : list(json, "videos"))
        out.videos.push_back({text(v, "id"), text(v, "title"), text(v, "released"), number(v, "season"), number(v, "episode"), flag(v, "watched"), text(v, "overview"), text(v, "thumbnail")});
    for (const Json& s : list(json, "streams")) {
        Stream stream{text(s, "addon"), text(s, "name"), text(s, "description"), text(s, "url"), text(s, "reason"), {}, flag(s, "last"), text(s, "group")};
        for (const Json& t : list(s, "subtitles")) stream.subtitles.push_back({text(t, "language"), text(t, "url"), "", ""});
        stream.height = stated_height(stream.name + "\n" + stream.description);
        stream.size = size_of(s);
        stream.server = flag(s, "server");
        stream.torrent = flag(s, "torrent");
        const std::string all = stream.name + "\n" + stream.description;
        bool ten_bits = false;
        stream.codec = stated_wrong_codec(all);
        stream.format = stated_format(all, &ten_bits);
        if (stream.codec.empty() && stream.format == "H.264" && ten_bits) stream.codec = "H.264 10-bit";
        stream.flaw = stated_flaw(all);
        stream.sharing = stated_sharing(stream.name + "\n" + stream.description);
        if (stream.size == 0) stream.size = stated_size(stream.name + "\n" + stream.description);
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

bool parse(const std::string& source, Languages& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {};
    out.video = text(json, "video");
    out.failed = flag(json, "failed");
    const auto waiting = json.find("waiting"), found = json.find("found");
    out.loading = waiting != json.end() && waiting->is_number_integer() && waiting->get<int>() > 0;
    if (found == json.end() || !found->is_object()) return true;
    for (const auto& [language, count] : found->items())
        if (count.is_number_integer()) out.found[language] = count.get<int>();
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

bool parse(const std::string& source, Server& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    const std::string state = text(json, "state");
    using State = Server::State;
    out = {state == "checking" ? State::Checking : state == "ready" ? State::Ready : state == "failed" ? State::Failed : State::None,
           text(json, "address"), text(json, "version"), text(json, "error")};
    return true;
}

// ".../<torrent>/<file>?..." -> ".../<torrent>/stats.json"
std::string stats_address(const std::string& address) {
    const std::string path = address.substr(0, address.find('?'));
    return path.substr(0, path.rfind('/') + 1) + "stats.json";
}

bool parse(const std::string& source, ServerStats& out) {
    const Json json = Json::parse(source, nullptr, false);
    if (!json.is_object()) return false;
    out = {};
    if (const auto at = json.find("peers"); at != json.end() && at->is_number_unsigned())
        out.peers = static_cast<uint32_t>(std::min<uint64_t>(at->get<uint64_t>(), 100000));
    if (const auto at = json.find("downloadSpeed"); at != json.end() && at->is_number()) out.bytes_a_second = std::clamp(at->get<double>(), 0.0, 1e12);
    return true;
}

std::string stats_text(const ServerStats& s) {
    if (s.peers == 0) return "Your streaming server has found nobody yet who shares it";
    char line[96];
    std::snprintf(line, sizeof line, "Your streaming server gets it from %u %s, %.1f MB a second", s.peers, s.peers == 1 ? "computer" : "computers", s.bytes_a_second / 1e6);
    return line;
}

}  // namespace stremio
