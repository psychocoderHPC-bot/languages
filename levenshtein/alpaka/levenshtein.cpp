// Wagner-Fischer for the bddicken/languages C driver, alpaka 3.0.
#include <alpaka/alpaka.hpp>
#include <alpaka/onAcc/SimdAlgo.hpp>
#include <algorithm>
#include <bit>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <limits>
#include <string_view>
#include <tuple>
#include <vector>

struct distances_result_t { long* distances; int count; };

namespace {
using namespace alpaka;
using Index = std::size_t;
constexpr auto backend = std::get<0>(onHost::allBackends(onHost::enabledDeviceSpecs, exec::enabledExecutors));
constexpr auto executor = getExecutor(backend);
struct Pair { std::string_view x, y; Index dest; };
constexpr unsigned maxColumns = 1024;

// Only input/output storage is reused. Each distance call owns both DP rows.
template<class Allocate>
auto& bufferFor(Index n, Allocate allocate) {
    static thread_local auto buffer = allocate(n);
    if (buffer.getExtents().x() < n) buffer = allocate(n);
    return buffer;
}

template<class Cell>
struct Engine {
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

    // Rows belong to this call. The capacity is a power-of-two bucket of the
    // longest column string. No DP buffers are passed in or cached between calls.
    template<unsigned Capacity, class V>
    ALPAKA_FN_ACC static V distance(Strings columns, Strings rows) {
        V a[Capacity + 1], b[Capacity + 1];
        V* storage = nullptr;
        V* prev = a;
        V* curr = b;
        if constexpr (Capacity == 0) {
            storage = new V[2 * (Index(columns.extent) + 1)];
            if (!storage) return V::fill(std::numeric_limits<Cell>::max());
            prev = storage;
            curr = storage + columns.extent + 1;
        }
        V result = V::fill(0);
        V const one = V::fill(1);
        for (unsigned j = 0; j <= columns.extent; ++j)
            prev[j] = V::fill(j);

        auto step = [&](V left, V above, V diagonal, V x, V y) {
            V cost;
            for (unsigned l = 0; l < V::width(); ++l)
                cost[l] = Cell(x[l] != y[l]);
            return (left.min(above) + one).min(diagonal + cost);
        };

        // Stop at each distinct endpoint. No per-lane tests in the cell loop.
        unsigned i = 0;
        while (i < rows.extent) {
            unsigned end = rows.extent;
            for (unsigned l = 0; l < V::width(); ++l)
                if (rows.lengths[l] > i && rows.lengths[l] < end)
                    end = rows.lengths[l];

            // Fuse four consecutive Wagner-Fischer rows. Only the last needs
            // to be written out. Every intermediate cell feeds the row below.
            for (; i + 4 <= end; i += 4) {
                V const y0 = rows.template at<V>(i), y1 = rows.template at<V>(i+1);
                V const y2 = rows.template at<V>(i+2), y3 = rows.template at<V>(i+3);
                V left0 = V::fill(i+1), left1 = V::fill(i+2);
                V left2 = V::fill(i+3), left3 = V::fill(i+4);
                V diagonal = prev[0];
                curr[0] = left3;
                for (unsigned j = 1; j <= columns.extent; ++j) {
                    V const x = columns.template at<V>(j - 1);
                    V const above = prev[j];
                    V const d0 = step(left0, above, diagonal, x, y0);
                    V const d1 = step(left1, d0, left0, x, y1);
                    V const d2 = step(left2, d1, left1, x, y2);
                    left3 = step(left3, d2, left2, x, y3);
                    curr[j] = left3;
                    diagonal = above;
                    left0 = d0;
                    left1 = d1;
                    left2 = d2;
                }
                auto* tmp = prev;
                prev = curr;
                curr = tmp;
            }
            for (; i < end; ++i) {
                V const y = rows.template at<V>(i);
                curr[0] = V::fill(i+1);
                for (unsigned j = 1; j <= columns.extent; ++j)
                    curr[j] = step(curr[j-1],prev[j],prev[j-1],columns.template at<V>(j-1),y);
                auto* tmp = prev;
                prev = curr;
                curr = tmp;
            }
            for (unsigned l = 0; l < V::width(); ++l)
                if (i == rows.lengths[l])
                    result[l] = prev[columns.lengths[l]][l];
        }
        if constexpr (Capacity == 0) delete[] storage;
        return result;
    }

