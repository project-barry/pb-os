// The App Store's Barry apps (daemon/storebarry.cpp) and the catalog
// (store/catalog.json): the entries, what is installed on fake home
// folders, release picks, versions, updates and when the user must agree.
// No network, no root, builds anywhere with a C++20 compiler (run.sh).
//
//   store_barry_test <repo root>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "../daemon/storebarry.h"

using pj::Value;
namespace b = pq::barry;
namespace fs = std::filesystem;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++checks;                                                            \
        if (!(cond)) {                                                       \
            ++failures;                                                      \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

static std::optional<std::string> slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::nullopt;
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static Value parse(const std::string& s) {
    auto v = Value::parse(s);
    if (!v) {
        std::fprintf(stderr, "bad JSON in the test: %s\n", s.c_str());
        std::exit(2);
    }
    return *v;
}

// ------------------------------------------------------------- catalog ---
static void test_catalog(const fs::path& root) {
    auto text = slurp(root / "external-and-mods/pbos-qam/store/catalog.json");
    CHECK(text.has_value());
    if (!text) return;
    Value c = parse(*text);
    CHECK(c["format"].as_int() == 1);
    auto updates_text = slurp(root / "sm8550-overlay/usr/share/barry_launcher/app-updates.json");
    CHECK(updates_text.has_value());
    std::map<std::string, Value> updates;
    Value updates_doc = updates_text ? parse(*updates_text) : Value::object();
    for (const auto& u : updates_doc["apps"].items()) updates[u["id"].str()] = u;

    std::set<std::string> bundled;
    for (const auto& d : fs::directory_iterator(root / "sm8550-overlay/usr/share/barry_launcher/apps"))
        if (auto t = slurp(d.path() / "barry-app.json")) bundled.insert(parse(*t)["id"].str());
    CHECK(bundled.count("io.github.project-barry.dino"));
    const std::set<std::string> categories = {"emulators", "applications", "barry"};
    const std::set<std::string> types = {"flatpak", "appimage", "barry"};
    std::set<std::string> ids, barry_ids;
    for (const auto& app : c["apps"].items()) {
        std::string id = app["id"].str();
        CHECK(!id.empty());
        CHECK(ids.insert(id).second);  // each id once
        CHECK(categories.count(app["category"].str()));
        std::string type = app["install"]["type"].str();
        CHECK(types.count(type));
        CHECK(!app["name"].str().empty() && !app["summary"].str().empty());
        // Barry apps, and only they, are in the Barry apps category.
        CHECK((type == "barry") == (app["category"].str() == "barry"));
        if (type != "barry") continue;
        b::Entry e = b::entry(app);
        if (!e.error.empty()) std::fprintf(stderr, "%s: %s\n", id.c_str(), e.error.c_str());
        CHECK(e.error.empty());
        CHECK(barry_ids.insert(e.barry_id).second);
        CHECK(app["icon"].str().rfind("https://raw.githubusercontent.com/" + e.repo + "/", 0) == 0);
        CHECK(!app["desktopOnly"].truthy());
        // The same app as Barry Launcher's own update catalog, meaning the
        // same; or an app the image brings (Dino), listed to put it back.
        auto u = updates.find(e.barry_id);
        if (u == updates.end() && app["hideUntilRelease"].truthy()) {
            // Not published yet: its own repository, listed once it has a release.
            CHECK(!e.manifest.empty() && e.tags == "^v[0-9]");
            continue;
        }
        if (u == updates.end()) {
            CHECK(bundled.count(e.barry_id));
            CHECK(e.repo == "project-barry/barry-launcher-apps" && !e.manifest.empty());
            continue;
        }
        CHECK(u->second["repo"].str() == e.repo);
        CHECK(u->second["asset"].str() == e.asset);
        CHECK(u->second["manifest"].str() == e.manifest);
        CHECK(u->second["tags"].str(b::DEFAULT_TAGS) == e.tags);
        CHECK(u->second["name"].str() == app["name"].str());
    }
    // Every app Barry Launcher updates is in the App Store, and Dino; nothing else.
    for (const auto& [bid, _] : updates) CHECK(barry_ids.count(bid));
    CHECK(barry_ids.count("io.github.project-barry.dino"));
    CHECK(barry_ids.count("io.github.jinxemu.companion"));
    CHECK(barry_ids.size() == updates.size() + 2);  // and Dino, and JiNX Companion
    for (const auto& app : c["apps"].items())
        if (app["install"]["barryId"].str() == "io.github.jinxemu.companion") {
            CHECK(app["hideUntilRelease"].truthy());
            CHECK(app["install"]["repo"].str() == "jinxemu/JiNX-Companion");
            CHECK(app["install"]["asset"].str() == "^JiNX-Companion-[0-9.]+\\.zip$");
            CHECK(app["install"]["manifest"].str() == "app/barry-app.json");
        }
}

static void test_entry() {
    Value good = parse(R"({"id":"barry-x","category":"barry","install":{"type":"barry","barryId":"io.github.a.x",
        "repo":"a/x","asset":"^x\\.zip$"}})");
    b::Entry e = b::entry(good);
    CHECK(e.error.empty());
    CHECK(e.tags == b::DEFAULT_TAGS);
    CHECK(e.manifest.empty());
    auto bad = [](const char* install) {
        return !b::entry(parse(std::string(R"({"id":"x","install":)") + install + "}")).error.empty();
    };
    CHECK(bad(R"({"type":"appimage","barryId":"io.github.a.x","repo":"a/x","asset":"x"})"));
    CHECK(bad(R"({"type":"barry","barryId":"NoDots","repo":"a/x","asset":"x"})"));
    CHECK(bad(R"({"type":"barry","barryId":"io.github.a.x","repo":"a/x/y","asset":"x"})"));
    CHECK(bad(R"({"type":"barry","barryId":"io.github.a.x","repo":"a/x","asset":"("})"));
    CHECK(bad(R"({"type":"barry","barryId":"io.github.a.x","repo":"a/x"})"));
    CHECK(bad(R"({"type":"barry","barryId":"io.github.a.x","repo":"a/x","asset":"x","tags":"["})"));
    CHECK(bad(R"({"type":"barry","barryId":"io.github.a.x","repo":"a/x","asset":"x","manifest":"../b.json"})"));
    CHECK(bad(R"({"type":"barry","barryId":"io.github.a.x","repo":"a/x","asset":"x","manifest":"/b.json"})"));
    CHECK(bad(R"({"type":"barry","barryId":"io.github.a.x","repo":"a/x","asset":"x","manifest":"a\\b.json"})"));
}

// ------------------------------------------------- installed (fake homes) ---
static void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

static void test_installed(const fs::path& tmp) {
    const std::string bid = "io.github.project-barry.dice";
    auto info = [&](const fs::path& home) { return b::installed_info(slurp(b::manifest_path(home.string(), bid)), bid); };

    fs::path empty = tmp / "empty";
    fs::create_directories(empty);
    Value v = info(empty);
    CHECK(!v["installed"].truthy() && !v["managed"].truthy() && !v.has("version"));

    fs::path home = tmp / "home";
    CHECK(b::manifest_path(home.string(), bid) == home.string() + "/.local/share/barry_launcher/apps/" + bid + "/barry-app.json");
    write(b::manifest_path(home.string(), bid), R"({"format":1,"id":"io.github.project-barry.dice","name":"Dice",
        "version":" 1.0.0 ","main":"main.qml"})");
    v = info(home);
    CHECK(v["installed"].truthy() && v["managed"].truthy());
    CHECK(v["version"].str() == "1.0.0");

    // Another app's manifest in that folder, none with a version, a broken one: not installed.
    fs::path other = tmp / "other";
    write(b::manifest_path(other.string(), bid), R"({"id":"io.github.someone.dice","version":"1.0.0"})");
    CHECK(!info(other)["installed"].truthy());
    fs::path nover = tmp / "nover";
    write(b::manifest_path(nover.string(), bid), R"({"id":"io.github.project-barry.dice","version":""})");
    CHECK(!info(nover)["installed"].truthy());
    fs::path broken = tmp / "broken";
    write(b::manifest_path(broken.string(), bid), "{not json");
    CHECK(!info(broken)["installed"].truthy());
    fs::path arr = tmp / "array";
    write(b::manifest_path(arr.string(), bid), "[1]");
    CHECK(!info(arr)["installed"].truthy());
}

