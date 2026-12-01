// Files a few folders deep under a folder (Import APK's APKs, the App
// Store's source lists): hidden names and links skipped, the walk capped.
// No Linux-only calls, so tests/ builds it anywhere.
#pragma once

#include <functional>
#include <string>

#include "json.h"

namespace pq {

// Every file under root whose name want accepts, into out as {path, name,
// folder (relative to root; "" at its top), size, mtime (seconds)}: names
// in sorted order, at most max_depth folders below root, at most cap files.
// Names starting with a dot and links (files or folders) are skipped.
void find_files(const std::string& root, const std::function<bool(const std::string&)>& want, pj::Value& out,
                size_t cap = 500, int max_depth = 4);

}  // namespace pq
