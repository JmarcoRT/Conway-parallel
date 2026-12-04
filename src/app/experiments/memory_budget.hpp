#pragma once

#include <cstddef>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace conway::app::detail {

inline constexpr std::size_t kMiB = 1024u * 1024u;
inline constexpr std::size_t kDefaultBenchMemMiB = 1024;
inline constexpr std::size_t kMinBenchMemMiB = 64, kMaxBenchMemMiB = 65536;

// The environment variable overrides the default limit; an invalid value is an
// error the form shows instead of silently using another limit.
inline std::size_t memoryBudget(const char* variable) {
    const char* value = std::getenv(variable);
    if (!value || !*value) return kDefaultBenchMemMiB * kMiB;
    std::size_t mib = 0;
    bool valid = true;
    for (const char* c = value; *c; ++c) {
        if (*c < '0' || *c > '9' || mib > kMaxBenchMemMiB) { valid = false; break; }
        mib = mib * 10 + static_cast<std::size_t>(*c - '0');
    }
    if (!valid || mib < kMinBenchMemMiB || mib > kMaxBenchMemMiB)
        throw std::invalid_argument(std::string(variable) + " debe ser un entero de MiB entre " +
            std::to_string(kMinBenchMemMiB) + " y " + std::to_string(kMaxBenchMemMiB) +
            " (valor actual: «" + std::string(value).substr(0, 32) + "»).");
    return mib * kMiB;
}

// Experiments on this computer only.
inline std::size_t localBenchmarkBudget() { return memoryBudget("CONWAY_BENCH_MEM_MIB"); }

}
