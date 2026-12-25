#include "optimize/traversal/lookup.h"

namespace qvann {
Lookup::Lookup(const Lookup& other, bool) : Quantizer(other, true) {}

void Lookup::prepare(const float* q) const {
    precision::check_environment();
    if (last_query.size() == size_t(dim) &&
        std::memcmp(last_query.data(), q, size_t(dim) * sizeof(float)) == 0) {
        return;
    }
    for (int j = 0; j < dim; ++j) {
        if (!std::isfinite(q[j])) {
            throw std::domain_error("nonfinite query");
        }
    }
    score4.resize(size_t(dim) * 16);
    lower4.resize(size_t(dim) * 16);
    lower6.resize(size_t(dim) * 64);
    for (int j = 0; j < dim; ++j) {
        for (int code = 0; code < 16; ++code) {
            auto x = precision::edge(lo[j], hi[j], 4 * code + 2);
            score4[size_t(j) * 16 + code] = precision::coarse(precision::square_gap(q[j], x));
        }
        for (int bits : {4, 6}) {
            int bins = 1 << bits;
            auto& table = bits == 4 ? lower4 : lower6;
            for (int code = 0; code < bins; ++code) {
                const int step = 64 / bins;
                auto a = precision::edge(lo[j], hi[j], step * code);
                auto b = precision::edge(lo[j], hi[j], step * (code + 1));
                table[size_t(j) * bins + code] = precision::lower_term(q[j], a.lo, b.hi);
            }
        }
    }
    last_query.assign(q, q + dim);
}

precision::KeyScore Lookup::score(const float* q, const uint8_t* s, Id id) const {
    precision::Range sum{};
    for (int j = 0; j < dim; ++j) {
        precision::add(sum, score4[size_t(j) * 16 + precision::code4(s, j)]);
    }
    return {precision::coarse(sum), {q, nullptr, lo.data(), hi.data(), s, dim}, id};
}

double Lookup::lower(const float*, const uint8_t* s, const uint8_t* d) const {
    double total = 0;
    if (d) {
        for (int j = 0; j < dim; ++j) {
            int code =
                (((s[j / 2] >> ((j % 2) * 4)) & 15) << 2) | ((d[j / 4] >> ((j % 4) * 2)) & 3);
            total = precision::down(total + lower6[size_t(j) * 64 + code]);
        }
    } else {
        for (int j = 0; j < dim; ++j) {
            int code = (s[j / 2] >> ((j % 2) * 4)) & 15;
            total = precision::down(total + lower4[size_t(j) * 16 + code]);
        }
    }
    return total;
}
} // namespace qvann
