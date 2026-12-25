#include "optimize/refinement/bounds.h"

namespace qvann {
double lower_bound(const Quantizer& quantizer, const float* q, const uint8_t* s, const uint8_t* d) {
    const int dim = quantizer.dim;
    const auto& lo = quantizer.lo;
    const auto& hi = quantizer.hi;
    int bins = d ? 64 : 16;
    double total = 0;
    for (int j = 0; j < dim; ++j) {
        int code = (s[j / 2] >> ((j % 2) * 4)) & 15;
        if (d) {
            code = (code << 2) | ((d[j / 4] >> ((j % 4) * 2)) & 3);
        }
        const int step = 64 / bins;
        auto a = precision::edge(lo[j], hi[j], step * code);
        auto b = precision::edge(lo[j], hi[j], step * (code + 1));
        total = precision::down(total + precision::lower_term(q[j], a.lo, b.hi));
    }
    return total;
}
} // namespace qvann
