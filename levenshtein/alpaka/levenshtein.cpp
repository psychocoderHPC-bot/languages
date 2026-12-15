// Wagner-Fischer for the bddicken/languages C driver, alpaka 3.0.
#include "backend.hpp"

#include <alpaka/alpaka.hpp>
#include <alpaka/onAcc/SimdAlgo.hpp>
#include <alpaka/SimdWhereExpr.hpp>
#include <algorithm>
#include <bit>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <limits>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <type_traits>
#include <vector>

namespace {
using namespace alpaka;
using Index = std::size_t;
constexpr auto usedApi = api::ALPAKA_USE_API{};
constexpr auto deviceSpecs = alpaka::meta::filter(
    [](auto const& spec) constexpr
    { return std::is_same_v<ALPAKA_TYPEOF(getApi(spec)), ALPAKA_TYPEOF(usedApi)>; },
    onHost::enabledDeviceSpecs);
constexpr auto backends = onHost::allBackends(deviceSpecs, exec::enabledExecutors);
struct Pair { std::string_view x, y; Index dest; };
constexpr unsigned maxColumns = 1024;

// Only input/output storage is reused. Each distance call owns both DP rows.
template<class Allocate>
auto& bufferFor(Index n, Allocate allocate) {
    static thread_local auto buffer = allocate(n);
    if (buffer.getExtents().x() < n) buffer = allocate(n);
    return buffer;
}

template<std::size_t BackendIndex, class Cell>
struct Engine {
    static constexpr auto backend = std::get<BackendIndex>(backends);
    static constexpr auto executor = getExecutor(backend);
    static constexpr unsigned lanes = std::bit_floor(unsigned(getArchSimdWidth<Cell>(backend)));

    // A view of one string per lane, with consecutive lanes at each character.
    struct Strings {
        Cell const* chars;
        Cell const* lengths;
        unsigned extent;

        template<class V>
        ALPAKA_FN_ACC V at(unsigned i) const {
            V v;
            v.copyFrom(chars + Index(i) * lanes, AutoAligned{});
            return v;
        }
    };

    // One shared recurrence. This constant controls both padding and column expansion.
    static constexpr unsigned tile = getApi(backend) == api::host ? 1u : 2u;

    template<unsigned N, class F>
    ALPAKA_FN_INLINE ALPAKA_FN_ACC static void unroll(F f) {
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            (f(std::integral_constant<unsigned,I>{}), ...);
        }(std::make_index_sequence<N>{});
    }

    template<class V>
    ALPAKA_FN_INLINE ALPAKA_FN_ACC static V step(V left, V above, V diagonal, V x, V y) {
        V cost = V::fill(1);
        where(x == y, cost) = Cell(0);
        return (left.min(above) + V::fill(1)).min(diagonal + cost);
    }

    template<class V>
    ALPAKA_FN_INLINE ALPAKA_FN_ACC static unsigned nextEnd(Strings rows, unsigned i) {
        unsigned end = rows.extent;
        for (unsigned l = 0; l < V::width(); ++l)
            if (rows.lengths[l] > i && rows.lengths[l] < end)
                end = rows.lengths[l];
        return end;
    }

    template<unsigned K, class V>
    ALPAKA_FN_INLINE ALPAKA_FN_ACC static void advance(
        Strings columns, V const* prev, V* curr, unsigned base, V& diagonal,
        V& l0, V& l1, V& l2, V& l3, V y0, V y1, V y2, V y3) {
        unsigned const j = base + K;
        V const x = columns.template at<V>(j);
        V const above = prev[j+1];
        V const d0 = step(l0,above,diagonal,x,y0);
        V const d1 = step(l1,d0,l0,x,y1);
        V const d2 = step(l2,d1,l1,x,y2);
        l3 = step(l3,d2,l2,x,y3);
        curr[j+1] = l3;
        diagonal = above;
        l0 = d0;
        l1 = d1;
        l2 = d2;
        if constexpr (K+1 < tile)
            advance<K+1>(columns,prev,curr,base,diagonal,l0,l1,l2,l3,y0,y1,y2,y3);
    }

