#include "common/precision.h"
#include <boost/multiprecision/cpp_int.hpp>

namespace qvann::precision {
using boost::multiprecision::cpp_int;

// Finite binary32 input, in units of 2^-149.
static cpp_int units(float x) {
    uint32_t u;
    std::memcpy(&u, &x, 4);
    unsigned exp = (u >> 23) & 255;
    if (exp == 255) {
        throw std::domain_error("nonfinite coordinate");
    }
    cpp_int v = (u & 0x7fffffu) | (exp ? 0x800000u : 0u);
    if (exp) {
        v <<= exp - 1;
    }
    if (u >> 31) {
        v = -v;
    }
    return v;
}

std::array<float, 65> cuts(float a, float b) {
    std::array<float, 65> t{};
    const cpp_int left = units(a), right = units(b);
    require(left <= right, "invalid extrema");
    for (int i = 0; i <= 64; ++i) {
        cpp_int boundary = left * (64 - i) + right * i;
        float x = float((double(a) * (64 - i) + double(b) * i) * 0x1p-6);
        while (64 * units(x) < boundary) {
            x = std::nextafter(x, INFINITY);
        }
        while (x > a) {
            float prev = std::nextafter(x, -INFINITY);
            if (64 * units(prev) < boundary) {
                break;
            }
            x = prev;
        }
        t[i] = x;
    }
    return t;
}

int encode(float x, const std::array<float, 65>& t) {
    if (!(x >= t.front() && x <= t.back())) {
        throw std::domain_error("coordinate outside grid");
    }
    if (t.front() == t.back()) {
        return 0;
    }
    int c = std::min(63, int((double(x) - t.front()) * 64 / (double(t.back()) - t.front())));
    // t[i] is the first FP32 value >= the exact boundary; this check is exact.
    if (x < t[c] || (c < 63 && x >= t[c + 1])) {
        c = int(std::upper_bound(t.begin() + 1, t.begin() + 64, x) - (t.begin() + 1));
    }
    return c;
}

Range Point::evaluate(bool first) const {
    Range s{};
    for (int j = 0; j < dim; ++j) {
        if (!std::isfinite(query[j]) || (raw && !std::isfinite(raw[j]))) {
            throw std::domain_error("nonfinite coordinate");
        }
        auto x = raw ? Range{raw[j], raw[j]} : edge(lo[j], hi[j], 4 * code4(sq, j) + 2);
        Range term = square_gap(query[j], x);
        add(s, first ? coarse(term) : term);
    }
    return first ? coarse(s) : s;
}

static cpp_int distance(const Point& p) {
    // Both paths use 2^-155 coordinate units, including the exact SQ4 midpoint.
    cpp_int sum = 0;
    for (int j = 0; j < p.dim; ++j) {
        cpp_int gap = 64 * units(p.query[j]);
        if (p.raw) {
            gap -= 64 * units(p.raw[j]);
        } else {
            int i = 4 * code4(p.sq, j) + 2;
            gap -= (64 - i) * units(p.lo[j]) + i * units(p.hi[j]);
        }
        sum += gap * gap;
    }
    return sum;
}

bool KeyScore::operator<(const KeyScore& b) const {
    if (id == b.id) {
        return false;
    }
    if (counters) {
        ++counters->comparisons;
    }
    if (range.hi < b.range.lo) {
        return true;
    }
    if (b.range.hi < range.lo) {
        return false;
    }
    if (counters) {
        ++counters->high;
    }
    const Range x = point.evaluate(false), y = b.point.evaluate(false);
    if (x.hi < y.lo) {
        return true;
    }
    if (y.hi < x.lo) {
        return false;
    }
    if (counters) {
        ++counters->exact;
    }
    const auto a2 = distance(point), b2 = distance(b.point);
    return a2 == b2 ? id < b.id : a2 < b2;
}
} // namespace qvann::precision
