// LightHaar - MIT licence, see LICENSE.
// Minimal test helpers: no dependency, so the tests build anywhere the
// library builds (including small cross-compiled targets).
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>

static int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

#define CHECK_MSG(cond, ...)                                                     \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s: ", __FILE__, __LINE__, #cond); \
            std::fprintf(stderr, __VA_ARGS__);                                   \
            std::fprintf(stderr, "\n");                                          \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

inline int test_result(const char* name)
{
    if (g_failures) std::fprintf(stderr, "%s: %d failure(s)\n", name, g_failures);
    else std::printf("%s: ok\n", name);
    return g_failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

// Small deterministic PRNG (xorshift32), identical on every platform.
struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed ? seed : 1) {}
    uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    int range(int lo, int hi) { return lo + int(next() % uint32_t(hi - lo + 1)); }
};
