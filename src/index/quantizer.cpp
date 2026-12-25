#include "index/quantizer.h"
#include "common/codec.h"
#include "utils/hash.h"
#include "optimize/refinement/bounds.h"

namespace qvann {
Hash Quantizer::metadata_hash() const {
    require(dim > 0 && lo.size() == size_t(dim) && hi.size() == size_t(dim),
            "invalid quantization metadata");
    Bytes metadata;
    string(metadata, "uniform/sq4-sq6-fp32/lsb-le/v1");
    u32(metadata, dim);
    for (int j = 0; j < dim; ++j) {
        f32(metadata, lo[j]);
        f32(metadata, hi[j]);
    }
    return hash(metadata);
}

double Quantizer::lower(const float* query, const uint8_t* sq4, const uint8_t* delta) const {
    return lower_bound(*this, query, sq4, delta);
}

Quantizer::Quantizer(const Quantizer& other, bool) : dim(other.dim), lo(other.lo), hi(other.hi) {}

const uint8_t* Quantizer::sq(Id id) const {
    return high.data() + size_t(id) * (dim / 2);
}

const uint8_t* Quantizer::delta(Id id) const {
    return low.data() + size_t(id) * (dim / 4);
}

precision::KeyScore Quantizer::score(const float* q, const uint8_t* s, Id id) const {
    precision::Point p{q, nullptr, lo.data(), hi.data(), s, dim};
    return {p.evaluate(true), p, id};
}
} // namespace qvann
