#include "app/start_guard.h"

#include "platform/files.h"

namespace app {

StartGuard::StartGuard(std::string file) : file_(std::move(file)) {
    if (file_.empty()) return;
    std::string text;
    if (platform::read_file(file_, text) && text.size() == 1 && text[0] >= '0' && text[0] <= '9') before_ = text[0] - '0';
    // After a careful start it counts from the beginning.
    platform::write_file(file_, std::string(1, static_cast<char>('0' + (careful() ? 1 : before_ + 1))));
}

void StartGuard::lasted() {
    if (lasted_) return;
    lasted_ = true;
    if (!file_.empty()) platform::write_file(file_, "0");
}

size_t empty_folder(const std::string& folder) {
    std::vector<platform::Entry> found;
    size_t count = 0;
    if (folder.empty() || !platform::list_folder(folder, found)) return 0;
    for (const platform::Entry& e : found)
        if (!e.folder) platform::remove_file(folder + "/" + e.name), ++count;
    return count;
}

}  // namespace app
