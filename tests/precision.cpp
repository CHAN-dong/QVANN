#include "common/precision.h"
#include "index/index.h"
#include "query/proof.h"
#include "query/search.h"
#include "query/topk.h"
#include "tests/fixture.h"
#include "utils/hash.h"
#include "verify/verifier.h"

using namespace qvann;

int main() try {
    using namespace precision;
    check_environment();
    auto t = cuts(-1, 1);
    int adjacent = 0;
    for (int i = 1; i < 64; ++i) {
        float x = float(i) / 32.f - 1.f;
        require(encode(std::nextafter(x, -INFINITY), t) == i - 1, "left neighbor");
        require(encode(x, t) == i, "boundary");
        require(encode(std::nextafter(x, INFINITY), t) == i, "right neighbor");
        adjacent += 3;
    }
    for (int bits : {2, 4, 6, 8, 12, 16}) {
        int n = 1 << bits;
        for (int i : {1, n / 2, n - 1}) {
            float boundary = float(i) / n;
            require(bin(std::nextafter(boundary, 0.f), 0, 1, bits) == i - 1, "bin predecessor");
            require(bin(boundary, 0, 1, bits) == i, "exact bin boundary");
            require(bin(std::nextafter(boundary, 1.f), 0, 1, bits) == i, "bin successor");
        }
        require(bin(1, 0, 1, bits) == n - 1 && bin(0, 0, 0, bits) == 0, "bin extrema");
    }
    const uint8_t sq12[] = {0xbc, 0x3a, 0x12};
    require(unpack(sq12, 0, 12) == 0xabc && unpack(sq12, 1, 12) == 0x123, "SQ12 packing");
    float x = .24999996f;
    require((x + 1.f) == 1.25f && (encode(x, t) >> 3) == 4, "3-bit boundary example");
    require(encode(-1, t) == 0 && encode(1, t) == 63, "endpoints");
    require(encode(-0.f, cuts(0, 0)) == 0, "constant");
    const float tiny = std::numeric_limits<float>::denorm_min(),
                fmax = std::numeric_limits<float>::max();
    require(encode(tiny, cuts(0, 2 * tiny)) == 32, "subnormal");
    require(encode(-tiny, cuts(-fmax, fmax)) == 31, "mixed exponents");
    require(encode(0, cuts(-fmax, fmax)) == 32, "large span");
    require(encode(-tiny, cuts(-tiny, 0)) == 0, "negative subnormal");
    float q[4] = {}, a[4] = {1, 0x1p-13f}, b[4] = {1, 0}, c[4] = {1, 0x1p-30f}, d[4] = {0, -1};
    Stats stats;
    counters = &stats;
    require(raw_key(q, b, 4, 2) < raw_key(q, a, 4, 1), "FP32 near tie");
    require(stats.high == 1 && stats.exact == 0, "expected FP64 disambiguation");
    require(raw_key(q, b, 4, 2) < raw_key(q, c, 4, 1) && stats.exact == 1, "FP64 near tie");
    require(raw_key(q, d, 4, 1) < raw_key(q, b, 4, 2) && stats.exact == 2, "exact distance tie");
    uint8_t sq[2] = {0, 0};
    // Zero-span quantizers are a simple way to test midpoints using exact dyadics.
    Point p{q, nullptr, c, c, sq, 4}, r{q, nullptr, b, b, sq, 4};
    require(KeyScore{r.evaluate(true), r, 2} < KeyScore{p.evaluate(true), p, 1}, "SQ near tie");
    require(stats.exact == 3, "SQ fallback");
    counters = nullptr;
    auto matrix = test::vectors(128, 16);
    std::fill(matrix.values.begin(), matrix.values.begin() + 64, 0.f);
    for (int i = 0; i < 4; i++) {
        matrix.values[i * 16] = 1;
    }
    matrix.values[1] = 0x1p-13f;
    matrix.values[17] = 0x1p-30f;
    auto g = test::graph(matrix);
    float zero[16] = {};
    auto result = topk(g, zero, {0, 1, 2, 3}, 4);
    require(result.answer == std::vector<Id>{2, 3, 1, 0}, "ordered final ranking");
    Lookup l(g), client(l, true);
    Index index(g, l, data_hash(matrix));
    require(index.anchor.maxlevel == 0 && index.anchor.route_count == g.size(), "NSW base layer");
    index.anchor.version = 7;
    auto trace = search(g, l, zero, 128, index.anchor.entry, index.anchor.maxlevel);
    for (Id id = 0; id < 4; id++) {
        require(std::count(trace.disclosed.begin(), trace.disclosed.end(), id),
                "fixture connectivity");
    }
    auto selected = topk(g, zero, trace.disclosed, 4);
    require(selected.answer == result.answer, "synthetic top-4");
    auto packet = make_proof(g, l, index, trace, selected.answer, selected.threshold, zero, 4, 128);
    require(verify(packet.wire, index.anchor, client, zero, 4, 128), "near tie replay");
    Lookup mismatched(l, true);
    mismatched.hi[0] = std::nextafter(mismatched.hi[0], INFINITY);
    require(!verify(packet.wire, index.anchor, mismatched, zero, 4, 128),
            "accepted mismatched quantization metadata");
    auto swapped = selected.answer;
    std::swap(swapped[0], swapped[1]);
    auto wrong = make_proof(g, l, index, trace, swapped, selected.threshold, zero, 4, 128);
    require(!verify(wrong.wire, index.anchor, client, zero, 4, 128), "tie order accepted");
    zero[0] = NAN;
    bool rejected = false;
    try {
        client.prepare(zero);
    } catch (const std::domain_error&) {
        rejected = true;
    }
    require(rejected, "NaN");
    zero[0] = 0;
    std::fesetround(FE_UPWARD);
    bool valid = verify(packet.wire, index.anchor, client, zero, 4, 128);
    std::fesetround(FE_TONEAREST);
    require(!valid, "unexpected rounding mode");
    std::cout << "PASS adjacent/boundary inputs=" << adjacent
              << " SQ3 example=4 exact ordering=2,3,1,0"
              << " direct comparisons=" << stats.comparisons << " high=" << stats.high
              << " integer=" << stats.exact << '\n';
    return 0;
} catch (const std::exception& e) {

    std::cerr << e.what() << '\n';
    return 1;
}
