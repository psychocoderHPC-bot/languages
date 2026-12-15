#include "backend.hpp"

#include <dlfcn.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef LEV_ALPAKA_BUILT_APIS
#    define LEV_ALPAKA_BUILT_APIS ""
#endif

namespace {
using CountFn = int (*)() noexcept;
using NameFn = char const* (*)(int) noexcept;
using AvailableFn = int (*)(int) noexcept;
using ComputeFn = distances_result_t* (*)(int, char**, int) noexcept;

struct Entry {
    std::string name;
    int local;
    AvailableFn available;
    ComputeFn compute;
};

struct State {
    std::vector<Entry> entries;
    std::string errors;
    std::string program;
    std::atomic<int> selected{-1};
    std::once_flag once;
};

State& state() {
    static State value;
    return value;
}

std::string executableDirectory() {
    char buffer[4096];
    ssize_t const length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    std::string path = length > 0 ? std::string(buffer, static_cast<std::size_t>(length)) : state().program;
    auto const slash = path.find_last_of('/');
    if (slash == std::string::npos) return ".";
    return slash == 0 ? "/" : path.substr(0, slash);
}

void loadLibraries() {
    auto& current = state();
    auto const directory = executableDirectory();
    std::stringstream stream{LEV_ALPAKA_BUILT_APIS};
    std::string api;
    while (std::getline(stream, api, ',')) {
        if (api.empty()) continue;
        std::string path = directory;
        if (path.back() != '/') path += '/';
        path += "liblevenshtein_alpaka_" + api + ".so";

        void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            char const* error = dlerror();
            if (!current.errors.empty()) current.errors += '\n';
            current.errors += "Failed to load Alpaka backend library '" + path + "': "
                + (error ? error : "unknown error");
            continue;
        }

        auto count = reinterpret_cast<CountFn>(dlsym(handle, "lev_alpaka_backend_count"));
        auto name = reinterpret_cast<NameFn>(dlsym(handle, "lev_alpaka_backend_name"));
        auto available = reinterpret_cast<AvailableFn>(dlsym(handle, "lev_alpaka_backend_available"));
        auto compute = reinterpret_cast<ComputeFn>(dlsym(handle, "lev_alpaka_compute"));
        if (!count || !name || !available || !compute) {
            if (!current.errors.empty()) current.errors += '\n';
            current.errors += "Missing Alpaka backend symbol in '" + path + "'";
            dlclose(handle);
            continue;
        }

        for (int i = 0; i < count(); ++i) {
            char const* backend = name(i);
            if (backend) current.entries.push_back({backend, i, available, compute});
        }
    }
}

void ensureLoaded() noexcept {
    try {
        std::call_once(state().once, loadLibraries);
    } catch (...) {
        auto& errors = state().errors;
        if (!errors.empty()) errors += '\n';
        errors += "Failed to initialize Alpaka backend libraries";
    }
}

int findBackendIndex(std::string_view name) noexcept {
    auto const& entries = state().entries;
    for (std::size_t i = 0; i < entries.size(); ++i)
        if (entries[i].name == name) return static_cast<int>(i);
    return -1;
}

int resolveSelectedIndex() noexcept {
    ensureLoaded();
    auto& current = state();
    int selected = current.selected.load(std::memory_order_acquire);
    if (selected >= 0) return selected;

    char const* env = std::getenv("LEV_ALPAKA_BACKEND");
    int resolved = -1;
    if (env && *env) {
        resolved = findBackendIndex(env);
        if (resolved < 0) return -1;
    } else {
        if (current.entries.empty()) return -1;
        resolved = 0;
    }

    int expected = -1;
    if (current.selected.compare_exchange_strong(
            expected,
            resolved,
            std::memory_order_acq_rel,
            std::memory_order_acquire))
        return resolved;
    return expected;
}
} // namespace

namespace lev {
void initialize(char const* program) {
    if (program && *program) state().program = program;
    ensureLoaded();
}

std::string const& loadError() noexcept {
    ensureLoaded();
    return state().errors;
}

std::vector<std::string> const& backendNames() {
    ensureLoaded();
    static auto const names = [] {
        std::vector<std::string> result;
        for (auto const& entry : state().entries) result.push_back(entry.name);
        return result;
    }();
    return names;
}

bool selectBackend(std::string_view name) noexcept {
    ensureLoaded();
    int const index = findBackendIndex(name);
    if (index < 0) return false;
    state().selected.store(index, std::memory_order_release);
    return true;
}

std::string_view selectedBackend() noexcept {
    int const index = resolveSelectedIndex();
    if (index < 0) return {};
    return state().entries[static_cast<std::size_t>(index)].name;
}

bool backendAvailable(std::string_view name) noexcept {
    ensureLoaded();
    int const index = findBackendIndex(name);
    if (index < 0) return false;
    auto const& entry = state().entries[static_cast<std::size_t>(index)];
    return entry.available(entry.local) != 0;
}
} // namespace lev

extern "C" distances_result_t* distances(char** words, int count) noexcept {
    int const index = resolveSelectedIndex();
    if (index < 0) return nullptr;
    auto const& entry = state().entries[static_cast<std::size_t>(index)];
    return entry.compute(entry.local, words, count);
}
