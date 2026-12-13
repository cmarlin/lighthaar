// LightHaar - MIT licence, see LICENSE.
#include "check.h"
#include "rangecoder.h"

#include <vector>

using namespace lh;

struct Symbol {
    int ctx;     // -1: direct bits
    uint32_t value;
    int bits;
};

static std::vector<Symbol> make_symbols(Rng& rng, int count)
{
    std::vector<Symbol> s;
    for (int i = 0; i < count; ++i) {
        if (rng.range(0, 9) == 0) {
            const int bits = rng.range(1, 24);
            s.push_back({-1, rng.next() & ((1u << bits) - 1), bits});
        } else {
            const int ctx = rng.range(0, 3);
            // Skewed sources: context k emits 1 with probability ~ k/4.
            s.push_back({ctx, uint32_t(rng.range(0, 3) < ctx), 1});
        }
    }
    return s;
}

static void test_round_trip()
{
    Rng rng(7);
    for (int run = 0; run < 50; ++run) {
        const auto symbols = make_symbols(rng, rng.range(0, 5000));
        std::vector<uint8_t> buf;
        RangeEncoder enc(buf);
        uint16_t pe[4] = {kProbInit, kProbInit, kProbInit, kProbInit};
        for (const Symbol& s : symbols) {
            if (s.ctx < 0) enc.encode_direct(s.value, s.bits);
            else enc.encode(pe[s.ctx], int(s.value));
        }
        enc.flush();

        RangeDecoder dec(buf.data(), buf.size());
        uint16_t pd[4] = {kProbInit, kProbInit, kProbInit, kProbInit};
        bool ok = true;
        for (const Symbol& s : symbols) {
            const uint32_t v = s.ctx < 0 ? dec.decode_direct(s.bits) : uint32_t(dec.decode(pd[s.ctx]));
            ok = ok && v == s.value;
        }
        CHECK_MSG(ok, "run %d", run);
        CHECK(!dec.overrun());
    }
}

// A very predictable source must compress well.
static void test_compression()
{
    std::vector<uint8_t> buf;
    RangeEncoder enc(buf);
    uint16_t p = kProbInit;
    for (int i = 0; i < 100000; ++i) enc.encode(p, 0);
    enc.flush();
    // Shift-5 adaptation caps a probability near 1 - 31/2048: a certain bit
    // still costs ~0.022 bit, i.e. ~275 bytes for 100000 bits.
    CHECK_MSG(buf.size() < 320, "%zu bytes", buf.size());
}

// Decoding a truncated stream must not read past the end, and must say so.
static void test_truncated()
{
    Rng rng(9);
    std::vector<uint8_t> buf;
    RangeEncoder enc(buf);
    for (int i = 0; i < 10000; ++i) enc.encode_direct(rng.next() & 0xFF, 8);
    enc.flush();
    buf.resize(buf.size() / 2);
    buf.shrink_to_fit();
    RangeDecoder dec(buf.data(), buf.size());
    for (int i = 0; i < 10000; ++i) dec.decode_direct(8);
    CHECK(dec.overrun());
}

int main()
{
    test_round_trip();
    test_compression();
    test_truncated();
    return test_result("test_rangecoder");
}
