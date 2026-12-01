// The App Store's Barry apps ("type": "barry" in store/catalog.json): Barry
// Launcher apps Project Barry makes outside the image, installed with
// Barry Launcher's own installer (barry-app). The decisions, kept apart
// from the daemon so they can be tested anywhere (tests/store_barry_test.cpp):
// which entries are valid, what is installed, which release is newest and
// whether it is newer. They follow barry_updates.py and barry_apps.py
// (sm8550-overlay/usr/lib/barry_launcher/), whose catalog
// (usr/share/barry_launcher/app-updates.json) the entries repeat: repo,
// asset, manifest and tags mean the same there.
#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "json.h"

namespace pq::barry {

// Barry Launcher's installer and its library (barry_apps.py, whose "API"
// is the newest minApi it installs).
inline const std::string BARRY_APP = "/usr/lib/barry_launcher/barry-app";
inline const std::string BARRY_APPS_PY = "/usr/lib/barry_launcher/barry_apps.py";
// barry_apps.MAX_ARCHIVE.
constexpr long long MAX_ARCHIVE = 100LL * 1024 * 1024;
// barry_updates.DEFAULT_TAGS.
inline const std::string DEFAULT_TAGS = "^v?[0-9]";

// What a catalog entry says, checked. error: why it is left out ("" when valid).
// A user's app (storesources.h) has a releases feed (or a direct
// download) instead of repo, its asset pattern optional, and what was last
// installed (assetName, tag) and whether it has a service.
struct Entry {
    std::string id, barry_id, repo, asset, tags, manifest, error;
    bool user = false, service = false;
    std::string feed, direct, asset_name, tag;
};
Entry entry(const pj::Value& app);

// The release list and a file in the repository at a tag (GitHub's API and
// raw.githubusercontent.com).
std::string releases_url(const std::string& repo);
std::string manifest_url(const std::string& repo, const std::string& tag, const std::string& path);

// ~/.local/share/barry_launcher/apps/<barry id>/barry-app.json.
std::string manifest_path(const std::string& home, const std::string& barry_id);

// The App Store's installed_info for a Barry app, from its installed
// manifest's text (nullopt: none): installed when it is a manifest of that
// id with a version; managed whenever installed (every Barry app goes
// through Barry Launcher's installer: nothing of another's to overwrite);
// version: the manifest's.
pj::Value installed_info(const std::optional<std::string>& manifest_text, const std::string& barry_id);

// barry_apps._version, and barry_updates.newer (trailing zeros alike: 1.0 is 1.0.0).
std::vector<long long> version_key(const std::string& v);
bool newer(const std::string& candidate, const std::string& installed);
// barry_updates.tag_version: v1.2.0 or 1.2.0 -> "1.2.0"; else nullopt.
std::optional<std::string> tag_version(const std::string& tag);

// barry_updates.pick_release: the newest release (by its tag's version; no
// draft or prerelease) whose tag matches tags, with a file matching asset.
struct Pick {
    std::string tag, url, file, digest;
    long long size = -1;  // -1: not given
};
std::optional<Pick> pick_release(const pj::Value& releases, const Entry& e);

// A release's version: its manifest's at the tag when the entry names one
// (it must be the app's id with a version), else the tag's. nullopt: none.
std::optional<std::string> release_version(const Entry& e, const std::string& tag, const pj::Value* manifest);

// A catalog app marked "hideUntilRelease" (not published yet) is listed
// only once its releases have its file: published says whether they do,
// listed whether the App Store shows it (released: the ones that do).
bool published(const pj::Value& releases, const Entry& e);
bool listed(const pj::Value& app, const std::set<std::string>& released);

// The minApi a manifest asks for (1 when it says none).
long long min_api(const pj::Value& manifest);
// barry_apps.py's "API = N", or 0 when it cannot be read.
long long api_level(const std::string& barry_apps_py_text);

// Whether installing the app with manifest next needs the user's consent:
// it comes with a service (a program that runs as the user), and the
// installed version (installed_manifest; null: none) had none, so the user
// never agreed to one.
bool needs_consent(const pj::Value& next, const pj::Value& installed_manifest);

// Whether a release's download may be fetched: https on GitHub's hosts
// (barry_updates.DOWNLOAD_HOSTS; curl is limited to https redirects).
bool download_allowed(const std::string& url);

// JiNX's offer to install JiNX Companion (/usr/share/JiNX/companion-store,
// through the link socket, barrylink.cpp): the catalog app with that Barry
// id (nullptr: none), and the status the helper reports for it: installed;
// available (the App Store lists it, so it can install it); the store's
// job for it (null: none).
extern const std::string COMPANION_BARRY_ID;
const pj::Value* find_barry_app(const std::vector<pj::Value>& apps, const std::string& barry_id);
pj::Value companion_status(const pj::Value* app, bool installed, const std::set<std::string>& released,
                           const pj::Value& job);

}  // namespace pq::barry
