// The App Store's own sources for Barry apps: the user adds one app by its
// URL (a GitHub, GitLab or Forgejo/Gitea/Codeberg repository, or a direct
// HTTPS archive) or a source list (a .csv file of such URLs from Downloads,
// the SD card or a USB drive). Each app is proven a Barry Launcher app
// before it is added: its newest release is downloaded as the user and
// checked by Barry Launcher's library (barry_apps.check, what barry-app
// check runs). What was added is kept in ~/.config/pb-os/store-sources.json,
// written as the user, local only. Its apps show in "Barry apps" as added
// by the user, and install, update and uninstall like the catalog's.
//
// The decisions are here, apart from the daemon, so they can be tested
// anywhere (tests/store_sources_test.cpp): URL forms, the list's format, its
// quick check, the release and file picks, the proof, the file's format.
#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "json.h"

namespace pq::sources {

// Limits: lines in a source list, its size, candidates tried per release.
constexpr size_t MAX_LINES = 200;
constexpr long long MAX_LIST_BYTES = 1024 * 1024;
constexpr size_t MAX_CANDIDATES = 5;
// The summary user apps show with.
inline const std::string USER_SUMMARY = "Added by you \xc2\xb7 not checked by PB-OS";
// Relative to the user's home.
inline const std::string FILE = ".config/pb-os/store-sources.json";

// ------------------------------------------------------------------ URLs ---
// kind: "github", "gitlab", "forgejo" (a releases feed), "direct" (a fixed
// archive, never updated), or "" with why when not accepted.
struct Url {
    std::string kind, feed, url, label, why;
};
Url classify(const std::string& url);
// An archive Barry Launcher unpacks (barry_apps.ARCHIVE_TYPES), by name.
bool archive_name(const std::string& name);

// ------------------------------------------------------------ the list ---
// url[,name][,asset], UTF-8; an optional header row "url,name,asset"; blank
// lines and lines starting with # skipped; fields may be quoted ("" is a
// quote in a quoted field), as RFC 4180.
struct Line {
    int number = 0;  // its line in the file (1 = the first)
    std::string url, name, asset;
    Url where;
};
struct Skipped {
    int number = 0;
    std::string url, why;
};
struct List {
    std::vector<Line> lines;  // accepted, each URL once
    std::vector<Skipped> skipped;
};
List parse_list(const std::string& text);
// The quick check the file list and the preview show (no network):
// {links, skipped: [{line, url, why}]}.
pj::Value quick_check(const List& l);

// ------------------------------------------------------------ releases ---
struct Asset {
    std::string name, url, digest;
    long long size = -1;
};
// A release's files, from GitHub's and Forgejo's assets[] or GitLab's
// assets.links[] (not GitLab's source archives).
std::vector<Asset> release_assets(const pj::Value& release);
// The newest release (by date; no draft, prerelease or upcoming one) and
// the files to try in it: those matching asset (a regex) when given; else
// the one named hint when there (the file last installed); else its
// archives (one: that one), at most MAX_CANDIDATES. why: "norelease",
// "noarchive" (or "nomatch" for an asset pattern nothing matches).
struct Choice {
    std::string tag, why;
    std::vector<Asset> candidates;
};
Choice choose(const pj::Value& releases, const std::string& asset, const std::string& hint = "");

// ------------------------------------------------------------ the proof ---
// What a check of the downloaded file found (the script below, run as the
// user): {ok, id, name, version, service, minApi, type, icon} or {ok:
// false, reason: "notapp" | "invalid" | "minapi", message, minApi}.
// The script: python3 -I -c SCRIPT <barry_launcher lib folder> <file>.
const std::string& check_script();

// The network, downloads and the check, as the daemon does them (a fake in
// the tests). Each throws std::runtime_error when it cannot.
class Net {
public:
    virtual ~Net() = default;
    virtual pj::Value get_json(const std::string& url) = 0;
    // The file, downloaded under name; its local path.
    virtual std::string download(const std::string& url, const std::string& name, long long size,
                                 const std::string& digest) = 0;
    virtual pj::Value check(const std::string& path) = 0;
};

// One app's URL proven (or not): added, or the reason in words and its code
// (norelease, noarchive, nomatch, unreachable, download, notapp, invalid,
// minapi, official, duplicate). app: the record kept in the file.
struct Proof {
    bool ok = false;
    std::string code, why;
    pj::Value app;
};
// official: the catalog's Barry apps (barry id -> name); listed: barry ids
// the user's sources have already (each app is listed once).
Proof prove(const Line& line, Net& net, const std::map<std::string, std::string>& official,
            const std::set<std::string>& listed);
std::string reason_text(const std::string& code, const pj::Value& detail = pj::Value());

// ----------------------------------------------------------- the file ---
// {format: 1, sources: [{id, kind: "url" | "list", url | file, added,
//   apps: [{barryId, name, version, icon, service, type, url, feed, asset,
//   assetName, tag, direct}]}]}: read back with anything not so left out.
pj::Value parse_file(const std::string& text);
// A source with its apps (proven), added at time added (ISO 8601); its id.
std::string add_source(pj::Value& doc, const std::string& kind, const std::string& label,
                       const std::vector<pj::Value>& apps, const std::string& added);
bool remove_source(pj::Value& doc, const std::string& id);
// One app out of its source (a source left empty goes too).
bool remove_app(pj::Value& doc, const std::string& barry_id);
// What was installed: the release's tag and file, and the version.
bool set_installed(pj::Value& doc, const std::string& barry_id, const std::string& tag, const std::string& asset_name,
                   const std::string& version);
// The barry ids the file lists.
std::set<std::string> listed(const pj::Value& doc);
// The App Store's entries for the user's apps (category "barry", "user":
// true): each barry id once, none the catalog has (official).
std::vector<pj::Value> entries(const pj::Value& doc, const std::map<std::string, std::string>& official);
// The App Store id of a user app.
std::string store_id(const std::string& barry_id);

}  // namespace pq::sources
