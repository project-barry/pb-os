#include "findfiles.h"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace pq {

namespace {

std::vector<std::string> names_in(const std::string& dir) {
    std::vector<std::string> out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    while (auto* e = readdir(d)) {
        if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
        out.emplace_back(e->d_name);
    }
    closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

void walk(const std::string& root, const std::string& dir, int depth, const std::function<bool(const std::string&)>& want,
          pj::Value& out, size_t cap, int max_depth) {
    for (const auto& name : names_in(dir)) {
        if (out.size() >= cap) return;
        if (name.empty() || name[0] == '.') continue;
        std::string path = dir.back() == '/' ? dir + name : dir + "/" + name;
        struct stat lst {};
        if (lstat(path.c_str(), &lst) != 0 || S_ISLNK(lst.st_mode)) continue;
        if (S_ISDIR(lst.st_mode)) {
            if (depth < max_depth) walk(root, path, depth + 1, want, out, cap, max_depth);
            continue;
        }
        if (!S_ISREG(lst.st_mode) || !want(name)) continue;
        pj::Value f = pj::Value::object();
        f["path"] = path;
        f["name"] = name;
        f["folder"] = dir == root ? "" : dir.substr(root.size() + 1);
        f["size"] = static_cast<long long>(lst.st_size);
        f["mtime"] = static_cast<long long>(lst.st_mtime);
        out.push(f);
    }
}

}  // namespace

void find_files(const std::string& root, const std::function<bool(const std::string&)>& want, pj::Value& out,
                size_t cap, int max_depth) {
    walk(root, root, 0, want, out, cap, max_depth);
}

}  // namespace pq
