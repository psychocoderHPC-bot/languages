#pragma once

#include "backend.hpp"

#include <alpaka/alpaka.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace lev::alpaka {
using Index = std::size_t;
using namespace ::alpaka;
constexpr auto usedApi = api::ALPAKA_USE_API{};
constexpr auto deviceSpecs = alpaka::meta::filter(
    [](auto const& spec) constexpr
    { return std::is_same_v<ALPAKA_TYPEOF(getApi(spec)), ALPAKA_TYPEOF(usedApi)>; },
    onHost::enabledDeviceSpecs);
constexpr auto backends = onHost::allBackends(deviceSpecs, exec::enabledExecutors);

using ComputeFn = void (*)(char**, Index, long*);

template<std::size_t BackendIndex>
bool availableFor() noexcept {
    try {
        auto selector = onHost::makeDeviceSelector(onHost::DeviceSpec{std::get<BackendIndex>(backends)});
        if (!selector.isAvailable()) return false;
        auto device = selector.makeDevice(0);
        auto probe = onHost::alloc<std::uint8_t>(device, Index{1});
        alpaka::unused(probe);
        return true;
    } catch (...) {
        return false;
    }
}

inline std::string lowerFirst(std::string value) {
    if (!value.empty() && value.front() >= 'A' && value.front() <= 'Z')
        value.front() = char(value.front() - 'A' + 'a');
    return value;
}

template<std::size_t BackendIndex>
std::string backendName() {
    auto const& backend = std::get<BackendIndex>(backends);
    auto const spec = onHost::DeviceSpec{backend};
    return lowerFirst(std::string(onHost::getName(spec.getApi()))) + ":"
        + lowerFirst(std::string(onHost::getName(spec.getDeviceKind()))) + ":"
        + lowerFirst(std::string(onHost::getName(getExecutor(backend))));
}

struct BackendEntry {
    std::string name;
    ComputeFn compute;
    bool (*available)() noexcept;
};

template<typename Compute, std::size_t BackendIndex>
BackendEntry makeEntry() {
    return {backendName<BackendIndex>(), &Compute::template run<BackendIndex>, &availableFor<BackendIndex>};
}

template<typename Compute, std::size_t... BackendIndex>
std::vector<BackendEntry> makeRegistry(std::index_sequence<BackendIndex...>) {
    return {makeEntry<Compute, BackendIndex>()...};
}

template<typename Compute>
std::vector<BackendEntry> const& registry() {
    static auto const entries = makeRegistry<Compute>(
        std::make_index_sequence<std::tuple_size_v<std::remove_cvref_t<decltype(backends)>>>{});
    return entries;
}

template<typename Compute>
int backendCount() noexcept {
    return static_cast<int>(registry<Compute>().size());
}

template<typename Compute>
char const* backendNameAt(int index) noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= registry<Compute>().size()) return nullptr;
    return registry<Compute>()[static_cast<std::size_t>(index)].name.c_str();
}

template<typename Compute>
int backendAvailableAt(int index) noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= registry<Compute>().size()) return 0;
    return registry<Compute>()[static_cast<std::size_t>(index)].available() ? 1 : 0;
}

template<typename Compute>
distances_result_t* computeBackend(int index, char** words, int count) noexcept {
    auto const& entries = registry<Compute>();
    if (index < 0 || static_cast<std::size_t>(index) >= entries.size()) return nullptr;
    if (count < 0 || (count && !words)) return nullptr;
    Index const pairs = divCeil(Index(count) * Index(count - 1), Index{2});
    if (pairs > static_cast<Index>(std::numeric_limits<int>::max())
        || pairs > std::numeric_limits<Index>::max() / sizeof(long))
        return nullptr;
    auto* r = static_cast<distances_result_t*>(std::malloc(sizeof(distances_result_t)));
    if (!r) return nullptr;
    *r = {static_cast<long*>(std::malloc(pairs*sizeof(long))),int(pairs)};
    if (!pairs) return r;
    if (r->distances) {
        try {
            entries[static_cast<std::size_t>(index)].compute(words,Index(count),r->distances);
            return r;
        } catch (...) { std::free(r->distances); }
    }
    std::free(r);
    return nullptr;
}
} // namespace lev::alpaka

// Define the C symbols loaded by dispatcher.cpp for one compute<BackendIndex> specialization.
#define LEV_ALPAKA_DEFINE_BACKEND_EXPORTS(Compute) \
    extern "C" int lev_alpaka_backend_count() noexcept { \
        return lev::alpaka::backendCount<Compute>(); \
    } \
    extern "C" char const* lev_alpaka_backend_name(int index) noexcept { \
        return lev::alpaka::backendNameAt<Compute>(index); \
    } \
    extern "C" int lev_alpaka_backend_available(int index) noexcept { \
        return lev::alpaka::backendAvailableAt<Compute>(index); \
    } \
    extern "C" distances_result_t* lev_alpaka_compute(int index, char** words, int count) noexcept { \
        return lev::alpaka::computeBackend<Compute>(index, words, count); \
    }
