#pragma once
#include "common/types.h"
#include <cfenv>
#ifdef __SSE__
#include <xmmintrin.h>
#endif
#ifdef __FAST_MATH__
#error QVANN requires strict floating-point semantics
#endif

namespace qvann::precision {
static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4 &&
              std::numeric_limits<double>::is_iec559 && sizeof(double) == 8);

inline void check_environment() {
    require(std::fegetround() == FE_TONEAREST, "requires round-to-nearest");
#ifdef __SSE__
    require((_mm_getcsr() & ((1u << 15) | (1u << 6))) == 0, "requires gradual underflow");
#endif
}

struct Stats {
    uint64_t comparisons = 0, high = 0, exact = 0;
};

inline thread_local Stats* counters = nullptr;

struct Range {
    double lo, hi;
};

// Successor/predecessor on NONNEGATIVE binary64 results. Zero stays a valid lower bound.
inline double step(double x, bool up) {
    uint64_t u;
    std::memcpy(&u, &x, 8);
    if (up) {
        ++u;
    } else if (u) {
        --u;
    }
    std::memcpy(&x, &u, 8);
    return x;
}

inline double down(double x) {
    return step(x, false);
}

inline double up(double x) {
    return step(x, true);
}

inline int code4(const uint8_t* s, int j) {
    return (s[j / 2] >> ((j % 2) * 4)) & 15;
}

inline int code6(const uint8_t* s, const uint8_t* d, int j) {
    return 4 * code4(s, j) + ((d[j / 4] >> ((j % 4) * 2)) & 3);
}

// e/64 interpolation. Each product of a binary32 value and an integer <=64
// is exact in binary64. Only the addition needs an outward step.
inline Range edge(float a, float b, int e) {
    double t = (double(a) * (64 - e) + double(b) * e) * 0x1p-6;
    return {std::nextafter(t, -INFINITY), std::nextafter(t, INFINITY)};
}

inline double lower_term(double q, double left, double right) {
    double z = q < left ? left - q : (q > right ? q - right : 0);
    z = down(z);
    return down(z * z);
}

inline Range square_gap(double q, Range x) {
    double far = up(std::max(std::abs(q - x.lo), std::abs(q - x.hi)));
    return {lower_term(q, x.lo, x.hi), up(far * far)};
}

// First filter: enclose each term in binary32. Widen in binary64 when summing.
// For extreme values avoid overflowing binary32.
inline Range coarse(Range x) {
    constexpr double maxf = std::numeric_limits<float>::max();
    if (x.hi > maxf) {
        return {0, INFINITY};
    }
    float l = float(x.lo), h = float(x.hi);
    if (l > x.lo) {
        l = std::nextafter(l, 0.f);
    }
    if (h < x.hi) {
        h = std::nextafter(h, INFINITY);
    }
    return {l, h};
}

inline void add(Range& s, Range x) {
    s.lo = down(s.lo + x.lo);
    s.hi = std::isinf(x.hi) || std::isinf(s.hi) ? INFINITY : up(s.hi + x.hi);
}

// lower_bound of each bin in the ordered set of finite FP32 inputs.
std::array<float, 65> cuts(float a, float b);
int encode(float x, const std::array<float, 65>& cuts);

// Contiguous, least-significant-bit-first fields for the precision ablation.
inline int unpack(const uint8_t* data, int j, int bits) {
    int offset = j * bits;
    int shift = offset % 8;
    unsigned value = data[offset / 8];
    if (shift + bits > 8) {
        value |= unsigned(data[offset / 8 + 1]) << 8;
    }
    return (value >> shift) & ((1u << bits) - 1);
}

inline Range boundary(float a, float b, int i, int bins) {
    double t = (double(a) * (bins - i) + double(b) * i) / bins;
    return {std::nextafter(t, -INFINITY), std::nextafter(t, INFINITY)};
}

int bin(float x, float a, float b, int bits);

struct Point {
    const float *query, *raw, *lo, *hi;
    const uint8_t* sq;
    int dim;
    int bits = 4;
    Range evaluate(bool first) const;
};

struct KeyScore {
    Range range;
    Point point;
    Id id;
    bool operator<(const KeyScore& b) const;
};

inline KeyScore raw_key(const float* q, const float* v, int d, Id id) {
    Point p{q, v, nullptr, nullptr, nullptr, d};
    return {p.evaluate(true), p, id};
}
} // namespace qvann::precision
