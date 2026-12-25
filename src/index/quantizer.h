#pragma once

#include "common/precision.h"

namespace qvann {

struct Graph;

struct Quantizer {
    int dim;
    std::vector<float> lo, hi;
    Bytes high, low;
    Quantizer(const Quantizer& other, bool metadata_only);
    explicit Quantizer(const Graph& graph);
    Hash metadata_hash() const;
    const uint8_t* sq(Id id) const;
    const uint8_t* delta(Id id) const;
    precision::KeyScore score(const float* query, const uint8_t* sq4, Id id) const;
    double lower(const float* query, const uint8_t* sq4, const uint8_t* delta = nullptr) const;
};

} // namespace qvann
