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

int bin(float x, float a, float b, int bits) {
    require(bits >= 1 && bits <= 16 && x >= a && x <= b, "invalid grid or coordinate");
    if (a == b) {
        return 0;
    }
    int n = 1 << bits;
    int guess = std::min(n - 1, int((double(x) - a) * n / (double(b) - a)));
    auto l = boundary(a, b, guess, n), r = boundary(a, b, guess + 1, n);
    if (x >= l.hi && x < r.lo) {
        return guess;
    }
    cpp_int code = ((units(x) - units(a)) << bits) / (units(b) - units(a));
    return std::min(n - 1, int(code));
}

Range Point::evaluate(bool first) const {
    Range s{};
    for (int j = 0; j < dim; ++j) {
        if (!std::isfinite(query[j]) || (raw && !std::isfinite(raw[j]))) {
            throw std::domain_error("nonfinite coordinate");
        }
        auto x = raw ? Range{raw[j], raw[j]}
                     : boundary(lo[j], hi[j], 2 * unpack(sq, j, bits) + 1, 2 << bits);
        Range term = square_gap(query[j], x);
        add(s, first ? coarse(term) : term);
    }
    return first ? coarse(s) : s;
}

static cpp_int distance(const Point& p) {
    // Keep all routing precisions and raw scores on the same 2^-166 grid.
    constexpr int scale = 1 << 17;
    cpp_int sum = 0;
    for (int j = 0; j < p.dim; ++j) {
        cpp_int gap = scale * units(p.query[j]);
        if (p.raw) {
            gap -= scale * units(p.raw[j]);
        } else {
            int i = (2 * unpack(p.sq, j, p.bits) + 1) << (16 - p.bits);
            gap -= (scale - i) * units(p.lo[j]) + i * units(p.hi[j]);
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
