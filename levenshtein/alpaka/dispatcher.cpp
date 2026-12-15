#include "backend.hpp"

#if defined(_WIN32)
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif
#if defined(__APPLE__)
#    include <mach-o/dyld.h>
#endif
#if !defined(_WIN32) && !defined(__APPLE__)
#    include <unistd.h>
#endif

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef LEV_ALPAKA_BUILT_APIS
#    define LEV_ALPAKA_BUILT_APIS ""
#endif

namespace {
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

std::string& loadErrors() {
    static std::string errors;
    return errors;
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

std::string librarySuffix() {
#if defined(_WIN32)
    return ".dll";
#elif defined(__APPLE__)
    return ".dylib";
#else
    return ".so";
#endif
}

void* openLibrary(std::string const& name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(LoadLibraryA(name.c_str()));
#else
    return dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

std::string openError() {
#if defined(_WIN32)
    return "Windows error " + std::to_string(GetLastError());
#else
    char const* error = dlerror();
    return error ? std::string(error) : std::string("unknown error");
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

void addLoadError(std::string message) {
    auto& errors = loadErrors();
    if (!errors.empty()) errors += '\n';
    errors += std::move(message);
}

std::string executableDirectory() {
    std::string path;
#if defined(_WIN32)
    char buffer[32768];
    DWORD const length = GetModuleFileNameA(nullptr, buffer, sizeof(buffer));
    if (length > 0 && length < sizeof(buffer)) path.assign(buffer, length);
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buffer(size, '\0');
        if (_NSGetExecutablePath(buffer.data(), &size) == 0) path = buffer.c_str();
    }
#else
    char buffer[4096];
    ssize_t const length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length > 0) {
        buffer[length] = '\0';
        path = buffer;
    }
#endif
    if (path.empty()) path = programPath();
    std::filesystem::path directory = std::filesystem::path(path).parent_path();
    if (directory.empty()) directory = std::filesystem::current_path();
    return directory.string();
}

std::vector<std::string> builtApis() {
    std::vector<std::string> result;
    std::string_view list = LEV_ALPAKA_BUILT_APIS;
    std::size_t start = 0;
    while (start <= list.size()) {
        auto const separator = list.find(',', start);
        auto const token = list.substr(start, separator == std::string_view::npos
                                                ? std::string_view::npos
                                                : separator - start);
        if (!token.empty()) result.emplace_back(token);
        if (separator == std::string_view::npos) break;
        start = separator + 1;
    }
    return result;
}

void loadLibraries() {
    auto const directory = executableDirectory();
    auto const suffix = librarySuffix();
    for (auto const& api : builtApis()) {
        auto const path = (std::filesystem::path(directory) / ("liblevenshtein_alpaka_" + api + suffix)).string();
        void* handle = openLibrary(path);
        if (!handle) {
            addLoadError("Failed to load Alpaka backend library '" + path + "': " + openError());
            continue;
        }

        ApiLibrary lib{};
        lib.handle = handle;
        lib.count = reinterpret_cast<CountFn>(lookupSymbol(handle, "lev_alpaka_backend_count"));
        lib.name = reinterpret_cast<NameFn>(lookupSymbol(handle, "lev_alpaka_backend_name"));
        lib.available = reinterpret_cast<AvailableFn>(lookupSymbol(handle, "lev_alpaka_backend_available"));
        lib.compute = reinterpret_cast<ComputeFn>(lookupSymbol(handle, "lev_alpaka_compute"));
        if (!lib.count || !lib.name || !lib.available || !lib.compute) {
            addLoadError("Missing Alpaka backend symbol in '" + path + "'");
            closeLibrary(handle);
            continue;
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
}

void ensureLoaded() noexcept {
    try {
        std::call_once(loadFlag(), loadLibraries);
    } catch (...) {
        addLoadError("Failed to initialize Alpaka backend libraries");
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
    int resolved = -1;
    if (env && *env) {
        resolved = findBackendIndex(env);
        if (resolved < 0) return -1;
    } else {
        if (entries().empty()) return -1;
        resolved = 0;
    }

    int expected = -1;
    if (index.compare_exchange_strong(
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
    if (program && *program) programPath() = program;
    ensureLoaded();
}

std::string const& loadError() noexcept {
    ensureLoaded();
    return loadErrors();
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
