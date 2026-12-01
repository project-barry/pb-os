#include "storesources.h"

#include <algorithm>
#include <cctype>
#include <regex>

namespace pq::sources {

using pj::Value;

namespace {

const std::regex ID_RE("^[a-z0-9][a-z0-9_-]*(\\.[a-z0-9][a-z0-9_-]*)+$");
const std::regex PART_RE("^[A-Za-z0-9_.-]+$");
const std::regex HOST_RE("^[a-z0-9]([a-z0-9-]*[a-z0-9])?(\\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)+$");

std::string strip(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with(const std::string& s, const std::string& end) {
    return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

std::string quote_all(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '_' || c == '.' || c == '-' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

std::vector<std::string> segments(const std::string& path) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= path.size()) {
        size_t slash = path.find('/', start);
        std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (!part.empty()) out.push_back(part);
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return out;
}

std::string no_git(std::string repo) {
    if (ends_with(lower(repo), ".git")) repo.resize(repo.size() - 4);
    return repo;
}

bool compiles(const std::string& re) {
    try {
        std::regex r(re);
        return true;
    } catch (const std::regex_error&) {
        return false;
    }
}

Url rejected(const std::string& why) {
    Url u;
    u.why = why;
    return u;
}

}  // namespace

// ------------------------------------------------------------------ URLs ---
bool archive_name(const std::string& name) {
    std::string n = lower(name);
    for (const char* ext : {".zip", ".tar", ".tar.gz", ".tgz", ".tar.xz", ".txz", ".tar.bz2", ".tbz2"})
        if (ends_with(n, ext) && n.size() > std::string(ext).size()) return true;
    return false;
}

Url classify(const std::string& raw) {
    std::string url = strip(raw);
    if (url.empty()) return rejected("no URL");
    if (url.size() > 2000) return rejected("the URL is too long");
    for (unsigned char c : url)
        if (c <= ' ' || c == 0x7f || c == '"' || c == '<' || c == '>' || c == '\\') return rejected("not a URL");
    static const std::regex scheme_re("^([A-Za-z][A-Za-z0-9+.-]*):");
    std::smatch sm;
    if (!std::regex_search(url, sm, scheme_re)) return rejected("not a URL");
    if (lower(sm[1].str()) != "https") return rejected("not https");
    if (url.compare(sm[0].length(), 2, "//") != 0) return rejected("not a URL");
    std::string rest = url.substr(sm[0].length() + 2);
    size_t end = rest.find_first_of("/?#");
    std::string authority = rest.substr(0, end);
    std::string tail = end == std::string::npos ? "" : rest.substr(end);
    if (authority.find('@') != std::string::npos) return rejected("a URL with a user name or password");
    if (!authority.empty() && authority[0] == '[') return rejected("an IP address, not a host name");
    std::string host = lower(authority);
    size_t colon = host.find(':');
    if (colon != std::string::npos) {
        std::string port = host.substr(colon + 1);
        if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), ::isdigit))
            return rejected("not a URL");
        host = host.substr(0, colon);
    }
    if (host.empty()) return rejected("not a URL");
    if (std::all_of(host.begin(), host.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) || c == '.'; }))
        return rejected("an IP address, not a host name");
    if (!std::regex_match(host, HOST_RE)) return rejected("unsupported host form");
    std::string path = tail.substr(0, tail.find_first_of("?#"));
    auto parts = segments(path);

    Url u;
    u.url = url;
    if (archive_name(path)) {
        u.kind = "direct";
        u.label = host + path;
        return u;
    }
    std::string base = "https://" + authority.substr(0, authority.size());
    if (host == "github.com" || host == "www.github.com") {
        if (parts.size() < 2 || !std::regex_match(parts[0], PART_RE) || !std::regex_match(no_git(parts[1]), PART_RE))
            return rejected("unsupported host form (a GitHub URL needs its owner and repository)");
        std::string repo = parts[0] + "/" + no_git(parts[1]);
        u.kind = "github";
        u.feed = "https://api.github.com/repos/" + repo + "/releases?per_page=30";
        u.label = "github.com/" + repo;
        return u;
    }
    if (host == "gitlab.com" || host.rfind("gitlab.", 0) == 0) {
        std::vector<std::string> project;
        for (const auto& p : parts) {
            if (p == "-") break;
            project.push_back(p);
        }
        if (project.size() < 2) return rejected("unsupported host form (a GitLab URL needs its group and project)");
        project.back() = no_git(project.back());
        std::string full;
        for (const auto& p : project) {
            if (!std::regex_match(p, PART_RE)) return rejected("unsupported host form");
            full += (full.empty() ? "" : "/") + p;
        }
        u.kind = "gitlab";
        u.feed = base + "/api/v4/projects/" + quote_all(full) + "/releases?per_page=30";
        u.label = host + "/" + full;
        return u;
    }
    // Forgejo and Gitea (Codeberg and others): /owner/repo.
    if (parts.size() < 2 || !std::regex_match(parts[0], PART_RE) || !std::regex_match(no_git(parts[1]), PART_RE))
        return rejected("unsupported host form (a repository URL is https://host/owner/repository)");
    std::string repo = parts[0] + "/" + no_git(parts[1]);
    u.kind = "forgejo";
    u.feed = base + "/api/v1/repos/" + repo + "/releases?limit=30";
    u.label = host + "/" + repo;
    return u;
}

