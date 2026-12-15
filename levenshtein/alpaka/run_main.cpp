#include "backend.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" int levenshtein_c_main(int argc, char* argv[]);

namespace {
void usage(char const* program) {
    std::cerr << "Usage: " << program
              << " [--list | --list-parsable] [--backend api:deviceKind:executor]"
                 " <run_ms> <warmup_ms> <input_file>\n"
              << "The LEV_ALPAKA_BACKEND environment variable is used when --backend is omitted.\n";
}
} // namespace

int main(int argc, char* argv[]) {
    lev::initialize(argv[0]);
    if (!lev::loadError().empty()) {
        std::cerr << lev::loadError() << '\n';
        return 1;
    }
    bool list = false;
    bool listParsable = false;
    bool hasBackend = false;
    std::string requested;
    int firstPositional = argc;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg{argv[i]};
        if (arg == "--list") {
            list = true;
        } else if (arg == "--list-parsable") {
            listParsable = true;
        } else if (arg == "--backend") {
            if (i + 1 >= argc) {
                std::cerr << "--backend requires a value\n";
                return 2;
            }
            requested = argv[++i];
            hasBackend = true;
        } else if (arg.starts_with("--backend=")) {
            requested = std::string(arg.substr(10));
            hasBackend = true;
        } else if (arg == "-h" || arg == "--help") {
            usage(argv[0]);
            return 0;
        } else if (!arg.empty() && arg.front() == '-') {
            std::cerr << "Unknown option: " << arg << "\n";
            usage(argv[0]);
            return 2;
        } else {
            firstPositional = i;
            break;
        }
    }

    if (list || listParsable) {
        auto const& names = lev::backendNames();
        if (names.empty()) {
            std::cerr << "No Alpaka backends available\n";
            return 1;
        }
        if (!listParsable) {
            for (auto const& name : names) std::cout << name << '\n';
            return 0;
        }
        std::vector<std::pair<std::string, std::string>> rows;
        for (auto const& name : names) {
            std::string label = "Alpaka " + name;
            if (name == "host:cpu:cpuSerial")
                label = "Alpaka";
            else if (name == "cuda:nvidiaGpu:gpuCuda")
                label = "Alpaka CUDA";
            rows.emplace_back(std::move(label), name);
        }
        std::sort(rows.begin(), rows.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        for (auto const& [label, name] : rows) std::cout << label << '\t' << name << '\n';
        return 0;
    }

    if (hasBackend && !lev::selectBackend(requested)) {
        std::cerr << "Unknown Alpaka backend '" << requested << "'. Use --list.\n";
        return 2;
    }

    auto const selected = lev::selectedBackend();
    if (selected.empty()) {
        char const* env = std::getenv("LEV_ALPAKA_BACKEND");
        if (env && *env)
            std::cerr << "Unknown Alpaka backend in LEV_ALPAKA_BACKEND: '" << env << "'. Use --list.\n";
        else
            std::cerr << "No Alpaka backend selected. Use --list.\n";
        return 2;
    }
    if (!lev::backendAvailable(selected)) {
        std::cerr << "Alpaka backend '" << selected << "' has no available device.\n";
        return 2;
    }

    std::vector<char*> args;
    args.reserve(static_cast<std::size_t>(argc - firstPositional + 1));
    args.push_back(argv[0]);
    for (int i = firstPositional; i < argc; ++i) args.push_back(argv[i]);
    return levenshtein_c_main(static_cast<int>(args.size()), args.data());
}
