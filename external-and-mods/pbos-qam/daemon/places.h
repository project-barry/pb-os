// Where the user keeps files to import (Import APK, the App Store's source
// lists): Downloads, the SD card and USB drives. Drives SteamOS has not
// mounted are mounted under /run/pbos-qam/media while a picker is open,
// and unmounted when it closes (close_places).
#pragma once

#include <string>
#include <vector>

#include "json.h"

namespace pq {

// Drives of one kind ("sd": the card slot, "usb") as folders; the disk the
// system runs from is never one. why: what is looking, for the journal.
std::vector<std::string> drive_mounts(const std::string& kind, const std::string& why);
// The folders of a place ("downloads", "sd", "usb").
std::vector<std::string> place_roots(const std::string& place, const std::string& why);
// [{id, label, present}] for the three places.
pj::Value place_list(const std::string& why);
// The picker closed: the drives mounted for it go.
void close_places();

}  // namespace pq
