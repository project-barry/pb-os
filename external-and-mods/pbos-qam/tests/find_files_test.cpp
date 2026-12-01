// find_files (daemon/findfiles.cpp), which Import APK and the App Store's
// source lists search Downloads, the SD card and USB drives with: how deep,
// hidden names and links skipped, the cap, the fields. Builds anywhere (run.sh).
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include "../daemon/findfiles.h"

namespace fs = std::filesystem;
static int failures = 0, checks = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        ++checks;                                                                         \
        if (!(cond)) {                                                                    \
            ++failures;                                                                   \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                                 \
    } while (0)

static void touch(const fs::path& p, size_t size = 3) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << std::string(size, 'x');
}

static bool csv(const std::string& n) { return n.size() > 4 && n.substr(n.size() - 4) == ".csv"; }

static std::set<std::string> names(const pj::Value& out) {
    std::set<std::string> s;
    for (const auto& f : out.items()) s.insert(f["folder"].str() + "|" + f["name"].str());
    return s;
}

int main() {
    fs::path root = fs::temp_directory_path() / ("find-files-test-" + std::to_string(::getpid()));
    fs::remove_all(root);
    touch(root / "top.csv", 7);
    touch(root / "notes.txt");
    touch(root / "a/one.csv");
    touch(root / "a/b/c/d/four.csv");       // 4 folders down: found
    touch(root / "a/b/c/d/e/five.csv");     // 5 folders down: not
    touch(root / ".hidden/h.csv");          // a hidden folder: not
    touch(root / "a/.h.csv");               // a hidden file: not
    fs::create_directories(root / "elsewhere");
    touch(root / "elsewhere/../outside.csv");
    fs::create_symlink(root / "top.csv", root / "link.csv");            // a link to a file: not
    fs::create_directories(root / "real");
    touch(root / "real/r.csv");
    fs::create_directory_symlink(root / "real", root / "linkdir");      // a link to a folder: not walked

    pj::Value out = pj::Value::array();
    pq::find_files(root.string(), csv, out);
    auto got = names(out);
    CHECK(got.count("|top.csv"));
    CHECK(got.count("a|one.csv"));
    CHECK(got.count("a/b/c/d|four.csv"));
    CHECK(!got.count("a/b/c/d/e|five.csv"));
    CHECK(!got.count(".hidden|h.csv"));
    CHECK(!got.count("a|.h.csv"));
    CHECK(!got.count("|link.csv"));
    CHECK(!got.count("linkdir|r.csv"));
    CHECK(got.count("real|r.csv"));
    CHECK(got.count("|outside.csv"));
    CHECK(!got.count("|notes.txt"));
    CHECK(out.size() == 5);
    for (const auto& f : out.items()) {
        if (f["name"].str() != "top.csv") continue;
        CHECK(f["path"].str() == (root / "top.csv").string());
        CHECK(f["size"].as_int() == 7);
        CHECK(f["mtime"].as_int() > 0);
    }

    // The cap counts across calls into the same list (several drives).
    for (int i = 0; i < 30; i++) touch(root / "many" / ("f" + std::to_string(i) + ".csv"));
    pj::Value capped = pj::Value::array();
    pq::find_files(root.string(), csv, capped, 10);
    CHECK(capped.size() == 10);
    pq::find_files((root / "many").string(), csv, capped, 10);
    CHECK(capped.size() == 10);
    pj::Value shallow = pj::Value::array();
    pq::find_files(root.string(), csv, shallow, 500, 0);  // the top only
    CHECK(names(shallow) == std::set<std::string>({"|outside.csv", "|top.csv"}));
    pj::Value none = pj::Value::array();
    pq::find_files((root / "missing").string(), csv, none);
    CHECK(none.size() == 0);

    fs::remove_all(root);
    std::printf("find_files: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
