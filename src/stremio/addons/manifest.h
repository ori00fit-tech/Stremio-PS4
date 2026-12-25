// Parser for the Stremio add-on manifest (manifest.json).
// https://github.com/Stremio/stremio-addon-sdk/blob/master/docs/api/responses/manifest.md
#pragma once

#include <string>
#include <vector>

namespace stremio {

struct CatalogRef {
    std::string type, id, name;
};

struct Manifest {
    std::string id, name, version, description;
    std::vector<std::string> resources;  // names only
    std::vector<std::string> types;
    std::vector<CatalogRef> catalogs;
};

// Returns false and sets `error` when the text is not a usable manifest.
bool parse_manifest(const std::string& json, Manifest& out, std::string& error);

}  // namespace stremio