    struct Job {
        Index offset;
        unsigned m, n;
        Cell cols[lanes], rows[lanes];
    };

    struct Compare {
        ALPAKA_FN_ACC void operator()(onAcc::concepts::Acc auto const& acc, auto output,
                                      Job const* jobs, Cell const* chars, Index count, Index padded) const {
            auto grid = onAcc::SimdAlgo{onAcc::worker::threadsInGrid};
            grid.template concurrent<lanes * sizeof(Cell)>(acc, Vec{padded}, [&](auto const&, auto out) {
                Index const i = out.getIdx().x();
                if (i / lanes >= count) return;
                auto const& job = jobs[i / lanes];
                unsigned const l = i % lanes;
                using V = Simd<Cell, decltype(out)::width()>;
                Strings x{chars + job.offset + l, job.cols + l, job.m};
                Strings y{x.chars + Index(job.m) * lanes, job.rows + l, job.n};
                if constexpr (sizeof(Cell) > 2) out = distance<0,V>(x,y);
                else if (job.m <= 32) out = distance<32,V>(x,y);
                else if (job.m <= 128) out = distance<128,V>(x,y);
                else if (job.m <= 256) out = distance<256,V>(x,y);
                else if (job.m <= 512) out = distance<512,V>(x,y);
                else out = distance<maxColumns,V>(x,y);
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
            size += Index(std::max(1u,job.m + job.n))*lanes;
        }
        static thread_local auto device = onHost::makeDeviceSelector(backend).makeDevice(0);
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

        Index const frameWidth = std::max(Index{1},Index(device.getDeviceProperties().warpSize));
        Index const frames = (count+frameWidth-1)/frameWidth;
        auto const spec = onHost::FrameSpec{Vec{frames},Vec{frameWidth},executor};
        Index const padded = frames*frameWidth*lanes;
        auto& scores = bufferFor(padded, [](Index len) { return onHost::allocMapped<Cell>(device,len); });
        auto& data = bufferFor(size, [](Index len) { return onHost::alloc<Cell>(device,len); });
        onHost::memcpy(queue,data,chars,size);
        queue.enqueue(spec,KernelBundle{Compare{},scores,meta.data(),data.data(),count,padded});
        onHost::wait(queue);
        for (Index i = 0; i < pairs.size(); ++i) {
            Cell score = scores.data()[order[i/lanes]*lanes + i%lanes];
            if (score == std::numeric_limits<Cell>::max()) throw std::bad_alloc{};
            result[pairs[i].dest] = score;
        }
    }
};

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
    Engine<std::uint16_t>::run(compact,result);
    Engine<std::uint32_t>::run(wide,result);
}
} // namespace

extern "C" distances_result_t* distances(char** words, int count) noexcept {
    if (count < 0 || (count && !words)) return nullptr;
    Index const pairs = Index(count)*Index(count-1)/2;
    if (pairs > INT_MAX || pairs > SIZE_MAX/sizeof(long)) return nullptr;
    auto* r = static_cast<distances_result_t*>(std::malloc(sizeof(distances_result_t)));
    if (!r) return nullptr;
    *r = {static_cast<long*>(std::malloc(pairs*sizeof(long))),int(pairs)};
    if (!pairs) return r;
    if (r->distances) {
        try {
            compute(words,count,r->distances);
            return r;
        } catch (...) { std::free(r->distances); }
    }
    std::free(r);
    return nullptr;
}
