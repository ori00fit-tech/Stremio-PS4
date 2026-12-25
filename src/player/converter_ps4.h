// draw_nv12() spread over several cores.
#pragma once

#include <orbis/libkernel.h>

#include "player/yuv.h"

namespace player {

class Converter {
public:
    Converter();
    ~Converter();
    // Returns when the whole picture is drawn. Works with fewer threads as well.
    void draw(const Nv12Image& image, uint32_t* dst, int dst_stride, Rect rect);

private:
    static constexpr int kHelpers = 3;  // besides the caller
    struct Helper {
        Converter* owner = nullptr;
        OrbisPthread thread = {};
        int part = 0;
        bool running = false;
    };
    static void* thread_main(void* helper);
    void draw_part(int part) const;

    OrbisPthreadMutex mutex_ = {};  // guards the numbers below; the job is constant while they are read
    OrbisPthreadCond start_ = {}, done_ = {};
    Helper helpers_[kHelpers];
    int parts_ = 1, unfinished_ = 0;
    uint32_t round_ = 0;
    bool stop_ = false;

    Nv12Image image_ = {};
    uint32_t* dst_ = nullptr;
    int stride_ = 0;
    Rect rect_ = {};
};

}  // namespace player
