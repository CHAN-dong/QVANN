#include "index/quantizer.h"
#include "optimize/refinement/bounds.h"

namespace qvann {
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