// ------------------------------------------------------------ versions ---
static void test_versions() {
    CHECK(!b::newer("1.0", "1.0.0"));
    CHECK(!b::newer("1.0.0", "1.0"));
    CHECK(b::newer("1.2.0", "1.1.9"));
    CHECK(b::newer("1.10", "1.9"));
    CHECK(!b::newer("1.9", "1.10"));
    CHECK(b::newer("2", "1.99.99"));
    CHECK(!b::newer("1.0.0", "1.0.0"));
    CHECK(b::newer("1.0.1", "1.0.0-beta"));
    CHECK(b::tag_version("v1.2.0") == std::optional<std::string>("1.2.0"));
    CHECK(b::tag_version("1.2") == std::optional<std::string>("1.2"));
    CHECK(!b::tag_version("simulator-v1.1.0"));
    CHECK(!b::tag_version("v1.2.0-rc1"));
    CHECK(!b::tag_version("art-1"));
}

static Value releases() {
    // As GitHub lists project-barry/barry-launcher-apps: newest first, a
    // simulator release with other tags, a draft and a prerelease.
    return parse(R"([
      {"tag_name":"v9.0.0","draft":true,"prerelease":false,"assets":[{"name":"dice.zip","browser_download_url":"https://github.com/a/x/releases/download/v9.0.0/dice.zip"}]},
      {"tag_name":"v2.0.0","draft":false,"prerelease":true,"assets":[{"name":"dice.zip","browser_download_url":"https://github.com/a/x/releases/download/v2.0.0/dice.zip"}]},
      {"tag_name":"simulator-v5.0.0","draft":false,"prerelease":false,"assets":[{"name":"dice.zip","browser_download_url":"https://github.com/a/x/releases/download/simulator-v5.0.0/dice.zip"}]},
      {"tag_name":"v1.1.0","draft":false,"prerelease":false,"assets":[{"name":"template.zip","browser_download_url":"https://github.com/a/x/releases/download/v1.1.0/template.zip"}]},
      {"tag_name":"v1.0.0","draft":false,"prerelease":false,"assets":[{"name":"dice.zip","size":1234,"digest":"sha256:abc","browser_download_url":"https://github.com/a/x/releases/download/v1.0.0/dice.zip"}]},
      {"tag_name":"v1.0.5","draft":false,"prerelease":false,"assets":[{"name":"x-dice.zip","browser_download_url":"https://github.com/a/x/releases/download/v1.0.5/x-dice.zip"},{"name":"dice.zip","size":99,"browser_download_url":"https://github.com/a/x/releases/download/v1.0.5/dice.zip"}]}
    ])");
}

