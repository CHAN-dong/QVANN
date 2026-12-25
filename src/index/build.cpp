#include "common/precision.h"
#include "index/graph.h"
#include "index/quantizer.h"

namespace qvann {
Quantizer::Quantizer(const Graph& h)
    : dim(h.dimension()), lo(dim, INFINITY), hi(dim, -INFINITY), high(h.size() * size_t(dim / 2)),
      low(h.size() * size_t(dim / 4)) {
    require(dim % 4 == 0, "dimension must be divisible by four");
    precision::check_environment();
    for (size_t id = 0; id < h.size(); ++id) {
        for (int j = 0; j < dim; ++j) {
            if (!std::isfinite(h.vector(id)[j])) {
                throw std::domain_error("nonfinite coordinate");
            }
            lo[j] = std::min(lo[j], h.vector(id)[j]);
            hi[j] = std::max(hi[j], h.vector(id)[j]);
        }
    }
    std::vector<std::array<float, 65>> grid(dim);
    for (int j = 0; j < dim; ++j) {
        grid[j] = precision::cuts(lo[j], hi[j]);
    }
    for (size_t id = 0; id < h.size(); ++id) {
        for (int j = 0; j < dim; ++j) {
            int code = precision::encode(h.vector(id)[j], grid[j]);
            high[id * (dim / 2) + j / 2] |= uint8_t((code >> 2) << ((j % 2) * 4));
            low[id * (dim / 4) + j / 4] |= uint8_t((code & 3) << ((j % 4) * 2));
        }
    }
}
} // namespace qvann