// ------------------------------------------------------------ the list ---
List parse_list(const std::string& input) {
    List out;
    std::string text = input.rfind("\xef\xbb\xbf", 0) == 0 ? input.substr(3) : input;  // a BOM
    std::set<std::string> seen;
    bool header_possible = true;
    size_t i = 0;
    int line = 1, rows = 0;
    while (i < text.size()) {
        int number = line;
        // A comment or blank line, whole.
        size_t eol = text.find('\n', i);
        std::string raw = text.substr(i, eol == std::string::npos ? std::string::npos : eol - i);
        if (strip(raw).empty() || strip(raw)[0] == '#') {
            i = eol == std::string::npos ? text.size() : eol + 1;
            line++;
            continue;
        }
        // One record (RFC 4180: a quoted field may hold commas, quotes as "" and line breaks).
        std::vector<std::string> fields(1);
        bool quoted = false, was_quoted = false, bad = false;
        while (i < text.size()) {
            char c = text[i];
            if (quoted) {
                if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') {
                    fields.back() += '"';
                    i += 2;
                    continue;
                }
                if (c == '"') {
                    quoted = false;
                    i++;
                    continue;
                }
                if (c == '\n') line++;
                fields.back() += c;
                i++;
                continue;
            }
            if (c == '\n') {
                i++;
                line++;
                break;
            }
            if (c == '\r') {
                i++;
                continue;
            }
            if (c == ',') {
                fields.emplace_back();
                was_quoted = false;
                i++;
                continue;
            }
            if (c == '"' && strip(fields.back()).empty() && !was_quoted) {
                fields.back().clear();
                quoted = was_quoted = true;
                i++;
                continue;
            }
            fields.back() += c;
            i++;
        }
        if (quoted) bad = true;  // the file ended inside a quote
        if (i >= text.size() && !quoted && (text.empty() || text.back() != '\n')) line++;
        for (auto& f : fields) f = strip(f);
        if (header_possible) {
            header_possible = false;
            if (lower(fields[0]) == "url") continue;
        }
        if (++rows > static_cast<int>(MAX_LINES)) {
            out.skipped.push_back({number, fields[0], "over the " + std::to_string(MAX_LINES) + "-line limit"});
            continue;
        }
        Skipped s{number, fields[0], ""};
        if (bad) s.why = "an unclosed quote";
        else if (fields.size() > 3) s.why = "more than three fields (url, name, asset)";
        if (!s.why.empty()) {
            out.skipped.push_back(s);
            continue;
        }
        Line l;
        l.number = number;
        l.url = fields[0];
        l.name = fields.size() > 1 ? fields[1] : "";
        l.asset = fields.size() > 2 ? fields[2] : "";
        l.where = classify(l.url);
        if (l.where.kind.empty()) s.why = l.where.why;
        else if (!l.asset.empty() && !compiles(l.asset)) s.why = "the asset pattern is not a regular expression";
        else if (!l.asset.empty() && l.where.kind == "direct") s.why = "an asset pattern with a direct download";
        else if (!seen.insert(l.where.kind == "direct" ? l.where.url : l.where.feed + "\n" + l.asset).second)
            s.why = "duplicate";
        if (!s.why.empty()) {
            out.skipped.push_back(s);
            continue;
        }
        out.lines.push_back(l);
    }
    return out;
}

