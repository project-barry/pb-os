#include "places.h"

#include <unistd.h>

#include <map>
#include <mutex>

#include "util.h"

namespace pq {

using pj::Value;

namespace {
const std::string MEDIA = "/run/pbos-qam/media";
std::mutex mount_lock;
std::vector<std::string> own_mounts;
}  // namespace

// Where they are mounted, else mounted here while a picker is open
// (SteamOS mounts only ext4 microSD cards; pbos-update mounts the others
// only while it looks).
std::vector<std::string> drive_mounts(const std::string& kind, const std::string& why) {
    RunOpts o;
    o.timeout = 5;
    auto r = run({"lsblk", "-J", "-l", "-o", "NAME,PATH,PKNAME,FSTYPE,TRAN,MOUNTPOINTS"}, o);
    auto parsed = Value::parse(r.out);
    if (!parsed) return {};
    std::map<std::string, Value> by_name;
    for (const auto& d : (*parsed)["blockdevices"].items()) by_name[d["name"].str()] = d;
    auto top = [&](Value d) {
        while (by_name.count(d["pkname"].str())) d = by_name[d["pkname"].str()];
        return d;
    };
    std::string system;
    for (const auto& line : split_lines(rd("/proc/self/mounts"))) {
        auto a = line.find(' ');
        if (a == std::string::npos || line.compare(a + 1, 2, "/ ") != 0) continue;
        std::string dev = basename(line.substr(0, a));
        if (by_name.count(dev)) system = top(by_name[dev])["name"].str();
    }
    const std::map<std::string, std::string> FS = {{"vfat", "vfat"}, {"exfat", "exfat"}, {"ext4", "ext4"}, {"ntfs", "ntfs3"}};
    std::vector<std::string> out;
    for (const auto& [name, d] : by_name) {
        Value disk = top(d);
        std::string fs = d["fstype"].str();
        if (!FS.count(fs) || disk["name"].str() == system) continue;
        bool sd = disk["name"].str().rfind("mmcblk", 0) == 0, usb = disk["tran"].str() == "usb";
        if (!((kind == "sd" && sd) || (kind == "usb" && usb))) continue;
        std::string dir;
        for (const auto& m : d["mountpoints"].items())
            if (m.is_string() && !m.str().empty()) { dir = m.str(); break; }
        if (dir.empty()) {
            dir = MEDIA + "/" + name;
            makedirs(dir);
            const User& u = desktop_user();
            std::string opts = "nosuid,nodev,noexec";
            if (fs != "ext4") opts += ",uid=" + std::to_string(u.uid) + ",gid=" + std::to_string(u.gid);
            // Read-only when it can't be written (a locked card): Keep still works.
            auto m = run({"mount", "-t", FS.at(fs), "-o", opts, d["path"].str(), dir}, o);
            if (m.code != 0) m = run({"mount", "-t", FS.at(fs), "-o", "ro," + opts, d["path"].str(), dir}, o);
            if (m.code != 0) {
                log("%s: mounting %s failed: %s", why.c_str(), d["path"].str().c_str(), trim(m.err + m.out).c_str());
                ::rmdir(dir.c_str());
                continue;
            }
            std::lock_guard<std::mutex> g(mount_lock);
            own_mounts.push_back(dir);
        }
        out.push_back(dir);
    }
    return out;
}

void close_places() {
    std::vector<std::string> mine;
    {
        std::lock_guard<std::mutex> g(mount_lock);
        mine.swap(own_mounts);
    }
    for (const auto& dir : mine) {
        run({"umount", dir});
        ::rmdir(dir.c_str());
    }
}

std::vector<std::string> place_roots(const std::string& place, const std::string& why) {
    if (place == "downloads") return {desktop_user().home + "/Downloads"};
    if (place == "sd" || place == "usb") return drive_mounts(place, why);
    return {};
}

Value place_list(const std::string& why) {
    Value out = Value::array();
    for (const auto& [id, label] : std::vector<std::pair<std::string, std::string>>{
             {"downloads", "Downloads"}, {"sd", "SD card"}, {"usb", "USB drive"}}) {
        Value p = Value::object();
        p["id"] = id;
        p["label"] = label;
        p["present"] = id == "downloads" ? is_dir(place_roots(id, why)[0]) : !drive_mounts(id, why).empty();
        out.push(p);
    }
    return out;
}

}  // namespace pq
