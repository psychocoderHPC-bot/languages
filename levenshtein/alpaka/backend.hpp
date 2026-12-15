#pragma once

#include <string>
#include <string_view>
#include <vector>

struct distances_result_t {
    long* distances;
    int count;
};

namespace lev {
void initialize(char const* program);
std::string const& loadError() noexcept;
std::vector<std::string> const& backendNames();
bool selectBackend(std::string_view name) noexcept;
std::string_view selectedBackend() noexcept;
bool backendAvailable(std::string_view name) noexcept;
} // namespace lev

extern "C" {
int lev_alpaka_backend_count() noexcept;
char const* lev_alpaka_backend_name(int index) noexcept;
int lev_alpaka_backend_available(int index) noexcept;
distances_result_t* lev_alpaka_compute(int index, char** words, int count) noexcept;
}