Value quick_check(const List& l) {
    Value v = Value::object();
    v["links"] = static_cast<long long>(l.lines.size());
    Value skipped = Value::array();
    for (const auto& s : l.skipped) {
        Value x = Value::object();
        x["line"] = s.number;
        x["url"] = s.url;
        x["why"] = s.why;
        skipped.push(x);
    }
    v["skipped"] = skipped;
    return v;
}

// ------------------------------------------------------------ releases ---
std::vector<Asset> release_assets(const Value& rel) {
    std::vector<Asset> out;
    const Value& assets = rel["assets"];
    if (assets.is_object()) {
        for (const auto& l : assets["links"].items()) {
            Asset a;
            a.name = l["name"].str();
            a.url = l["direct_asset_url"].str(l["url"].str());
            if (!a.name.empty() && !a.url.empty()) out.push_back(a);
        }
        return out;
    }
    for (const auto& x : assets.items()) {
        Asset a;
        a.name = x["name"].str();
        a.url = x["browser_download_url"].str();
        a.digest = x["digest"].str();
        if (x["size"].is_number()) a.size = x["size"].as_int(-1);
        if (!a.name.empty() && !a.url.empty()) out.push_back(a);
    }
    return out;
}

Choice choose(const Value& releases, const std::string& asset, const std::string& hint) {
    Choice c;
    const Value* best = nullptr;
    std::string best_date;
    std::vector<Value> list;
    if (releases.is_array()) list = releases.items();
    else if (releases.is_object() && releases.has("tag_name")) list.push_back(releases);
    for (const auto& rel : list) {
        if (!rel.is_object() || rel["draft"].truthy() || rel["prerelease"].truthy() || rel["upcoming_release"].truthy())
            continue;
        if (rel["tag_name"].str().empty()) continue;
        std::string date = rel["published_at"].str(rel["released_at"].str(rel["created_at"].str()));
        if (!best || date > best_date) {
            best = &rel;
            best_date = date;
        }
    }
    if (!best) {
        c.why = "norelease";
        return c;
    }
    c.tag = (*best)["tag_name"].str();
    auto files = release_assets(*best);
    if (!asset.empty()) {
        std::regex re;
        try {
            re = std::regex(asset);
        } catch (const std::regex_error&) {
            c.why = "nomatch";
            return c;
        }
        for (const auto& f : files)
            if (std::regex_search(f.name, re) && archive_name(f.name) && c.candidates.size() < MAX_CANDIDATES)
                c.candidates.push_back(f);
        if (c.candidates.empty()) c.why = "nomatch";
        return c;
    }
    for (const auto& f : files)
        if (!hint.empty() && f.name == hint) {
            c.candidates.push_back(f);
            return c;
        }
    for (const auto& f : files)
        if (archive_name(f.name) && c.candidates.size() < MAX_CANDIDATES) c.candidates.push_back(f);
    if (c.candidates.empty()) c.why = "noarchive";
    return c;
}