    // Two full rows in workspace storage. Only the tile's live values
    // are register candidates. The tile count depends on the input.
    template<class V>
    ALPAKA_FN_INLINE ALPAKA_FN_ACC static V tiledDistance(Strings columns, Strings rows, V* storage) {
        Index const pitch = Index(columns.extent)+1;
        V* prev = storage;
        V* curr = storage + pitch;
        V result = V::fill(0);
        for (unsigned j = 0; j <= columns.extent; ++j) prev[j] = V::fill(j);
        unsigned i = 0;
        while (i < rows.extent) {
            unsigned const end = nextEnd<V>(rows,i);
            for (; i+4 <= end; i+=4) {
                V const y0 = rows.template at<V>(i), y1 = rows.template at<V>(i+1);
                V const y2 = rows.template at<V>(i+2), y3 = rows.template at<V>(i+3);
                V l0 = V::fill(i+1), l1 = V::fill(i+2);
                V l2 = V::fill(i+3), l3 = V::fill(i+4);
                V diagonal = prev[0];
                curr[0] = l3;
                for (unsigned base = 0; base < columns.extent; base += tile) {
                    advance<0>(columns,prev,curr,base,diagonal,l0,l1,l2,l3,y0,y1,y2,y3);
                }
                auto* tmp = prev;
                prev = curr;
                curr = tmp;
            }
            for (; i < end; ++i) {
                V const y = rows.template at<V>(i);
                curr[0] = V::fill(i+1);
                for (unsigned base = 0; base < columns.extent; base += tile) {
                    unroll<tile>([&](auto k) {
                        unsigned const j = base + decltype(k)::value;
                        curr[j+1] = step(curr[j],prev[j+1],prev[j],columns.template at<V>(j),y);
                    });
                }
                auto* tmp = prev;
                prev = curr;
                curr = tmp;
            }
            for (unsigned l = 0; l < V::width(); ++l)
                if (rows.lengths[l] == end)
                    result[l] = prev[columns.lengths[l]][l];
        }
        return result;
    }

    struct Job {
        Index offset;
        unsigned m, n;
        Cell cols[lanes], rows[lanes];
    };

    struct Compare {
        ALPAKA_FN_ACC void operator()(onAcc::concepts::Acc auto const& acc, auto output,
                                      Job const* jobs, Cell const* chars, Cell* workspace,
                                      Index maxPitch, Index count, Index padded) const {
            auto grid = onAcc::SimdAlgo{onAcc::worker::threadsInGrid};
            grid.template concurrent<lanes * sizeof(Cell)>(acc, Vec{padded}, [&](auto const&, auto out) {
                Index const i = out.getIdx().x();
                if (i / lanes >= count) return;
                auto const& job = jobs[i / lanes];
                unsigned const l = i % lanes;
                using V = Simd<Cell, decltype(out)::width()>;
                constexpr unsigned width = decltype(out)::width();
                V* storage = reinterpret_cast<V*>(
                    workspace + (i / width) * 2 * maxPitch * width);
                Strings x{chars + job.offset + l, job.cols + l, job.m};
                Strings y{x.chars + Index(job.m) * lanes, job.rows + l, job.n};
                out = tiledDistance<V>(x,y,storage);
            }, output);
        }
    };

    static void run(std::vector<Pair>& pairs, long* result) {
        if (pairs.empty()) return;
        // Group similar rectangles, with expensive work first.
        auto key = [](Pair const& p) {
            return std::tuple{std::bit_width(p.x.size()), p.y.size(), p.x.size()};
        };
        std::sort(pairs.begin(),pairs.end(),[&](auto const& a,auto const& b){return key(a)>key(b);});
        Index const count = (pairs.size()+lanes-1)/lanes;
        std::vector<Job> jobs(count);
        Index size = 0;
        for (Index i = 0; i < count; ++i) {
            auto& job = jobs[i];
            job.offset = size;
            for (unsigned l = 0; l < lanes && i*lanes+l < pairs.size(); ++l) {
                auto const& p = pairs[i*lanes+l];
                job.cols[l] = Cell(p.x.size());
                job.rows[l] = Cell(p.y.size());
                job.m = std::max(job.m,unsigned(job.cols[l]));
                job.n = std::max(job.n,unsigned(job.rows[l]));
            }
            // Pad the column axis only. Every tile is safe to load in full.
            job.m = ((job.m + tile - 1) / tile) * tile;
            size += std::max(Index{1}, Index(job.m) + job.n)*lanes;
        }
        static thread_local auto device = onHost::makeDeviceSelector(onHost::DeviceSpec{backend}).makeDevice(0);
        static thread_local auto queue = device.makeQueue(queueKind::blocking);
        auto& chars = bufferFor(size, [](Index len) { return onHost::allocMapped<Cell>(device,len); });

        for (Index i = 0; i < pairs.size(); ++i) {
            auto const& p = pairs[i];
            auto const& job = jobs[i/lanes];
            auto* ptr = chars.data()+job.offset+i%lanes;
            Index j = 0;
            for (; j < p.x.size(); ++j) ptr[j*lanes] = static_cast<unsigned char>(p.x[j]);
            for (; j < job.m; ++j) ptr[j*lanes] = 0;
            for (j = 0; j < p.y.size(); ++j) ptr[(job.m+j)*lanes] = static_cast<unsigned char>(p.y[j]);
            for (; j < job.n; ++j) ptr[(job.m+j)*lanes] = 0;
        }

        for (Index i = pairs.size(); i < count*lanes; ++i)
            for (Index j = jobs.back().offset + i%lanes; j < size; j += lanes)
                chars.data()[j] = 0;

        // Spread the largest packs across contiguous ranges on every backend.
        auto& meta = bufferFor(count, [](Index len) { return onHost::allocMapped<Job>(device,len); });
        std::vector<Index> order(count);
        Index dest = 0;
        for (Index k = 0; k < std::bit_ceil(count); ++k) {
            Index src = 0;
            for (Index bit = 1; bit < count; bit <<= 1)
                src = 2*src + ((k & bit) != 0);
            if (src < count) {
                order[src] = dest;
                meta.data()[dest++] = jobs[src];
            }
        }

        Index maxColumnLength = 0;
        for (auto const& p : pairs) maxColumnLength = std::max(maxColumnLength, p.x.size());
        maxColumnLength = ((maxColumnLength + tile - 1) / tile) * tile;
        Index const maxPitch = maxColumnLength + 1;

        Index const frameWidth = std::max(Index{1},Index(device.getDeviceProperties().warpSize));
        Index const frames = (count+frameWidth-1)/frameWidth;
        auto const spec = onHost::FrameSpec{Vec{frames},Vec{frameWidth},executor};
        Index const padded = frames*frameWidth*lanes;
        auto& scores = bufferFor(padded, [](Index len) { return onHost::allocMapped<Cell>(device,len); });
        auto& data = bufferFor(size, [](Index len) { return onHost::alloc<Cell>(device,len); });
        auto& workspace = bufferFor((padded + lanes) * 2 * maxPitch,
            [](Index len) { return onHost::alloc<Cell>(device,len); });
        onHost::memcpy(queue,data,chars,size);
        queue.enqueue(spec,KernelBundle{
            Compare{},scores,meta.data(),data.data(),workspace.data(),maxPitch,count,padded});
        onHost::wait(queue);
        for (Index i = 0; i < pairs.size(); ++i) {
            Cell score = scores.data()[order[i/lanes]*lanes + i%lanes];
            if (score == std::numeric_limits<Cell>::max()) throw std::bad_alloc{};
            result[pairs[i].dest] = score;
        }
    }
};

