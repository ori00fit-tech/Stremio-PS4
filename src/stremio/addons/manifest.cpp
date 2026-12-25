#include "stremio/addons/manifest.h"

#include "nlohmann/json.hpp"

namespace stremio {
namespace {

using Json = nlohmann::json;

std::string string_field(const Json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

const Json* array_field(const Json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_array() ? &*it : nullptr;
}

}  // namespace

bool parse_manifest(const std::string& text, Manifest& out, std::string& error) {
    const Json root = Json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) {
        error = "invalid JSON";
        return false;
    }
    if (!root.is_object()) {
        error = "manifest is not an object";
        return false;
    }
    Manifest m;
    m.id = string_field(root, "id");
    m.name = string_field(root, "name");
    m.version = string_field(root, "version");
    m.description = string_field(root, "description");
    if (m.id.empty() || m.name.empty() || m.version.empty()) {
        error = "missing id, name or version";
        return false;
    }
    const Json* resources = array_field(root, "resources");
    if (!resources) {
        error = "missing resources";
        return false;
    }
    // A resource is either "stream" or {"name": "stream", "types": [...], ...}.
    for (const Json& r : *resources) {
        std::string name = r.is_string() ? r.get<std::string>()
                         : r.is_object() ? string_field(r, "name") : std::string();
        if (!name.empty()) m.resources.push_back(std::move(name));
    }
    if (const Json* types = array_field(root, "types"))
        for (const Json& t : *types)
            if (t.is_string()) m.types.push_back(t.get<std::string>());
    if (const Json* catalogs = array_field(root, "catalogs"))
        for (const Json& c : *catalogs)
            if (c.is_object())
                m.catalogs.push_back(
                    {string_field(c, "type"), string_field(c, "id"), string_field(c, "name")});
    out = std::move(m);
    return true;
}

}  // namespace stremio