// ------------------------------------------------------------ the proof ---
const std::string& check_script() {
    // barry_apps.check's checks (barry-app check), told apart for the
    // user: no manifest, a newer API level than this Barry Launcher's, or
    // anything else wrong with the package; the icon as a data URL.
    static const std::string s = R"PY(import base64, json, os, sys, tempfile
sys.path.insert(0, sys.argv[1])
import barry_apps


def out(**k):
    print(json.dumps(k))
    sys.exit(0)


with tempfile.TemporaryDirectory(prefix="barry-app-") as tmp:
    try:
        barry_apps._unpack(sys.argv[2], tmp)
    except barry_apps.AppError as err:
        out(ok=False, reason="invalid", message=str(err))
    except Exception as err:
        out(ok=False, reason="invalid", message=f"it cannot be unpacked ({err})")
    try:
        root = barry_apps._package_root(tmp)
        with open(os.path.join(root, barry_apps.MANIFEST), encoding="utf-8") as fh:
            raw = json.load(fh)
        if not isinstance(raw, dict):
            raise ValueError
    except (barry_apps.AppError, OSError, ValueError):
        out(ok=False, reason="notapp", message="no valid barry-app.json")
    n = raw.get("minApi", 1)
    if isinstance(n, int) and not isinstance(n, bool) and n > barry_apps.API:
        out(ok=False, reason="minapi", minApi=n, api=barry_apps.API,
            message=f"it needs Barry Launcher API level {n}; this PB-OS has {barry_apps.API}")
    try:
        m = barry_apps.check(root)
    except barry_apps.AppError as err:
        out(ok=False, reason="invalid", message=str(err))
    icon = ""
    if m.get("icon"):
        p = os.path.join(root, m["icon"])
        if os.path.isfile(p) and not os.path.islink(p) and os.path.getsize(p) <= 65536:
            kind = "image/svg+xml" if p.lower().endswith(".svg") else "image/png"
            with open(p, "rb") as fh:
                icon = f"data:{kind};base64," + base64.b64encode(fh.read()).decode()
    out(ok=True, id=m["id"], name=m["name"], version=m["version"], service=m.get("service") or "",
        minApi=m.get("minApi", 1), type=m.get("type", "qml"), icon=icon)
)PY";
    return s;
}

std::string reason_text(const std::string& code, const Value& d) {
    if (code == "norelease") return "No release";
    if (code == "noarchive") return "No archive in the release";
    if (code == "nomatch") return "No file in the release matches the asset pattern";
    if (code == "unreachable") return "The release list can't be read" + (d.is_string() ? ": " + d.str() : "");
    if (code == "download") return "Download failed" + (d.is_string() ? ": " + d.str() : "");
    if (code == "notapp") return "Not a Barry app (no valid barry-app.json)";
    if (code == "invalid") return "Invalid package" + (d.is_string() ? ": " + d.str() : "");
    if (code == "minapi") return "Needs a newer PB-OS (minApi " + d.str() + ")";
    if (code == "official") return "Already in the official list (shown from there" + (d.is_string() ? ": " + d.str() : "") + ")";
    if (code == "duplicate") return "Already added";
    return code;
}

