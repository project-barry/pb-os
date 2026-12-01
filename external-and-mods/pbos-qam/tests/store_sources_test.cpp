// The App Store's own sources of Barry apps (daemon/storesources.cpp): URL
// forms, the source list's format and quick check, release and file picks,
// the proof (a fake network; the downloads are real archives in a temporary
// folder, checked by the real check script with this tree's barry_apps.py),
// the sources file, the store's entries and the service question.
//
//   store_sources_test <repo root>      (run.sh; needs python3)
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>

#include "../daemon/storebarry.h"
#include "../daemon/storesources.h"

using pj::Value;
namespace s = pq::sources;
namespace fs = std::filesystem;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++checks;                                                                   \
        if (!(cond)) {                                                              \
            ++failures;                                                             \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                           \
    } while (0)

static Value parse(const std::string& t) {
    auto v = Value::parse(t);
    if (!v) {
        std::fprintf(stderr, "bad JSON in the test: %s\n", t.c_str());
        std::exit(2);
    }
    return *v;
}

static std::string sh_quote(const std::string& x) {
    std::string o = "'";
    for (char c : x) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

static std::string run_out(const std::string& cmd) {
    std::string out;
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
    pclose(p);
    return out;
}

// ------------------------------------------------------------------ URLs ---
static void test_classify() {
    auto k = [](const char* u) { return s::classify(u); };
    auto gh = k("https://github.com/project-barry/oni-companion");
    CHECK(gh.kind == "github");
    CHECK(gh.feed == "https://api.github.com/repos/project-barry/oni-companion/releases?per_page=30");
    CHECK(k("https://github.com/project-barry/oni-companion/releases/tag/v0.2.0").feed == gh.feed);
    CHECK(k("https://github.com/project-barry/oni-companion.git").feed == gh.feed);
    CHECK(k("https://www.github.com/project-barry/oni-companion?tab=readme").feed == gh.feed);
    CHECK(k("HTTPS://GitHub.com/project-barry/oni-companion").feed == gh.feed);
    auto cb = k("https://codeberg.org/someone/my-app/releases");
    CHECK(cb.kind == "forgejo");
    CHECK(cb.feed == "https://codeberg.org/api/v1/repos/someone/my-app/releases?limit=30");
    CHECK(k("https://git.example.org:3000/a/b").feed == "https://git.example.org:3000/api/v1/repos/a/b/releases?limit=30");
    auto gl = k("https://gitlab.com/group/sub/project/-/releases");
    CHECK(gl.kind == "gitlab");
    CHECK(gl.feed == "https://gitlab.com/api/v4/projects/group%2Fsub%2Fproject/releases?per_page=30");
    CHECK(k("https://gitlab.example.com/a/b.git").feed == "https://gitlab.example.com/api/v4/projects/a%2Fb/releases?per_page=30");
    auto d = k("https://example.com/apps/dice-1.0.zip?x=1");
    CHECK(d.kind == "direct" && d.url == "https://example.com/apps/dice-1.0.zip?x=1" && d.feed.empty());
    for (const char* ext : {".tar.gz", ".tgz", ".tar.xz", ".tar.bz2", ".tar"})
        CHECK(k((std::string("https://example.com/a") + ext).c_str()).kind == "direct");
    // GitHub's own download links are archives too.
    CHECK(k("https://github.com/a/b/releases/download/v1/b.zip").kind == "direct");

    CHECK(k("http://github.com/a/b").why == "not https");
    CHECK(k("ftp://example.com/a.zip").why == "not https");
    CHECK(k("file:///home/a.zip").why == "not https");
    CHECK(k("javascript:alert(1)").why == "not https");
    CHECK(k("github.com/a/b").why == "not a URL");
    CHECK(k("just words").why == "not a URL");
    CHECK(k("").why == "no URL");
    CHECK(k("https://203.0.113.5/a/b").why == "an IP address, not a host name");
    CHECK(k("https://[::1]/a/b").why == "an IP address, not a host name");
    CHECK(k("https://localhost/a/b").why == "unsupported host form");
    CHECK(k("https://:@github.com/a/b").kind.empty());
    CHECK(k("https://github.com/onlyowner").why.rfind("unsupported host form", 0) == 0);
    CHECK(k("https://example.com/").why.rfind("unsupported host form", 0) == 0);
    CHECK(k("https://gitlab.com/onlygroup").why.rfind("unsupported host form", 0) == 0);
    CHECK(k("https://exa mple.com/a/b").why == "not a URL");
    CHECK(k("https:/github.com/a/b").why == "not a URL");
    CHECK(k("https://github.com:x/a/b").why == "not a URL");
}

// ------------------------------------------------------------ the list ---
static void test_csv() {
    std::string text =
        "\xef\xbb\xbfurl,name,asset\r\n"
        "# my apps\r\n"
        "\r\n"
        "https://github.com/project-barry/oni-companion,ONI\r\n"
        "\"https://codeberg.org/a/b\",\"B, the app\",\"^b-[0-9.]+\\.zip$\"\n"
        "http://github.com/a/b\n"
        "https://github.com/project-barry/oni-companion,again\n"
        "https://github.com/x/y,,\"(\"\n"
        "https://github.com/x/z,a,b,c\n"
        "   # an indented comment\n"
        "\"https://example.com/q.zip\",\"a \"\"quoted\"\"\nname\"\n"
        "https://example.com/r.zip,,^r\n"
        "not a url\n"
        "\"https://github.com/x/w,never closed\n";
    s::List l = s::parse_list(text);
    CHECK(l.lines.size() == 3);
    if (l.lines.size() == 3) {
        CHECK(l.lines[0].number == 4 && l.lines[0].name == "ONI" && l.lines[0].where.kind == "github");
        CHECK(l.lines[1].number == 5 && l.lines[1].name == "B, the app" && l.lines[1].asset == "^b-[0-9.]+\\.zip$");
        CHECK(l.lines[2].number == 11 && l.lines[2].name == "a \"quoted\"\nname" && l.lines[2].where.kind == "direct");
    }
    std::map<int, std::string> why;
    for (const auto& x : l.skipped) why[x.number] = x.why;
    CHECK(why[6] == "not https");
    CHECK(why[7] == "duplicate");
    CHECK(why[8] == "the asset pattern is not a regular expression");
    CHECK(why[9] == "more than three fields (url, name, asset)");
    CHECK(why[13] == "an asset pattern with a direct download");
    CHECK(why[14] == "not a URL");
    CHECK(why[15] == "an unclosed quote");
    CHECK(l.skipped.size() == 7);
    Value q = s::quick_check(l);
    CHECK(q["links"].as_int() == 3);
    CHECK(q["skipped"].size() == 7);
    CHECK(q["skipped"].at(0)["line"].as_int() == 6 && q["skipped"].at(0)["why"].str() == "not https");

    // No header: the first line is an app. Nothing: no links.
    CHECK(s::parse_list("https://github.com/a/b\n").lines.size() == 1);
    CHECK(s::parse_list("https://github.com/a/b").lines.size() == 1);
    CHECK(s::quick_check(s::parse_list("# only a comment\n\n"))["links"].as_int() == 0);
    CHECK(s::quick_check(s::parse_list("url,name\nhttp://x.org/a/b\n"))["links"].as_int() == 0);
    // The same repository with different asset patterns: two apps.
    CHECK(s::parse_list("https://github.com/a/b,,^x\\.zip$\nhttps://github.com/a/b,,^y\\.zip$\n").lines.size() == 2);
    // The line limit.
    std::string many;
    for (int i = 0; i < 205; i++) many += "https://github.com/a/r" + std::to_string(i) + "\n";
    s::List big = s::parse_list(many);
    CHECK(big.lines.size() == s::MAX_LINES);
    CHECK(big.skipped.size() == 5 && big.skipped[0].why == "over the 200-line limit" && big.skipped[0].number == 201);
}

// ------------------------------------------------------------ releases ---
static Value feed() {
    return parse(R"([
      {"tag_name":"v3","draft":true,"published_at":"2026-11-03T00:00:00Z","assets":[{"name":"a-3.zip","browser_download_url":"https://x/a-3.zip"}]},
      {"tag_name":"v2-rc","prerelease":true,"published_at":"2026-11-02T00:00:00Z","assets":[{"name":"a-2.zip","browser_download_url":"https://x/a-2.zip"}]},
      {"tag_name":"v1","published_at":"2026-11-01T00:00:00Z","assets":[
        {"name":"notes.txt","browser_download_url":"https://x/notes.txt"},
        {"name":"a-1.zip","size":10,"digest":"sha256:ab","browser_download_url":"https://x/a-1.zip"},
        {"name":"b-1.tar.gz","browser_download_url":"https://x/b-1.tar.gz"}]},
      {"tag_name":"v0","published_at":"2026-10-01T00:00:00Z","assets":[{"name":"a-0.zip","browser_download_url":"https://x/a-0.zip"}]}
    ])");
}