static b::Entry dice(const char* tags = R"("^v[0-9]")", const char* manifest = R"("apps/dice/barry-app.json")") {
    return b::entry(parse(std::string(R"({"id":"barry-dice","install":{"type":"barry","barryId":"io.github.project-barry.dice",
        "repo":"project-barry/barry-launcher-apps","asset":"^dice\\.zip$","manifest":)") + manifest + ",\"tags\":" + tags + "}}"));
}

static void test_pick() {
    b::Entry e = dice();
    CHECK(e.error.empty());
    auto p = b::pick_release(releases(), e);
    CHECK(p.has_value());
    if (p) {
        // The highest version among the rest, wherever it is in the list; its dice.zip, not x-dice.zip.
        CHECK(p->tag == "v1.0.5");
        CHECK(p->file == "dice.zip");
        CHECK(p->url == "https://github.com/a/x/releases/download/v1.0.5/dice.zip");
        CHECK(p->size == 99);
        CHECK(p->digest.empty());
    }
    // The default tags (^v?[0-9]) still skip simulator-v*; "^simulator" picks it.
    auto d = b::pick_release(releases(), dice(R"("^v?[0-9]")"));
    CHECK(d && d->tag == "v1.0.5");
    auto s = b::pick_release(releases(), dice(R"("^simulator")"));
    CHECK(s && s->tag == "simulator-v5.0.0");
    CHECK(!b::pick_release(parse("[]"), e));
    CHECK(!b::pick_release(parse(R"({"message":"Not Found"})"), e));
}

