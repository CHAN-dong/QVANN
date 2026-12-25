// R2-W1: independent integer checks, run separately from performance measurements.
#include "index/graph.h"
#include "query/proof.h"
#include "query/search.h"
#include "query/topk.h"
#include "utils/config.h"
#include "utils/hash.h"
#include "utils/io.h"
#include "verify/result.h"
#include <boost/multiprecision/cpp_int.hpp>
#include <omp.h>
#include <unordered_map>
#include <unordered_set>

// Independent oracle. No production arithmetic, comparator or route() for
// reference values. FP32 coordinates in units 2^-155, distances 2^-310. Even
// 2^31 terms need <604 bits.
namespace {
using namespace qvann;
using Z = boost::multiprecision::checked_int1024_t;

inline Z fixed(float x) {
    if (x == 0) {
        return 0;
    }
    int e;
    auto m = int32_t(std::ldexp(std::frexp(x, &e), 24));
    while (e + 131 < 0) {
        require(m % 2 == 0, "inexact oracle scaling");
        m /= 2;
        e++;
    }
    Z v = std::abs(m);
    v <<= (e + 131);
    return m < 0 ? -v : v;
}

// Compare nonnegative binary64 against an exact squared distance without
// conversion to FP.
inline int cmp(double x, const Z& y) {
    if (std::isinf(x)) {
        return 1;
    }
    if (!(x >= 0)) {
        throw std::domain_error("negative or NaN");
    }
    if (x == 0) {
        return y == 0 ? 0 : -1;
    }
    int e;
    Z mant = uint64_t(std::ldexp(std::frexp(x, &e), 53));
    int shift = e + 257;
    if (shift < 0) {
        return y == 0 ? 1 : mant.compare(y << (-shift));
    }
    return (mant << shift).compare(y);
}

struct Errors {
    uint64_t contain = 0, lower = 0, interval = 0, unsafe = 0, trace = 0, rank = 0, threshold = 0;
};

struct Exact {
    Z raw = 0, mid = 0, lb4 = 0, lb6 = 0;
};

struct Grid {
    std::vector<Z> low, step, query;

    Grid(const Lookup& s, const float* q) {
        for (int j = 0; j < s.dim; j++) {
            low.push_back(fixed(s.lo[j]));
            step.push_back((fixed(s.hi[j]) - low.back()) / 64);
            query.push_back(fixed(q[j]));
        }
    }

