#include "torrent/heavy_check.h"

#include <algorithm>
#include <cstring>

#include "server/socket.h"
#include "torrent/pretend_seeder.h"

namespace torrent {
namespace {

constexpr uint32_t kPiece = 2 * 1024 * 1024, kPortion = 256 * 1024;
constexpr uint64_t kSize = 96 * 1024 * 1024;
constexpr int kPeople = 16;

// Every eight bytes tell where they are.
class Pattern : public player::ByteSource {
public:
    uint64_t size() const override { return kSize; }
    void cancel() override {}
    int32_t read(uint64_t position, uint8_t* out, uint32_t size) override {
        size = static_cast<uint32_t>(std::min<uint64_t>(size, kSize - std::min(position, kSize)));
        for (uint32_t done = 0; done < size;) {
            const uint64_t at = position + done;
            uint64_t word = at / 8 * 0x9E3779B97F4A7C15ull;
            word ^= word >> 29;
            const uint32_t from = at % 8, n = std::min(8 - from, size - done);
            std::memcpy(out + done, reinterpret_cast<const uint8_t*>(&word) + from, n);
            done += n;
        }
        return static_cast<int32_t>(size);
    }
};

}  // namespace

HeavyResult check_heavy(uint64_t memory, const std::function<bool(const Stats&)>& tell) {
    HeavyResult result;
    const auto fail = [&](const char* why) {
        result.error = why;
        return result;
    };
    const auto film = std::make_shared<Pattern>();
    const std::string info = describe_file(*film, "film.mkv", kPiece);
    std::vector<std::unique_ptr<PretendSeeder>> sharing;
    std::vector<Address> peers;
    for (uint32_t i = 0; i < kPeople; ++i) {
        PretendSeeder::Manners manners;
        const auto usual = static_cast<uint32_t>(kHeavyLine / kPeople);
        manners.bytes_a_second = usual / 2 + usual * i / (kPeople - 1);
        manners.far_ms = 100;
        sharing.push_back(std::make_unique<PretendSeeder>(film, info, kPiece, manners));
        if (!sharing.back()->start()) return fail("those who share do not start");
        peers.push_back({server::kLoopback, sharing.back()->port()});
    }
    Options options;
    options.memory = memory;
    options.allow_local = true;
    options.give_up_ms = 15000;
    Torrent engine(options);
    Source source;
    source.hash = sha1(info.data(), info.size());
    if (!engine.start(source)) return fail("no thread for the engine");
    engine.add_peers(peers);

    // Read on a thread of its own, at the speed of the film.
    std::atomic<bool> done{false}, wrong{false}, leaving{false};
    std::atomic<uint32_t> first{0}, jump{0}, waited{0};
    TorrentIo io(engine);
    platform::Thread reader;
    const bool ok = reader.start("reader", 128 * 1024, [&] {
        const auto f = io.open("");
        std::vector<uint8_t> got(kPortion), right(kPortion);
        const auto read = [&](uint64_t at) {
            if (f->read(at, got.data(), kPortion) != static_cast<int32_t>(kPortion)) return false;
            film->read(at, right.data(), kPortion);
            if (got != right) wrong = true;
            return got == right;
        };
        for (const uint64_t from : {uint64_t{0}, uint64_t{70 * 1024 * 1024}}) {
            const uint64_t begin = platform::now_us();
            if (!f || !read(from)) break;
            (from ? jump : first) = static_cast<uint32_t>((platform::now_us() - begin) / 1000);
            // The player holds a few seconds; so much is let pass before it counts.
            uint64_t due = platform::now_us() + 4 * 1000 * 1000;
            for (uint64_t at = from + kPortion; at < from + 13 * 1500 * 1000; at += kPortion) {
                if (!read(at)) break;
                due += static_cast<uint64_t>(kPortion * 1e6 / kHeavyFilm);
                const uint64_t now = platform::now_us();
                if (now > due) {
                    waited += static_cast<uint32_t>((now - due) / 1000);
                    due = now;
                }
                // Not further ahead than those seconds.
                for (uint64_t t = now; t + 4 * 1000 * 1000 < due && !leaving; t = platform::now_us()) platform::sleep_us(5000);
            }
        }
        done = true;
    });
    if (!ok) return fail("no thread for the reader");
    bool stopped = false;
    while (!done && !stopped) {
        platform::sleep_us(100 * 1000);
        stopped = !tell(engine.stats());
    }
    result.stats = engine.stats();
    const std::string why = engine.error();
    leaving = true;
    io.cancel();
    engine.stop();
    reader.join();
    result.first_ms = first, result.jump_ms = jump, result.waited_ms = waited;
    result.error = stopped ? "stopped" : wrong ? "wrong bytes" : !why.empty() ? why : !jump ? "the film was not read" : jump > 6000 ? "the jump took too long" : waited > 1000 ? "it did not keep up" : "";
    return result;
}

}  // namespace torrent