Proof prove(const Line& line, Net& net, const std::map<std::string, std::string>& official,
            const std::set<std::string>& listed) {
    Proof p;
    auto fail = [&](const std::string& code, const Value& d = Value()) {
        p.ok = false;
        p.code = code;
        p.why = reason_text(code, d);
        return p;
    };
    const Url& u = line.where;
    std::vector<Asset> candidates;
    std::string tag;
    if (u.kind == "direct") {
        Asset a;
        std::string path = u.url.substr(0, u.url.find_first_of("?#"));
        a.name = path.substr(path.find_last_of('/') + 1);
        a.url = u.url;
        candidates.push_back(a);
    } else if (!u.feed.empty()) {
        Value releases;
        try {
            releases = net.get_json(u.feed);
        } catch (const std::exception& e) {
            return fail("unreachable", Value(std::string(e.what())));
        }
        Choice c = choose(releases, line.asset);
        if (!c.why.empty()) return fail(c.why);
        candidates = c.candidates;
        tag = c.tag;
    } else {
        return fail("invalid", Value(u.why));
    }
    // Tried in order; the first that is a Barry app wins. The reason
    // shown is the first failure's, unless one needs a newer PB-OS.
    std::optional<Proof> first;
    for (const auto& a : candidates) {
        Value m;
        Proof f;
        try {
            std::string file = net.download(a.url, a.name, a.size, a.digest);
            m = net.check(file);
        } catch (const std::exception& e) {
            f.code = "download";
            f.why = reason_text("download", Value(std::string(e.what())));
            if (!first) first = f;
            continue;
        }
        if (!m["ok"].truthy()) {
            std::string code = m["reason"].str();
            if (code != "notapp" && code != "minapi") code = "invalid";
            f.code = code;
            f.why = reason_text(code, code == "minapi" ? Value(m["minApi"].str()) : Value(m["message"].str()));
            if (!first || code == "minapi") first = f;
            continue;
        }
        std::string id = m["id"].str();
        if (!std::regex_match(id, ID_RE)) {
            f.code = "invalid";
            f.why = reason_text("invalid", Value("its id " + id));
            if (!first) first = f;
            continue;
        }
        auto off = official.find(id);
        if (off != official.end()) return fail("official", Value(off->second));
        if (listed.count(id)) return fail("duplicate");
        Value app = Value::object();
        app["barryId"] = id;
        app["name"] = m["name"].str(line.name.empty() ? id : line.name);
        app["version"] = m["version"].str();
        app["icon"] = m["icon"].str();
        app["service"] = !m["service"].str().empty();
        app["type"] = m["type"].str("qml");
        app["url"] = u.url;
        app["feed"] = u.feed;
        app["asset"] = line.asset;
        app["assetName"] = a.name;
        app["tag"] = tag;
        app["direct"] = u.kind == "direct" ? u.url : "";
        p.ok = true;
        p.code = "added";
        p.app = app;
        return p;
    }
    if (first) return *first;
    return fail("noarchive");
}

// ----------------------------------------------------------- the file ---
namespace {

bool https(const std::string& s) { return s.rfind("https://", 0) == 0; }

std::optional<Value> clean_app(const Value& a) {
    if (!a.is_object() || !std::regex_match(a["barryId"].str(), ID_RE)) return std::nullopt;
    const std::string feed = a["feed"].str(), direct = a["direct"].str();
    if ((feed.empty() == direct.empty()) || (!feed.empty() && !https(feed)) || (!direct.empty() && !https(direct)))
        return std::nullopt;
    if (!a["asset"].str().empty() && !compiles(a["asset"].str())) return std::nullopt;
    Value v = Value::object();
    for (const char* k : {"barryId", "name", "version", "icon", "type", "url", "feed", "asset", "assetName", "tag", "direct"})
        v[k] = a[k].str();
    if (v["name"].str().empty()) v["name"] = v["barryId"].str();
    if (v["icon"].str().rfind("data:image/", 0) != 0 && !https(v["icon"].str())) v["icon"] = "";
    v["service"] = a["service"].truthy();
    return v;
}

}  // namespace

Value parse_file(const std::string& text) {
    Value doc = Value::object();
    doc["format"] = 1;
    Value list = Value::array();
    auto v = Value::parse(text);
    if (v && v->is_object() && (*v)["format"].as_int() == 1) {
        for (const auto& s : (*v)["sources"].items()) {
            if (!s.is_object() || s["id"].str().empty()) continue;
            std::string kind = s["kind"].str();
            if (kind != "url" && kind != "list") continue;
            Value src = Value::object();
            src["id"] = s["id"].str();
            src["kind"] = kind;
            src[kind == "url" ? "url" : "file"] = s[kind == "url" ? "url" : "file"].str();
            src["added"] = s["added"].str();
            Value apps = Value::array();
            for (const auto& a : s["apps"].items())
                if (auto c = clean_app(a)) apps.push(*c);
            src["apps"] = apps;
            list.push(src);
        }
    }
    doc["sources"] = list;
    return doc;
}