static void test_choose() {
    s::Choice c = s::choose(feed(), "");
    CHECK(c.why.empty() && c.tag == "v1");
    CHECK(c.candidates.size() == 2 && c.candidates[0].name == "a-1.zip" && c.candidates[1].name == "b-1.tar.gz");
    CHECK(c.candidates[0].size == 10 && c.candidates[0].digest == "sha256:ab");
    c = s::choose(feed(), "^b-");
    CHECK(c.candidates.size() == 1 && c.candidates[0].name == "b-1.tar.gz");
    CHECK(s::choose(feed(), "^zzz").why == "nomatch");
    CHECK(s::choose(feed(), "notes").why == "nomatch");  // matches, but no archive
    c = s::choose(feed(), "", "b-1.tar.gz");
    CHECK(c.candidates.size() == 1 && c.candidates[0].name == "b-1.tar.gz");
    CHECK(s::choose(feed(), "", "gone.zip").candidates.size() == 2);
    CHECK(s::choose(parse("[]"), "").why == "norelease");
    CHECK(s::choose(parse(R"({"message":"Not Found"})"), "").why == "norelease");
    CHECK(s::choose(parse(R"([{"tag_name":"v1","assets":[{"name":"x.txt","browser_download_url":"https://x/x"}]}])"), "").why ==
          "noarchive");
    // The only archive is the one.
    auto one = s::choose(parse(R"([{"tag_name":"v1","assets":[{"name":"app.zip","browser_download_url":"https://x/app.zip"}]}])"), "");
    CHECK(one.candidates.size() == 1);
    // GitLab: assets.links, upcoming releases skipped.
    auto gl = s::choose(parse(R"([
      {"tag_name":"v9","upcoming_release":true,"released_at":"2027-01-01T00:00:00Z","assets":{"links":[{"name":"g9.zip","url":"https://x/g9.zip"}]}},
      {"tag_name":"v1","released_at":"2026-01-01T00:00:00Z","assets":{"sources":[{"format":"zip","url":"https://x/src.zip"}],
       "links":[{"name":"g.zip","url":"https://x/g","direct_asset_url":"https://x/g.zip"}]}}])"), "");
    CHECK(gl.tag == "v1" && gl.candidates.size() == 1 && gl.candidates[0].url == "https://x/g.zip");
    // At most MAX_CANDIDATES.
    std::string many = R"([{"tag_name":"v1","assets":[)";
    for (int i = 0; i < 8; i++) many += std::string(i ? "," : "") + R"({"name":"f)" + std::to_string(i) + R"(.zip","browser_download_url":"https://x/f"})";
    CHECK(s::choose(parse(many + "]}]"), "").candidates.size() == s::MAX_CANDIDATES);
}

// ------------------------------------------------------------ the proof ---
struct Archives {
    fs::path dir;
    std::map<std::string, std::string> by_url;  // url -> local file
    void zip(const std::string& url, const std::string& name, const std::map<std::string, std::string>& files) {
        fs::path src = dir / ("src-" + std::to_string(by_url.size()));
        fs::create_directories(src / "app");
        for (const auto& [n, t] : files) {
            fs::create_directories((src / "app" / n).parent_path());
            std::ofstream(src / "app" / n) << t;
        }
        fs::path out = dir / name;
        run_out("cd " + sh_quote(src.string()) + " && zip -qr " + sh_quote(out.string()) + " app");
        by_url[url] = out.string();
    }
};

class FakeNet : public s::Net {
public:
    std::map<std::string, Value> json;
    Archives* files = nullptr;
    std::string lib;
    std::vector<std::string> asked;
    Value get_json(const std::string& url) override {
        asked.push_back(url);
        auto it = json.find(url);
        if (it == json.end()) throw std::runtime_error("HTTP 404");
        return it->second;
    }
    std::string download(const std::string& url, const std::string&, long long, const std::string&) override {
        asked.push_back(url);
        auto it = files->by_url.find(url);
        if (it == files->by_url.end()) throw std::runtime_error("HTTP 404");
        return it->second;
    }
    Value check(const std::string& path) override {
        std::string out = run_out("python3 -I -c " + sh_quote(s::check_script()) + " " + sh_quote(lib) + " " + sh_quote(path));
        auto v = Value::parse(out);
        if (!v) throw std::runtime_error("check did not run: " + out);
        return *v;
    }
};

static std::string manifest(const std::string& id, const std::string& extra = "") {
    return R"({"format":1,"id":")" + id + R"(","name":"Test","version":"1.2.0","main":"main.qml","icon":"icon-symbolic.svg")" + extra + "}";
}

static void test_prove(const fs::path& root, const fs::path& tmp) {
    Archives a{tmp / "archives", {}};
    fs::create_directories(a.dir);
    const std::string qml = "import QtQuick\nItem {}\n";
    const std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\"><path stroke=\"#ffffff\" d=\"M1 1h2\"/></svg>";
    a.zip("https://x/good.zip", "good.zip", {{"barry-app.json", manifest("io.github.someone.good", R"(,"service":"service.py")")},
                                             {"main.qml", qml}, {"service.py", "print(1)\n"}, {"icon-symbolic.svg", svg}});
    a.zip("https://x/plain.zip", "plain.zip", {{"readme.txt", "no app here"}});
    a.zip("https://x/newer.zip", "newer.zip", {{"barry-app.json", manifest("io.github.someone.newer", R"(,"minApi":99)")},
                                               {"main.qml", qml}, {"icon-symbolic.svg", svg}});
    a.zip("https://x/broken.zip", "broken.zip", {{"barry-app.json", manifest("io.github.someone.broken")}});  // no main.qml
    a.zip("https://x/dice.zip", "dice.zip", {{"barry-app.json", manifest("io.github.project-barry.dice")}, {"main.qml", qml},
                                             {"icon-symbolic.svg", svg}});
    {
        std::ofstream(a.dir / "junk.zip") << "not a zip";
        a.by_url["https://x/junk.zip"] = (a.dir / "junk.zip").string();
    }
    FakeNet net;
    net.files = &a;
    net.lib = (root / "sm8550-overlay/usr/lib/barry_launcher").string();
    auto rel = [](const std::string& files) {
        return parse(R"([{"tag_name":"v1.2.0","published_at":"2026-11-01T00:00:00Z","assets":[)" + files + "]}]");
    };
    auto asset = [](const std::string& n) { return R"({"name":")" + n + R"(","browser_download_url":"https://x/)" + n + R"("})"; };
    net.json["https://api.github.com/repos/o/good/releases?per_page=30"] = rel(asset("good.zip"));
    // Two archives, the first not an app: the second is found.
    net.json["https://api.github.com/repos/o/two/releases?per_page=30"] = rel(asset("plain.zip") + "," + asset("good.zip"));
    net.json["https://api.github.com/repos/o/plain/releases?per_page=30"] = rel(asset("plain.zip"));
    net.json["https://api.github.com/repos/o/newer/releases?per_page=30"] = rel(asset("newer.zip"));
    net.json["https://api.github.com/repos/o/broken/releases?per_page=30"] = rel(asset("broken.zip"));
    net.json["https://api.github.com/repos/o/junk/releases?per_page=30"] = rel(asset("junk.zip"));
    net.json["https://api.github.com/repos/o/none/releases?per_page=30"] = parse("[]");
    net.json["https://api.github.com/repos/o/txt/releases?per_page=30"] = rel(R"({"name":"a.txt","browser_download_url":"https://x/a.txt"})");
    net.json["https://api.github.com/repos/o/dice/releases?per_page=30"] = rel(asset("dice.zip"));
    net.json["https://api.github.com/repos/o/gone/releases?per_page=30"] = rel(asset("gone.zip"));

    const std::map<std::string, std::string> official = {{"io.github.project-barry.dice", "Dice"}};
    auto line = [](const std::string& url, const std::string& asset = "") {
        s::Line l;
        l.number = 1;
        l.url = url;
        l.asset = asset;
        l.where = s::classify(url);
        return l;
    };
    std::set<std::string> listed;
    s::Proof p = s::prove(line("https://github.com/o/good"), net, official, listed);
    CHECK(p.ok);
    if (!p.ok) std::fprintf(stderr, "good: %s\n", p.why.c_str());
    CHECK(p.app["barryId"].str() == "io.github.someone.good");
    CHECK(p.app["version"].str() == "1.2.0" && p.app["tag"].str() == "v1.2.0" && p.app["assetName"].str() == "good.zip");
    CHECK(p.app["service"].truthy());
    CHECK(p.app["icon"].str().rfind("data:image/svg+xml;base64,", 0) == 0);
    CHECK(p.app["feed"].str() == "https://api.github.com/repos/o/good/releases?per_page=30" && p.app["direct"].str().empty());

    p = s::prove(line("https://github.com/o/two"), net, official, listed);
    CHECK(p.ok && p.app["assetName"].str() == "good.zip");
    p = s::prove(line("https://github.com/o/plain"), net, official, listed);
    CHECK(!p.ok && p.code == "notapp" && p.why == "Not a Barry app (no valid barry-app.json)");
    p = s::prove(line("https://github.com/o/newer"), net, official, listed);
    CHECK(!p.ok && p.code == "minapi" && p.why == "Needs a newer PB-OS (minApi 99)");
    p = s::prove(line("https://github.com/o/broken"), net, official, listed);
    CHECK(!p.ok && p.code == "invalid" && p.why.rfind("Invalid package: ", 0) == 0);
    p = s::prove(line("https://github.com/o/junk"), net, official, listed);
    CHECK(!p.ok && p.code == "invalid");
    p = s::prove(line("https://github.com/o/none"), net, official, listed);
    CHECK(!p.ok && p.code == "norelease" && p.why == "No release");
    p = s::prove(line("https://github.com/o/txt"), net, official, listed);
    CHECK(!p.ok && p.code == "noarchive" && p.why == "No archive in the release");
    p = s::prove(line("https://github.com/o/good", "^nothing"), net, official, listed);
    CHECK(!p.ok && p.code == "nomatch");
    p = s::prove(line("https://github.com/o/missing"), net, official, listed);
    CHECK(!p.ok && p.code == "unreachable");
    p = s::prove(line("https://github.com/o/gone"), net, official, listed);
    CHECK(!p.ok && p.code == "download" && p.why == "Download failed: HTTP 404");
    p = s::prove(line("https://github.com/o/dice"), net, official, listed);
    CHECK(!p.ok && p.code == "official" && p.why == "Already in the official list (shown from there: Dice)");
    listed.insert("io.github.someone.good");
    p = s::prove(line("https://github.com/o/good"), net, official, listed);
    CHECK(!p.ok && p.code == "duplicate");
    listed.clear();
    // A direct download: no feed, never updated.
    a.by_url["https://dl.example.org/good.zip"] = a.by_url["https://x/good.zip"];
    a.by_url["https://dl.example.org/plain.zip"] = a.by_url["https://x/plain.zip"];
    p = s::prove(line("https://dl.example.org/good.zip"), net, official, listed);
    CHECK(p.ok && p.app["direct"].str() == "https://dl.example.org/good.zip" && p.app["feed"].str().empty() && p.app["tag"].str().empty());
    p = s::prove(line("https://dl.example.org/plain.zip"), net, official, listed);
    CHECK(!p.ok && p.code == "notapp");
}

// ----------------------------------------------------------- the file ---
static Value app(const std::string& bid, const std::string& extra = "") {
    return parse(R"({"barryId":")" + bid + R"(","name":"N","version":"1.0","icon":"","service":false,"type":"qml",
        "url":"https://github.com/a/b","feed":"https://api.github.com/repos/a/b/releases?per_page=30","asset":"","assetName":"b.zip","tag":"v1","direct":""})" +
                 extra);
}

static void test_file() {
    Value doc = s::parse_file("");
    CHECK(doc["format"].as_int() == 1 && doc["sources"].size() == 0);
    std::string id1 = s::add_source(doc, "url", "https://github.com/a/b", {app("io.github.a.b")}, "2026-11-29T10:00:00Z");
    std::string id2 = s::add_source(doc, "list", "my-apps.csv", {app("io.github.a.c"), app("io.github.a.d")}, "2026-11-29T11:00:00Z");
    CHECK(id1 == "s1" && id2 == "s2");
    // Round trip: what is written reads back the same.
    Value back = s::parse_file(doc.dump(1));
    CHECK(back.dump() == doc.dump());
    CHECK(back["sources"].at(1)["file"].str() == "my-apps.csv" && back["sources"].at(1)["kind"].str() == "list");
    CHECK(s::listed(back) == std::set<std::string>({"io.github.a.b", "io.github.a.c", "io.github.a.d"}));
    // Anything not as it should be is left out.
    Value bad = parse(doc.dump());
    bad["sources"].push(parse(R"({"id":"x","kind":"weird","apps":[]})"));
    bad["sources"].items()[0]["apps"].push(parse(R"({"barryId":"NOPE","feed":"https://x"})"));
    bad["sources"].items()[0]["apps"].push(parse(R"({"barryId":"io.github.a.e","feed":"http://x"})"));
    bad["sources"].items()[0]["apps"].push(parse(R"({"barryId":"io.github.a.f","icon":"javascript:x","direct":"https://x/f.zip"})"));
    Value cleaned = s::parse_file(bad.dump());
    CHECK(cleaned["sources"].size() == 2);
    CHECK(cleaned["sources"].at(0)["apps"].size() == 2);
    CHECK(cleaned["sources"].at(0)["apps"].at(1)["icon"].str().empty());
    CHECK(s::parse_file("{\"format\":2,\"sources\":[]}")["sources"].size() == 0);
    CHECK(s::parse_file("not json")["sources"].size() == 0);

    CHECK(s::set_installed(doc, "io.github.a.c", "v2", "c-2.zip", "2.0"));
    CHECK(!s::set_installed(doc, "io.github.a.zz", "v2", "", ""));
    CHECK(doc["sources"].at(1)["apps"].at(0)["tag"].str() == "v2");
    CHECK(s::remove_app(doc, "io.github.a.b"));  // its source, left empty, goes
    CHECK(doc["sources"].size() == 1 && doc["sources"].at(0)["id"].str() == "s2");
    CHECK(!s::remove_app(doc, "io.github.a.b"));
    // A new source takes the first free id.
    CHECK(s::add_source(doc, "url", "https://x/y.zip", {app("io.github.a.y")}, "t") == "s1");
    CHECK(s::remove_source(doc, "s2"));
    CHECK(!s::remove_source(doc, "s2"));
    CHECK(s::listed(doc) == std::set<std::string>({"io.github.a.y"}));
}

static void test_entries() {
    Value doc = s::parse_file("");
    s::add_source(doc, "url", "u1", {app("io.github.a.b", "")}, "t");
    s::add_source(doc, "list", "l.csv", {app("io.github.a.b"), app("io.github.project-barry.dice"), app("io.github.a.c")}, "t");
    const std::map<std::string, std::string> official = {{"io.github.project-barry.dice", "Dice"}};
    auto e = s::entries(doc, official);
    // Each once (the first source's), none the catalog has.
    CHECK(e.size() == 2);
    if (e.size() == 2) {
        CHECK(e[0]["id"].str() == "user-io.github.a.b" && e[0]["sourceId"].str() == "s1");
        CHECK(e[1]["id"].str() == "user-io.github.a.c" && e[1]["sourceId"].str() == "s2");
        CHECK(e[0]["summary"].str() == s::USER_SUMMARY && e[0]["category"].str() == "barry" && e[0]["user"].truthy());
        // The daemon's own entry check takes them.
        pq::barry::Entry be = pq::barry::entry(e[0]);
        CHECK(be.error.empty() && be.user && be.feed == "https://api.github.com/repos/a/b/releases?per_page=30");
        CHECK(be.asset_name == "b.zip" && be.tag == "v1");
    }
    // A direct one.
    Value d = s::parse_file("");
    s::add_source(d, "url", "u", {parse(R"({"barryId":"io.github.a.z","direct":"https://x/z.zip","service":true})")}, "t");
    auto de = s::entries(d, {});
    CHECK(de.size() == 1);
    if (!de.empty()) {
        pq::barry::Entry be = pq::barry::entry(de[0]);
        CHECK(be.error.empty() && be.direct == "https://x/z.zip" && be.feed.empty() && be.service);
    }
}

// The service question for a user's app: asked before the download from
// what was seen when it was added, and again from the download.
static void test_consent() {
    Value seen = parse(R"({"service":"yes"})");
    CHECK(pq::barry::needs_consent(seen, Value()));
    CHECK(!pq::barry::needs_consent(seen, parse(R"({"service":"service.py"})")));
    CHECK(!pq::barry::needs_consent(Value::object(), Value()));
    // The check script's answer for an app without one.
    CHECK(!pq::barry::needs_consent(parse(R"({"ok":true,"service":""})"), Value()));
    CHECK(pq::barry::needs_consent(parse(R"({"ok":true,"service":"service.py"})"), Value()));
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <repo root>\n", argv[0]);
        return 2;
    }
    fs::path root = argv[1];
    fs::path tmp = fs::temp_directory_path() / ("store-sources-test-" + std::to_string(::getpid()));
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    test_classify();
    test_csv();
    test_choose();
    test_prove(root, tmp);
    test_file();
    test_entries();
    test_consent();
    fs::remove_all(tmp);
    std::printf("store sources: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