template<std::size_t BackendIndex>
void compute(char** input, Index n, long* result) {
    std::vector<std::string_view> words(input,input+n);
    std::vector<Pair> compact, wide;
    compact.reserve(n*(n-1)/2);
    Index pos = 0;
    for (Index i = 0; i < n; ++i)
        for (Index j = i+1; j < n; ++j, ++pos) {
            auto x = words[i], y = words[j];
            if (x.size() > y.size()) std::swap(x,y);
            if (y.size() > INT_MAX) throw std::length_error("word too long");
            auto& batch = x.size() <= maxColumns && y.size() < UINT16_MAX ? compact : wide;
            batch.push_back({x,y,pos});
        }
    Engine<BackendIndex, std::uint16_t>::run(compact,result);
    Engine<BackendIndex, std::uint32_t>::run(wide,result);
}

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

std::string lowerFirst(std::string value) {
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

template<std::size_t BackendIndex>
BackendEntry makeEntry() {
    return {backendName<BackendIndex>(), &compute<BackendIndex>, &availableFor<BackendIndex>};
}

template<std::size_t... BackendIndex>
std::vector<BackendEntry> makeRegistry(std::index_sequence<BackendIndex...>) {
    return {makeEntry<BackendIndex>()...};
}

std::vector<BackendEntry> const& registry() {
    static auto const entries = makeRegistry(
        std::make_index_sequence<std::tuple_size_v<std::remove_cvref_t<decltype(backends)>>>{});
    return entries;
}

} // namespace

extern "C" int lev_alpaka_backend_count() noexcept {
    return static_cast<int>(registry().size());
}

extern "C" char const* lev_alpaka_backend_name(int index) noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= registry().size()) return nullptr;
    return registry()[static_cast<std::size_t>(index)].name.c_str();
}

extern "C" int lev_alpaka_backend_available(int index) noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= registry().size()) return 0;
    return registry()[static_cast<std::size_t>(index)].available() ? 1 : 0;
}

extern "C" distances_result_t* lev_alpaka_compute(int index, char** words, int count) noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= registry().size()) return nullptr;
    if (count < 0 || (count && !words)) return nullptr;
    Index const pairs = Index(count)*Index(count-1)/2;
    if (pairs > INT_MAX || pairs > SIZE_MAX/sizeof(long)) return nullptr;
    auto* r = static_cast<distances_result_t*>(std::malloc(sizeof(distances_result_t)));
    if (!r) return nullptr;
    *r = {static_cast<long*>(std::malloc(pairs*sizeof(long))),int(pairs)};
    if (!pairs) return r;
    if (r->distances) {
        try {
            registry()[static_cast<std::size_t>(index)].compute(words,Index(count),r->distances);
            return r;
        } catch (...) { std::free(r->distances); }
    }
    std::free(r);
    return nullptr;
}