std::string add_source(Value& doc, const std::string& kind, const std::string& label, const std::vector<Value>& apps,
                       const std::string& added) {
    if (!doc["sources"].is_array()) doc["sources"] = Value::array();
    long long n = 1;
    std::set<std::string> ids;
    for (const auto& s : doc["sources"].items()) ids.insert(s["id"].str());
    while (ids.count("s" + std::to_string(n))) n++;
    Value src = Value::object();
    src["id"] = "s" + std::to_string(n);
    src["kind"] = kind == "list" ? "list" : "url";
    src[kind == "list" ? "file" : "url"] = label;
    src["added"] = added;
    Value list = Value::array();
    for (const auto& a : apps)
        if (auto c = clean_app(a)) list.push(*c);
    src["apps"] = list;
    doc["sources"].push(src);
    return src["id"].str();
}

bool remove_source(Value& doc, const std::string& id) {
    if (!doc["sources"].is_array()) return false;
    auto& items = doc["sources"].items();
    auto before = items.size();
    items.erase(std::remove_if(items.begin(), items.end(), [&](const Value& s) { return s["id"].str() == id; }), items.end());
    return items.size() != before;
}

bool remove_app(Value& doc, const std::string& barry_id) {
    if (!doc["sources"].is_array()) return false;
    bool done = false;
    auto& items = doc["sources"].items();
    for (auto& s : items) {
        if (!s["apps"].is_array()) continue;
        auto& apps = s["apps"].items();
        auto before = apps.size();
        apps.erase(std::remove_if(apps.begin(), apps.end(), [&](const Value& a) { return a["barryId"].str() == barry_id; }),
                   apps.end());
        done = done || apps.size() != before;
    }
    items.erase(std::remove_if(items.begin(), items.end(), [](const Value& s) { return std::as_const(s)["apps"].size() == 0; }),
                items.end());
    return done;
}

bool set_installed(Value& doc, const std::string& barry_id, const std::string& tag, const std::string& asset_name,
                   const std::string& version) {
    if (!doc["sources"].is_array()) return false;
    for (auto& s : doc["sources"].items()) {
        if (!s["apps"].is_array()) continue;
        for (auto& a : s["apps"].items()) {
            if (std::as_const(a)["barryId"].str() != barry_id) continue;
            a["tag"] = tag;
            a["assetName"] = asset_name;
            a["version"] = version;
            return true;
        }
    }
    return false;
}

std::set<std::string> listed(const Value& doc) {
    std::set<std::string> out;
    for (const auto& s : doc["sources"].items())
        for (const auto& a : s["apps"].items()) out.insert(a["barryId"].str());
    return out;
}

std::string store_id(const std::string& barry_id) { return "user-" + barry_id; }

std::vector<Value> entries(const Value& doc, const std::map<std::string, std::string>& official) {
    std::vector<Value> out;
    std::set<std::string> seen;
    for (const auto& s : doc["sources"].items()) {
        for (const auto& a : s["apps"].items()) {
            std::string bid = a["barryId"].str();
            if (bid.empty() || official.count(bid) || !seen.insert(bid).second) continue;
            Value e = Value::object();
            e["id"] = store_id(bid);
            e["name"] = a["name"].str(bid);
            e["summary"] = USER_SUMMARY;
            e["category"] = "barry";
            e["icon"] = a["icon"].str();
            e["user"] = true;
            e["sourceId"] = s["id"].str();
            Value in = Value::object();
            in["type"] = "barry";
            in["barryId"] = bid;
            for (const char* k : {"feed", "asset", "assetName", "tag", "direct", "url"}) in[k] = a[k].str();
            in["service"] = a["service"].truthy();
            e["install"] = in;
            out.push_back(e);
        }
    }
    return out;
}

}  // namespace pq::sources