static void test_release_version() {
    b::Entry e = dice();
    Value m = parse(R"({"id":"io.github.project-barry.dice","version":"1.0.1"})");
    CHECK(b::release_version(e, "v1.2.0", &m) == std::optional<std::string>("1.0.1"));
    Value other = parse(R"({"id":"io.github.project-barry.dino","version":"1.0.1"})");
    CHECK(!b::release_version(e, "v1.2.0", &other));
    Value none = Value::object();
    CHECK(!b::release_version(e, "v1.2.0", &none));
    CHECK(!b::release_version(e, "v1.2.0", nullptr));
    b::Entry tagged = dice(R"("^v[0-9]")", "null");
    CHECK(tagged.error.empty() && tagged.manifest.empty());
    CHECK(b::release_version(tagged, "v1.2.0", nullptr) == std::optional<std::string>("1.2.0"));
    CHECK(!b::release_version(tagged, "nightly", nullptr));
}

// The update decision as store.cpp's updates() makes it: the installed
// manifest's version against the release's.
static void test_updates(const fs::path& tmp) {
    const std::string bid = "io.github.project-barry.dice";
    fs::path home = tmp / "update-home";
    write(b::manifest_path(home.string(), bid), R"({"id":"io.github.project-barry.dice","version":"1.0"})");
    Value info = b::installed_info(slurp(b::manifest_path(home.string(), bid)), bid);
    CHECK(info["managed"].truthy());
    CHECK(!b::newer("1.0.0", info["version"].str()));  // the same version, written differently
    CHECK(b::newer("1.0.1", info["version"].str()));
    CHECK(!b::newer("0.9.9", info["version"].str()));  // never offered backwards
    // Dino: the image's 1.0.1 against the release's 1.0.0 is no update.
    CHECK(!b::newer("1.0.0", "1.0.1"));
}

// Not published yet (JiNX Companion): hidden until the feed has its file.
static void test_unreleased() {
    Value app = parse(R"({"id":"barry-jinx-companion","hideUntilRelease":true,"install":{"type":"barry",
        "barryId":"io.github.jinxemu.companion","repo":"jinxemu/JiNX-Companion","asset":"^JiNX-Companion-[0-9.]+\\.zip$",
        "manifest":"app/barry-app.json","tags":"^v[0-9]"}})");
    b::Entry e = b::entry(app);
    CHECK(e.error.empty());
    CHECK(!b::published(parse("[]"), e));                                   // no release at all
    CHECK(!b::published(parse(R"({"message":"Not Found"})"), e));           // no such repository
    CHECK(!b::published(parse(R"([{"tag_name":"v1.0.0","assets":[{"name":"other.zip",
        "browser_download_url":"https://github.com/a/b/releases/download/v1.0.0/other.zip"}]}])"), e));  // not its file
    CHECK(!b::published(parse(R"([{"tag_name":"v1.0.0","prerelease":true,"assets":[{"name":"JiNX-Companion-1.0.0.zip",
        "browser_download_url":"https://github.com/a/b/releases/download/v1.0.0/JiNX-Companion-1.0.0.zip"}]}])"), e));
    Value rel = parse(R"([{"tag_name":"v1.0.0","assets":[{"name":"JiNX-Companion-1.0.0.zip",
        "browser_download_url":"https://github.com/a/b/releases/download/v1.0.0/JiNX-Companion-1.0.0.zip"}]}])");
    CHECK(b::published(rel, e));
    CHECK(!b::listed(app, {}));
    CHECK(b::listed(app, {"barry-jinx-companion"}));
    CHECK(b::listed(parse(R"({"id":"barry-dice"})"), {}));  // the others always
}

