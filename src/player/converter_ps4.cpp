#include "player/converter_ps4.h"

#include "app/log.h"

namespace player {

Converter::Converter() {
    scePthreadMutexInit(&mutex_, nullptr, "converter");
    scePthreadCondInit(&start_, nullptr, "converter");
    scePthreadCondInit(&done_, nullptr, "converter");
    scePthreadMutexLock(&mutex_);
    for (Helper& h : helpers_) {
        h.owner = this;
        h.part = parts_;
        const int rc = scePthreadCreate(&h.thread, nullptr, thread_main, &h, "converter");
        if (rc < 0) {
            app::logf("converter: thread failed 0x%08X", static_cast<unsigned>(rc));
            break;
        }
        h.running = true;
        ++parts_;
    }
    scePthreadMutexUnlock(&mutex_);
}

Converter::~Converter() {
    scePthreadMutexLock(&mutex_);
    stop_ = true;
    scePthreadCondBroadcast(&start_);
    scePthreadMutexUnlock(&mutex_);
    for (Helper& h : helpers_)
        if (h.running) scePthreadJoin(h.thread, nullptr);
    scePthreadCondDestroy(&start_);
    scePthreadCondDestroy(&done_);
    scePthreadMutexDestroy(&mutex_);
}

void* Converter::thread_main(void* argument) {
    const Helper& helper = *static_cast<Helper*>(argument);
    Converter& c = *helper.owner;
    uint32_t round = 0;
    scePthreadMutexLock(&c.mutex_);
    for (;;) {
        while (!c.stop_ && c.round_ == round) scePthreadCondWait(&c.start_, &c.mutex_);
        if (c.stop_) break;
        round = c.round_;
        scePthreadMutexUnlock(&c.mutex_);
        c.draw_part(helper.part);
        scePthreadMutexLock(&c.mutex_);
        if (--c.unfinished_ == 0) scePthreadCondSignal(&c.done_);
    }
    scePthreadMutexUnlock(&c.mutex_);
    return nullptr;
}

void Converter::draw_part(int part) const {
    draw_nv12(image_, dst_, stride_, rect_, rect_.h * part / parts_, rect_.h * (part + 1) / parts_);
}

void Converter::draw(const Nv12Image& image, uint32_t* dst, int dst_stride, Rect rect) {
    scePthreadMutexLock(&mutex_);
    image_ = image;
    dst_ = dst;
    stride_ = dst_stride;
    rect_ = rect;
    unfinished_ = parts_ - 1;
    ++round_;
    scePthreadCondBroadcast(&start_);
    scePthreadMutexUnlock(&mutex_);
    draw_part(0);
    scePthreadMutexLock(&mutex_);
    while (unfinished_ > 0) scePthreadCondWait(&done_, &mutex_);
    scePthreadMutexUnlock(&mutex_);
}

}  // namespace player
