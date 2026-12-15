#include "backend.hpp"

#include <alpaka/alpaka.hpp>

#if defined(_WIN32)
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace alpaka;

using CountFn = int (*)() noexcept;
using NameFn = char const* (*)(int) noexcept;
using AvailableFn = int (*)(int) noexcept;
using ComputeFn = distances_result_t* (*)(int, char**, int) noexcept;

struct ApiLibrary {
    void* handle;
    CountFn count;
    NameFn name;
    AvailableFn available;
    ComputeFn compute;
};

struct Entry {
    std::string name;
    std::string key;
    int local;
    AvailableFn availableFn;
    ComputeFn computeFn;
};

std::vector<ApiLibrary>& libraries() {
    static std::vector<ApiLibrary> libs;
    return libs;
}

std::vector<Entry>& entries() {
    static std::vector<Entry> result;
    return result;
}

std::string& programPath() {
    static std::string path;
    return path;
}

std::once_flag& loadFlag() {
    static std::once_flag flag;
    return flag;
}

std::string toLower(std::string value) {
    for (char& c : value)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return value;
}

std::string foldAscii(std::string_view value) {
    std::string result(value);
    for (char& c : result)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return result;
}

void* openLibrary(std::string const& name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(LoadLibraryA(name.c_str()));
#else
    return dlopen(name.c_str(), RTLD_NOW | RTLD_GLOBAL);
#endif
}

void closeLibrary(void* handle) {
#if defined(_WIN32)
    FreeLibrary(reinterpret_cast<HMODULE>(handle));
#else
    dlclose(handle);
#endif
}

void* lookupSymbol(void* handle, char const* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle), name));
#else
    return dlsym(handle, name);
#endif
}

void loadApi(auto const& api, std::vector<std::string> const& prefixes) {
    auto const apiName = toLower(std::string(onHost::getName(api)));
#if defined(_WIN32)
    std::string const suffix = ".dll";
#elif defined(__APPLE__)
    std::string const suffix = ".dylib";
#else
    std::string const suffix = ".so";
#endif

    void* handle = nullptr;
    for (auto const& prefix : prefixes) {
        auto const libraryName = prefix + "liblevenshtein_alpaka_" + apiName + suffix;
        handle = openLibrary(libraryName);
        if (handle) break;
    }
    if (!handle) return;

    ApiLibrary lib{};
    lib.handle = handle;
    lib.count = reinterpret_cast<CountFn>(lookupSymbol(handle, "lev_alpaka_backend_count"));
    lib.name = reinterpret_cast<NameFn>(lookupSymbol(handle, "lev_alpaka_backend_name"));
    lib.available = reinterpret_cast<AvailableFn>(lookupSymbol(handle, "lev_alpaka_backend_available"));
    lib.compute = reinterpret_cast<ComputeFn>(lookupSymbol(handle, "lev_alpaka_compute"));
    if (!lib.count || !lib.name || !lib.available || !lib.compute) {
        closeLibrary(handle);
        return;
    }

    libraries().push_back(lib);
    int const count = lib.count();
    for (int i = 0; i < count; ++i) {
        char const* name = lib.name(i);
        if (!name) continue;
        Entry entry;
        entry.name = name;
        entry.key = foldAscii(entry.name);
        entry.local = i;
        entry.availableFn = lib.available;
        entry.computeFn = lib.compute;
        entries().push_back(std::move(entry));
    }
}

void loadLibraries() {
    auto const path = std::filesystem::path(programPath());
    auto const binaryPath = path.parent_path().string();
    std::vector<std::string> prefixes{"./", binaryPath.empty() ? "" : binaryPath + "/", ""};
    std::apply(
        [&](auto... api) { (loadApi(api, prefixes), ...); },
        onHost::apis);
}

void ensureLoaded() noexcept {
    try {
        std::call_once(loadFlag(), loadLibraries);
    } catch (...) {
    }
}

std::atomic<int>& selectedIndex() noexcept {
    static std::atomic<int> index{-1};
    return index;
}

int findBackendIndex(std::string_view name) noexcept {
    auto const key = foldAscii(name);
    auto const& list = entries();
    for (std::size_t i = 0; i < list.size(); ++i)
        if (list[i].key == key) return static_cast<int>(i);
    return -1;
}

int resolveSelectedIndex() noexcept {
    ensureLoaded();
    auto& index = selectedIndex();
    int selected = index.load(std::memory_order_acquire);
    if (selected >= 0) return selected;
    char const* env = std::getenv("LEV_ALPAKA_BACKEND");
    if (env && *env) {
        selected = findBackendIndex(env);
        if (selected < 0) return -1;
    } else {
        if (entries().empty()) return -1;
        selected = 0;
    }
    index.store(selected, std::memory_order_release);
    return selected;
}
} // namespace

namespace lev {
void initialize(char const* program) {
    if (program && *program) programPath() = program;
    ensureLoaded();
}

std::vector<std::string> const& backendNames() {
    ensureLoaded();
    static auto const names = [] {
        std::vector<std::string> result;
        for (auto const& entry : entries()) result.push_back(entry.name);
        return result;
    }();
    return names;
}

bool selectBackend(std::string_view name) noexcept {
    ensureLoaded();
    int const index = findBackendIndex(name);
    if (index < 0) return false;
    selectedIndex().store(index, std::memory_order_release);
    return true;
}

std::string_view selectedBackend() noexcept {
    int const index = resolveSelectedIndex();
    if (index < 0) return {};
    return entries()[static_cast<std::size_t>(index)].name;
}

bool backendAvailable(std::string_view name) noexcept {
    ensureLoaded();
    int const index = findBackendIndex(name);
    if (index < 0) return false;
    auto const& entry = entries()[static_cast<std::size_t>(index)];
    try {
        return entry.availableFn(entry.local) != 0;
    } catch (...) {
        return false;
    }
}
} // namespace lev

extern "C" distances_result_t* distances(char** words, int count) noexcept {
    int const index = resolveSelectedIndex();
    if (index < 0) return nullptr;
    auto const& entry = entries()[static_cast<std::size_t>(index)];
    return entry.computeFn(entry.local, words, count);
}