static void test_consent() {
    Value service = parse(R"({"id":"a.b","service":"service.py"})");
    Value plain = parse(R"({"id":"a.b"})");
    Value web = parse(R"({"id":"a.b","type":"web","url":"https://x/"})");
    Value none;
    CHECK(b::needs_consent(service, none));    // a new install with a service
    CHECK(b::needs_consent(service, plain));   // an update that brings one
    CHECK(!b::needs_consent(service, service)); // agreed to already (or installed with one)
    CHECK(!b::needs_consent(plain, none));
    CHECK(!b::needs_consent(web, none));
    CHECK(!b::needs_consent(Value::object(), none));  // no manifest at the tag: the download decides
}

static void test_misc(const fs::path& root) {
    CHECK(b::download_allowed("https://github.com/project-barry/x/releases/download/v1.0.0/x.zip"));
    CHECK(b::download_allowed("https://objects.githubusercontent.com/x"));
    CHECK(!b::download_allowed("http://github.com/x"));
    CHECK(!b::download_allowed("https://github.com.evil.example/x"));
    CHECK(!b::download_allowed("https://evilgithubusercontent.com/x"));
    CHECK(!b::download_allowed("https://example.com/github.com/x"));
    CHECK(b::releases_url("a/b") == "https://api.github.com/repos/a/b/releases?per_page=30");
    CHECK(b::manifest_url("a/b", "v1.0/x y", "apps/dice/barry-app.json") ==
          "https://raw.githubusercontent.com/a/b/v1.0%2Fx%20y/apps/dice/barry-app.json");
    CHECK(b::min_api(parse(R"({"minApi":2})")) == 2);
    CHECK(b::min_api(parse(R"({"minApi":true})")) == 1);
    CHECK(b::min_api(Value::object()) == 1);
    CHECK(b::api_level("x = 1\nAPI = 3\n") == 3);
    CHECK(b::api_level("nothing") == 0);
    // The API level of the Barry Launcher in this tree.
    auto py = slurp(root / "sm8550-overlay/usr/lib/barry_launcher/barry_apps.py");
    CHECK(py && b::api_level(*py) >= 2);
}

// JiNX's companion store helper: the catalog's JiNX Companion and what the helper reports.
static void test_companion(const fs::path& root) {
    auto text = slurp(root / "external-and-mods/pbos-qam/store/catalog.json");
    CHECK(text.has_value());
    if (!text) return;
    std::vector<Value> apps;
    const Value catalog = parse(*text);
    for (const auto& a : catalog["apps"].items()) apps.push_back(a);
    const Value* app = b::find_barry_app(apps, b::COMPANION_BARRY_ID);
    CHECK(app != nullptr);
    if (!app) return;
    CHECK((*app)["hideUntilRelease"].truthy());
    const std::string id = (*app)["id"].str();
    // Unreleased: not available; released: available; installed reported as is
    Value s = b::companion_status(app, false, {}, Value());
    CHECK(!s["installed"].truthy() && !s["available"].truthy() && s["job"].is_null());
    s = b::companion_status(app, false, {id}, Value());
    CHECK(s["available"].truthy() && !s["installed"].truthy());
    Value job = parse(R"({"phase":"downloading","percent":40})");
    s = b::companion_status(app, true, {id}, job);
    CHECK(s["installed"].truthy() && s["job"]["percent"].as_int() == 40);
    // No such app (Barry Launcher missing: the App Store leaves Barry apps out)
    s = b::companion_status(nullptr, true, {id}, Value());
    CHECK(!s["installed"].truthy() && !s["available"].truthy());
    std::vector<Value> others = {parse(R"({"id":"x","install":{"type":"flatpak","ref":"io.github.jinxemu.companion"}})")};
    CHECK(b::find_barry_app(others, b::COMPANION_BARRY_ID) == nullptr);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <repo root>\n", argv[0]);
        return 2;
    }
    fs::path root = argv[1];
    fs::path tmp = fs::temp_directory_path() / ("store-barry-test-" + std::to_string(std::rand()) + "-" + std::to_string(::getpid()));
    fs::create_directories(tmp);
    test_catalog(root);
    test_entry();
    test_installed(tmp);
    test_versions();
    test_pick();
    test_release_version();
    test_updates(tmp);
    test_consent();
    test_unreleased();
    test_misc(root);
    test_companion(root);
    fs::remove_all(tmp);
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