    Exact check(const Lookup& s, const float* x, Id id, Errors& bad) const {
        Exact res;
        auto a = s.sq(id);
        auto b = s.delta(id);
        for (int j = 0; j < s.dim; ++j) {
            unsigned c4 = (a[j / 2] / (j % 2 ? 16 : 1)) % 16;
            unsigned c6 = 4 * c4 + (b[j / 4] / (1u << (2 * (j % 4)))) % 4;
            Z v = fixed(x[j]), delta = query[j] - v;
            res.raw += delta * delta;
            Z l = low[j] + step[j] * (4 * c4), u = l + 4 * step[j];
            Z dif = query[j] - (l + 2 * step[j]);
            res.mid += dif * dif;
            if (v < l || v > u) {
                ++bad.contain;
            }
            if (query[j] < l || query[j] > u) {
                Z gap = query[j] < l ? l - query[j] : query[j] - u;
                res.lb4 += gap * gap;
            }
            l = low[j] + step[j] * c6;
            u = l + step[j];
            if (v < l || v > u || (v == u && step[j] != 0 && c6 != 63)) {
                ++bad.contain;
            }
            if (query[j] < l || query[j] > u) {
                Z gap = query[j] < l ? l - query[j] : query[j] - u;
                res.lb6 += gap * gap;
            }
        }
        return res;
    }
};

using Item = std::pair<Z, Id>;
using Dist = std::unordered_map<Id, Z>;

// Replay NSW with a separate integer heap. Only the trusted graph
// and integer scores are read. Any missing candidate is a mismatch.
bool path(const Graph& g, const Digest& a, const Dist& scores, int E, const Trace& t) {
    std::unordered_set<Id> seen, expanded;
    std::vector<Key> steps;
    Id cur = a.entry;
    seen.insert(cur);
    auto key = [&](Id v) { return Item(scores.at(v), v); };
    auto visit = [&](Id id, Id level) {
        if (!expanded.count(id) && int(expanded.size()) >= E) {
            return std::vector<int>{};
        }
        expanded.insert(id);
        steps.emplace_back(id, level);
        return g.neighbors(id, level);
    };
    require(a.maxlevel == 0, "audit expects NSW");
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> heap;
    for (Id id : seen) {
        heap.push(key(id));
    }
    while (int(expanded.size()) < E && !heap.empty()) {
        auto v = heap.top().second;
        heap.pop();
        for (int nb : visit(v, 0)) {
            if (seen.insert(nb).second) {
                heap.push(key(nb));
            }
        }
    }
    return steps == t.sequence && seen.size() == scores.size() &&
           expanded.size() == t.expanded.size();
}

std::string one(const Graph& g, const Lookup& s, const Index& index, const float* q, int E,
                int qi) {
    auto& a = index.anchor;
    Lookup client(s, true);
    precision::Stats cs{}, qu{};
    precision::counters = &cs;
    auto t = search(g, s, q, E, a.entry, a.maxlevel);
    auto ans = topk(g, q, t.disclosed, 10);
    auto vo = make_proof(g, s, index, t, ans.answer, ans.threshold, q, 10, E);
    precision::counters = &qu;
    require(client.metadata_hash() == a.quantization, "quantization mismatch");
    auto evidence = authenticate(vo.wire, a, q, 10, E);
    auto rt = replay(evidence, a, client, q, E);
    certify(evidence, rt, client, q, 10);
    precision::counters = nullptr;
    Errors bad;
    Grid grid(s, q);
    Dist scores;
    std::vector<Item> rank;
    std::vector<Exact> results(t.disclosed.size());
    uint64_t violations = 0;
#pragma omp parallel for reduction(+ : violations) schedule(static)
    for (int i = 0; i < int(t.disclosed.size()); ++i) {
        Id id = t.disclosed[i];
        Errors local{};
        results[i] = grid.check(s, g.vector(id), id, local);
        violations += local.contain;
    }
    bad.contain = violations;
    auto kth = results
                   .at(std::find(t.disclosed.begin(), t.disclosed.end(), ans.answer.back()) -
                       t.disclosed.begin())
                   .raw;
    bad.threshold = cmp(ans.threshold, kth) < 0;
    size_t pos = 0;
    for (Id id : t.disclosed) {
        auto x = g.vector(id);
        auto& r = results[pos++];
        auto b4 = s.lower(q, s.sq(id)), b6 = s.lower(q, s.sq(id), s.delta(id));
        auto interval = s.score(q, s.sq(id), id).range;
        auto raw = precision::raw_key(q, x, s.dim, id).range;
        bad.interval += (cmp(interval.lo, r.mid) > 0 || cmp(interval.hi, r.mid) < 0);
        bad.interval += (cmp(raw.lo, r.raw) > 0 || cmp(raw.hi, r.raw) < 0);
        bad.lower += (cmp(b4, r.lb4) > 0 || r.lb4 > r.raw);
        bad.lower += (cmp(b6, r.lb6) > 0 || r.lb6 > r.raw);
        bad.unsafe += (!evidence.raw.count(id) && r.raw <= kth);
        scores.emplace(id, r.mid);
        rank.emplace_back(r.raw, id);
    }
    try {
        bad.trace = !(path(g, a, scores, E, t) && rt.sequence == t.sequence &&
                      rt.disclosed == t.disclosed && rt.expanded == t.expanded);
    } catch (const std::out_of_range&) {
        bad.trace = 1;
    }
    std::partial_sort(rank.begin(), rank.begin() + 10, rank.end());
    for (int j = 0; j < 10; ++j) {
        if (rank[j].second != ans.answer[j] || rank[j].second != evidence.answer[j]) {
            bad.rank = 1;
        }
    }
    std::ostringstream row;
    row << qi << ',' << E << ',' << t.disclosed.size() << ',' << size_t(s.dim) * t.disclosed.size()
        << ',' << bad.contain << ',' << bad.lower << ',' << bad.interval << ',' << bad.unsafe << ','
        << bad.trace << ',' << bad.rank << ',' << bad.threshold;
    for (auto& stats : {cs, qu}) {
        row << ',' << stats.comparisons << ',' << stats.high << ',' << stats.exact;
    }
    row << ',';
    for (size_t j = 0; j < ans.answer.size(); ++j) {
        row << (j ? " " : "") << ans.answer[j];
    }
    require(!(bad.contain || bad.lower || bad.interval || bad.unsafe || bad.trace || bad.rank ||
              bad.threshold),
            "audit failed: " + row.str());
    return row.str();
}
} // namespace

int main(int argc, char** argv) try {
    using namespace qvann;
    const auto c = args(argc, argv);
    require(c.result_sizes == std::vector<int>{10} && c.budgets.size() == 1,
            "audit requires k=10 and one expansion budget");
    auto queries = read_queries(c);
    auto base = read_fvecs(c.dataset + "/sift_base.fvecs", c.base);
    require(base.rows() == size_t(c.base) && queries.dimension == base.dimension, "input mismatch");
    auto data = data_hash(base);
    std::ofstream(c.output + "/input.json")
        << "{\"base_sha256\":\"" << hex(data) << "\"}\n";
    auto path = c.cache + "/" + hex(data).substr(0, 16) + "_M" + std::to_string(c.M) + "_efc" +
                std::to_string(c.ef_construction) + ".index";
    omp_set_num_threads(c.build_threads);
    auto graph = build_graph(base, c.M, c.ef_construction, path);
    base.values.clear();
    base.values.shrink_to_fit();
    Lookup codec(graph);
    Index index(graph, codec, data);
    std::ofstream file(c.output + "/audit.csv");
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file << "query,E,candidates,coordinates,containment,bounds,interval,"
            "unsafe_exclusion,traversal,ranking,threshold,cs_comparisons,cs_fp64,"
            "cs_integer,qu_comparisons,qu_fp64,qu_integer,answer\n";
    for (int i = 0; i < c.queries; ++i) {
        file << one(graph, codec, index, queries.row(i), c.budgets.front(), c.query_offset + i)
             << std::endl;
    }
    return 0;
} catch (const std::exception& e) {

    std::cerr << e.what() << std::endl;
    return 1;
}
