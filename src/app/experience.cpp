#include "app/experience.h"

#include <algorithm>

#include "nlohmann/json.hpp"
#include "platform/files.h"

namespace app {
using Json = nlohmann::json;
namespace {
constexpr size_t kMost = 100;
constexpr int kRates = 20, kStarts = 8;  // older ones no longer count
}  // namespace

Experience::Experience(std::string path) : path_(std::move(path)) {
    std::string text;
    if (path_.empty() || !platform::read_file(path_, text)) return;
    const Json json = Json::parse(text, nullptr, false);
    if (!json.is_array()) return;
    for (const Json& p : json) {
        if (!p.is_object() || played_.size() >= kMost) continue;
        const auto source = p.find("source"), started = p.find("started"), kbit = p.find("kbit"), smooth = p.find("smooth");
        if (source == p.end() || !source->is_string() || started == p.end() || !started->is_boolean() || kbit == p.end() || !kbit->is_number_integer() ||
            smooth == p.end() || !smooth->is_boolean()) continue;
        played_.push_back({source->get<std::string>(), started->get<bool>(), static_cast<int>(std::clamp<int64_t>(kbit->get<int64_t>(), 0, 200000)), smooth->get<bool>()});
    }
}

void Experience::add(const stremio::Stream& stream, const Outcome& o) {
    if (stream.local || (!o.started && !o.gave_up && !o.wrong)) return;  // the user went back at once
    Played p{stremio::source_of(stream), o.started && !o.gave_up && !o.wrong, 0, false};
    // One stall can be a moment of the line. More than one in five minutes disturbs.
    const uint64_t minutes = o.watched_s / 60;
    const bool dropped = o.dropped * 100 > o.shown;
    const bool rough = o.watched_s >= 60 && o.stalls >= 3 && o.stalls > minutes / 5;
    p.smooth = o.watched_s >= 600 && o.stalls <= minutes / 10 && !dropped;
    if (o.started && !o.wrong && (p.smooth || rough || (dropped && o.watched_s >= 60))) p.kbit = static_cast<int>(std::clamp(o.mbit_a_second, 0.0, 200.0) * 1000);
    played_.push_back(std::move(p));
    if (played_.size() > kMost) played_.erase(played_.begin());
    if (path_.empty()) return;
    Json json = Json::array();
    for (const Played& one : played_) json.push_back({{"source", one.source}, {"started", one.started}, {"kbit", one.kbit}, {"smooth", one.smooth}});
    platform::replace_file(path_, json.dump(-1, ' ', false, Json::error_handler_t::replace), true);
}

stremio::Lessons Experience::lessons() const {
    stremio::Lessons out;
    std::vector<std::string> known;
    for (auto p = played_.rbegin(); p != played_.rend(); ++p) {
        if (std::find(known.begin(), known.end(), p->source) != known.end()) continue;
        known.push_back(p->source);
        int all = 0, failed = 0;
        for (auto q = p; q != played_.rend() && all < kStarts; ++q)
            if (q->source == p->source) ++all, failed += !q->started;
        if (failed >= 3 && failed * 2 > all) out.poor.push_back(p->source);
    }
    int seen = 0;
    std::vector<double> rough;
    for (auto p = played_.rbegin(); p != played_.rend() && seen < kRates; ++p) {
        if (p->kbit == 0) continue;
        ++seen;
        const double mbit = p->kbit / 1000.0;
        if (p->smooth) out.smooth = std::max(out.smooth, mbit);
        else rough.push_back(mbit);
    }
    // Two, for one alone can be the fault of the source.
    rough.erase(std::remove_if(rough.begin(), rough.end(), [&](double r) { return r <= out.smooth; }), rough.end());
    if (rough.size() >= 2) out.rough = *std::min_element(rough.begin(), rough.end());
    return out;
}

}  // namespace app
