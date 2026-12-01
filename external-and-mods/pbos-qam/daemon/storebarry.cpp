#include "storebarry.h"

#include <cctype>
#include <regex>

namespace pq::barry {

using pj::Value;

namespace {

// barry_apps.ID_RE and ID_MAX; barry_updates.REPO_RE.
const std::regex ID_RE("^[a-z0-9][a-z0-9_-]*(\\.[a-z0-9][a-z0-9_-]*)+$");
constexpr size_t ID_MAX = 64;
const std::regex REPO_RE("^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$");

std::string strip(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// barry_updates._rel_path: a path inside the repository.
bool rel_path(const std::string& p) {
    if (p.empty() || p[0] == '/' || p.find('\\') != std::string::npos) return false;
    size_t start = 0;
    while (true) {
        size_t slash = p.find('/', start);
        if (p.substr(start, slash == std::string::npos ? std::string::npos : slash - start) == "..") return false;
        if (slash == std::string::npos) return true;
        start = slash + 1;
    }
}

bool compiles(const std::string& re) {
    try {
        std::regex r(re);
        return true;
    } catch (const std::regex_error&) {
        return false;
    }
}

// Python's urllib.parse.quote: unreserved characters and safe kept.
std::string quote(const std::string& s, const std::string& safe) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '_' || c == '.' || c == '-' || c == '~' || safe.find(static_cast<char>(c)) != std::string::npos) {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

std::vector<long long> trimmed(std::vector<long long> k) {
    while (k.size() > 1 && k.back() == 0) k.pop_back();
    return k;
}

}  // namespace

Entry entry(const Value& app) {
    Entry e;
    e.id = app["id"].str();
    const Value& in = app["install"];
    e.barry_id = in["barryId"].str();
    e.repo = in["repo"].str();
    e.asset = in["asset"].str();
    e.tags = in["tags"].is_null() ? DEFAULT_TAGS : in["tags"].str();
    e.manifest = in["manifest"].str();
    e.feed = in["feed"].str();
    e.direct = in["direct"].str();
    e.user = !e.feed.empty() || !e.direct.empty();
    if (e.user) {
        e.asset_name = in["assetName"].str();
        e.tag = in["tag"].str();
        e.service = in["service"].truthy();
        e.tags.clear();
        if (in["type"].str() != "barry") e.error = "not a Barry app";
        else if (e.barry_id.size() > ID_MAX || !std::regex_match(e.barry_id, ID_RE)) e.error = "barryId \"" + e.barry_id + "\"";
        else if (!e.feed.empty() && !e.direct.empty()) e.error = "both a feed and a download";
        else if (!e.feed.empty() && e.feed.rfind("https://", 0) != 0) e.error = "feed";
        else if (!e.direct.empty() && e.direct.rfind("https://", 0) != 0) e.error = "direct";
        else if (!e.asset.empty() && !compiles(e.asset)) e.error = "asset";
        return e;
    }
    if (in["type"].str() != "barry") e.error = "not a Barry app";
    else if (e.barry_id.size() > ID_MAX || !std::regex_match(e.barry_id, ID_RE)) e.error = "barryId \"" + e.barry_id + "\"";
    else if (!std::regex_match(e.repo, REPO_RE)) e.error = "repo \"" + e.repo + "\"";
    else if (e.asset.empty() || !compiles(e.asset)) e.error = "asset";
    else if (!in["tags"].is_null() && (!in["tags"].is_string() || !compiles(e.tags))) e.error = "tags";
    else if (!in["manifest"].is_null() && (!in["manifest"].is_string() || !rel_path(e.manifest))) e.error = "manifest";
    return e;
}

std::string releases_url(const std::string& repo) {
    return "https://api.github.com/repos/" + repo + "/releases?per_page=30";
}

std::string manifest_url(const std::string& repo, const std::string& tag, const std::string& path) {
    return "https://raw.githubusercontent.com/" + repo + "/" + quote(tag, "") + "/" + quote(path, "/");
}

std::string manifest_path(const std::string& home, const std::string& barry_id) {
    return home + "/.local/share/barry_launcher/apps/" + barry_id + "/barry-app.json";
}

Value installed_info(const std::optional<std::string>& text, const std::string& barry_id) {
    Value v = Value::object();
    std::optional<Value> m = text ? Value::parse(*text) : std::nullopt;
    bool there = m && m->is_object() && (*m)["id"].is_string() && (*m)["id"].as_string() == barry_id &&
                 (*m)["version"].is_string() && !strip((*m)["version"].as_string()).empty();
    v["installed"] = there;
    v["managed"] = there;
    if (there) v["version"] = strip((*m)["version"].as_string());
    return v;
}

std::vector<long long> version_key(const std::string& v) {
    std::vector<long long> k;
    size_t start = 0;
    while (true) {
        size_t end = v.find_first_of(".+-", start);
        std::string part = v.substr(start, end == std::string::npos ? std::string::npos : end - start);
        bool digits = !part.empty() && part.size() < 18;
        for (char c : part) digits = digits && c >= '0' && c <= '9';
        k.push_back(digits ? std::stoll(part) : 0);
        if (end == std::string::npos) return k;
        start = end + 1;
    }
}

bool newer(const std::string& candidate, const std::string& installed) {
    return trimmed(version_key(candidate)) > trimmed(version_key(installed));
}

std::optional<std::string> tag_version(const std::string& tag) {
    static const std::regex re("^v?([0-9]+(?:\\.[0-9]+)*)$");
    std::smatch m;
    if (!std::regex_match(tag, m, re)) return std::nullopt;
    return m[1].str();
}

std::optional<Pick> pick_release(const Value& releases, const Entry& e) {
    if (!releases.is_array()) return std::nullopt;
    std::regex asset_re, tags_re;
    try {
        asset_re = std::regex(e.asset);
        tags_re = std::regex(e.tags);
    } catch (const std::regex_error&) {
        return std::nullopt;
    }
    std::optional<std::pair<std::vector<long long>, Pick>> best;
    for (const auto& rel : releases.items()) {
        if (!rel.is_object() || rel["draft"].truthy() || rel["prerelease"].truthy()) continue;
        if (!rel["tag_name"].is_string()) continue;
        std::string tag = rel["tag_name"].as_string();
        if (!std::regex_search(tag, tags_re)) continue;
        const Value* asset = nullptr;
        for (const auto& a : rel["assets"].items())
            if (a.is_object() && a["name"].is_string() && a["browser_download_url"].is_string() &&
                std::regex_search(a["name"].as_string(), asset_re)) {
                asset = &a;
                break;
            }
        if (!asset) continue;
        std::string v = tag_version(tag).value_or("");
        if (v.empty()) {
            size_t first = tag.find_first_of("0123456789");
            v = first == std::string::npos ? "0" : tag.substr(first);
        }
        auto key = version_key(v);
        if (best && !(key > best->first)) continue;
        Pick p;
        p.tag = tag;
        p.url = (*asset)["browser_download_url"].as_string();
        p.file = (*asset)["name"].as_string();
        p.digest = (*asset)["digest"].str();
        if ((*asset)["size"].is_number()) p.size = (*asset)["size"].as_int(-1);
        best = {key, p};
    }
    if (!best) return std::nullopt;
    return best->second;
}

std::optional<std::string> release_version(const Entry& e, const std::string& tag, const Value* manifest) {
    if (e.manifest.empty()) return tag_version(tag);
    if (!manifest || !manifest->is_object() || (*manifest)["id"].str() != e.barry_id || !(*manifest)["version"].is_string())
        return std::nullopt;
    std::string v = strip((*manifest)["version"].as_string());
    if (v.empty()) return std::nullopt;
    return v;
}

bool published(const Value& releases, const Entry& e) { return e.error.empty() && pick_release(releases, e).has_value(); }

bool listed(const Value& app, const std::set<std::string>& released) {
    return !app["hideUntilRelease"].truthy() || released.count(app["id"].str()) > 0;
}

long long min_api(const Value& manifest) {
    const Value& v = manifest["minApi"];
    return v.is_number() ? v.as_int(1) : 1;
}

long long api_level(const std::string& text) {
    static const std::regex re("(^|\\n)API = ([0-9]+)");
    std::smatch m;
    if (!std::regex_search(text, m, re)) return 0;
    return std::stoll(m[2].str());
}

bool needs_consent(const Value& next, const Value& installed_manifest) {
    auto has_service = [](const Value& m) { return m.is_object() && !strip(m["service"].str()).empty(); };
    return has_service(next) && !has_service(installed_manifest);
}

bool download_allowed(const std::string& url) {
    static const std::regex re("^https://(github\\.com|([a-z0-9-]+\\.)*githubusercontent\\.com)(/[^\\s]*)?$");
    return std::regex_match(url, re);
}

const std::string COMPANION_BARRY_ID = "io.github.jinxemu.companion";

const Value* find_barry_app(const std::vector<Value>& apps, const std::string& barry_id) {
    for (const auto& a : apps)
        if (a["install"]["type"].str() == "barry" && a["install"]["barryId"].str() == barry_id) return &a;
    return nullptr;
}

Value companion_status(const Value* app, bool installed, const std::set<std::string>& released, const Value& job) {
    Value v = Value::object();
    v["installed"] = app != nullptr && installed;
    v["available"] = app != nullptr && listed(*app, released);
    v["job"] = job;
    return v;
}

}  // namespace pq::barry
