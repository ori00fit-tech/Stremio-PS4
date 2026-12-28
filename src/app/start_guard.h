// Notices when the application ends again and again soon after it began: then something
// that is kept may be the reason. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace app {

class StartGuard {
public:
    explicit StartGuard(std::string file);  // "" for none
    // Three starts in a row did not last.
    bool careful() const { return before_ >= kMost; }
    int before() const { return before_; }
    // Once it runs for a while, or is closed as it should be.
    void lasted();
    void update(uint64_t running_us) { if (running_us > kLongEnoughUs) lasted(); }

private:
    static constexpr int kMost = 3;
    static constexpr uint64_t kLongEnoughUs = 20 * 1000 * 1000;
    const std::string file_;
    int before_ = 0;
    bool lasted_ = false;
};

// Removes the files of a folder, not folders in it. Only for what can be loaded again.
size_t empty_folder(const std::string& folder);

}  // namespace app
