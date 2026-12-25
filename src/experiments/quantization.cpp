// Tables 4 and 5. Use one NSW graph and budget for all precision schedules.
// The client receives only metadata, roots, and the serialized packet.
#include "index/graph.h"
#include "index/merkle.h"
#include "optimize/expansion/ordering.h"
#include "optimize/expansion/record.h"
#include "optimize/traversal/routing.h"
#include "query/topk.h"
#include "utils/config.h"
#include "utils/io.h"
#include "utils/timer.h"
#include <omp.h>

namespace {
using namespace qvann;
using Schedule = std::vector<int>; // 32 denotes original FP32 bytes
using Records = std::map<Id, Bytes>;
using Targets = std::map<Id, Hash>;

struct Profile {
    int dim;
    Schedule bits;
    std::vector<float> lo, hi;

    size_t width(size_t level) const {
        int n = bits[level];
        if (level && n != 32) {
            n -= bits[level - 1];
        }
        return (size_t(dim) * n + 7) / 8;
    }

    void prepare(const float*) const {
        precision::check_environment();
    }

    precision::KeyScore score(const float* q, const Bytes& code, Id id) const {
        if (bits.front() == 32) {
            return precision::raw_key(q, raw.at(id).data(), dim, id);
        }
        precision::Point p{q, nullptr, lo.data(), hi.data(), code.data(), dim, bits.front()};
        return {p.evaluate(true), p, id};
    }

    // Backing storage for full-precision routing on either side.
    std::map<Id, std::vector<float>> raw;

    bool needs(const float* q, const std::vector<Records>& rows, Id id, size_t level,
               double tau) const {
        if (bits[level] == 32) {
            return false;
        }
        double total = 0;
        int n = 1 << bits[level];
        std::vector<const uint8_t*> fields;
        for (size_t l = 0; l <= level; l++) {
            fields.push_back(rows[l].at(id).data());
        }
        for (int j = 0; j < dim; j++) {
            int c = 0, prev = 0;
            for (size_t l = 0; l <= level; l++) {
                int w = bits[l] - prev;
                c = (c << w) | precision::unpack(fields[l], j, w);
                prev = bits[l];
            }
            auto a = precision::boundary(lo[j], hi[j], c, n);
            auto b = precision::boundary(lo[j], hi[j], c + 1, n);
            total = precision::down(total + precision::lower_term(q[j], a.lo, b.hi));
        }
        return total <= tau;
    }
};

void pack(uint8_t* data, int j, int bits, int value) {
    int off = j * bits, shift = off % 8;
    unsigned field = (value & ((1u << bits) - 1)) << shift;
    data[off / 8] |= uint8_t(field);
    if (shift + bits > 8) {
        data[off / 8 + 1] |= uint8_t(field >> 8);
    }
}

struct Anchor {
    Id n, entry;
    Bytes entry_code;
    Hash context;
    std::vector<Hash> roots;
};

template <class Get> Hash expansion(const Anchor& a, Id id, const std::vector<Id>& ns, Get get) {
    Bytes b = domain_bytes("ablation/expansion/v1");
    digest(b, a.context);
    u32(b, id);
    u32(b, ns.size());
    for (auto v : ns) {
        u32(b, v);
        const auto& x = get(v);
        b.insert(b.end(), x.begin(), x.end());
    }
    return hash(b);
}

Hash leaf(size_t l, Id id, const Bytes& b) {
    auto tag = "ablation/refinement/" + std::to_string(l);
    return refinement_leaf(tag.c_str(), id, b.data(), b.size());
}

struct Store {
    Anchor a;
    std::vector<Bytes> fields;
    std::vector<size_t> widths;
    std::vector<MerkleTree> trees;
    std::vector<Id> position;

    Bytes get(size_t l, Id v) const {
        auto p = fields[l].begin() + size_t(v) * widths[l];
        return Bytes(p, p + widths[l]);
    }

    Store(const Graph& g, const Profile& p, const std::vector<int>& order, Hash snapshot) {
        a.n = g.size();
        a.entry = g.index->hnsw.entry_point;
        Bytes context;
        digest(context, snapshot);
        for (size_t l = 0; l < p.bits.size(); l++) {
            u32(context, p.bits[l]);
            widths.push_back(p.width(l));
            fields.emplace_back(p.width(l) * a.n, 0);
        }
        a.context = hash(context);
        position.resize(a.n);
        for (Id v = 0; v < a.n; v++) {
            position[order[v]] = v;
            auto x = g.vector(v);
            std::memcpy(fields.back().data() + v * widths.back(), x, p.dim * 4);
            if (p.bits.size() == 1) {
                continue;
            }
            int finest = p.bits[p.bits.size() - 2];
            for (int j = 0; j < p.dim; j++) {
                int code = precision::bin(x[j], p.lo[j], p.hi[j], finest);
                int previous = 0;
                for (size_t l = 0; l + 1 < p.bits.size(); l++) {
                    pack(fields[l].data() + v * widths[l], j, p.bits[l] - previous,
                         code >> (finest - p.bits[l]));
                    previous = p.bits[l];
                }
            }
        }
        a.entry_code = get(0, a.entry);
        for (size_t l = 0; l < p.bits.size(); l++) {
            std::vector<Hash> leaves(a.n);
            for (Id v = 0; v < a.n; v++) {
                if (l == 0) {
                    leaves[v] =
                        expansion(a, v, neighbors(g, v, 0), [&](Id u) { return get(0, u); });
                } else {
                    leaves[position[v]] = leaf(l, v, get(l, v));
                }
            }
            trees.emplace_back(std::move(leaves));
            a.roots.push_back(trees.back().root());
        }
    }
};

struct Packet {
    Bytes wire;
    size_t candidates = 0, refined = 0, raw = 0;
    std::vector<Id> answer;
};

Packet generate(const Graph& g, const Store& s, Profile& p, const float* q, int E) {
    Packet out;
    p.raw.clear();
    std::vector<Records> fields(p.bits.size());
    auto trace = route(
        p, q, E, s.a.entry, 0,
        [&](Id v) -> const Bytes& {
            if (p.bits.front() == 32) {
                p.raw.emplace(v, std::vector<float>(g.vector(v), g.vector(v) + p.dim));
            }
            return fields[0].emplace(v, s.get(0, v)).first->second;
        },
        [&](Id v, Id) { return neighbors(g, v, 0); });
    auto answer = topk(g, q, trace.disclosed, 10);
    out.answer = answer.answer;
    for (Id v : trace.disclosed) {
        for (size_t l = 1; l < p.bits.size() && p.needs(q, fields, v, l - 1, answer.threshold);
             l++) {
            fields[l].emplace(v, s.get(l, v));
        }
    }
    out.candidates = fields.front().size();
    out.refined = fields.size() > 1 ? fields[1].size() : 0;
    out.raw = fields.back().size();
    auto& b = out.wire;
    write_header(b, q, p.dim, 10, E, out.answer);
    u64(b, 0);
    std::vector<std::set<Id>> targets(fields.size());
    for (size_t l = 0; l < fields.size(); l++) {
        u32(b, fields[l].size());
        for (auto& [id, x] : fields[l]) {
            u32(b, id);
            if (l) {
                u32(b, s.position[id]);
                targets[l].insert(s.position[id]);
            }
            b.insert(b.end(), x.begin(), x.end());
        }
    }
    u32(b, trace.opened.size());
    for (auto [v, level] : trace.opened) {
        targets[0].insert(v);
        auto ns = neighbors(g, v, level);
        u32(b, v);
        u32(b, level);
        u32(b, v);
        u32(b, ns.size());
        for (Id nb : ns) {
            u32(b, nb);
        }
    }
    for (size_t l = 0; l < fields.size(); l++) {
        proof_write(b, s.trees[l], targets[l]);
    }
    return out;
}

void verify_packet(const Bytes& wire, const Anchor& a, Profile& p, const float* q, int E) {
    Reader r{wire};
    auto answer = read_header(r, q, p.dim, 10, E);
    require(r.u64() == 0, "snapshot");
    p.raw.clear();
    std::vector<Records> fields(p.bits.size());
    std::vector<Targets> leaves(fields.size());
    for (size_t l = 0; l < fields.size(); l++) {
        size_t width = p.width(l);
        for (Id n = r.count(width + (l ? 8 : 4)); n; n--) {
            Id v = r.u32(), pos = l ? r.u32() : v;
            require(v < a.n && pos < a.n && (!l || fields[l - 1].count(v)) && !fields[l].count(v),
                    "field");
            r.need(width);
            auto& x = fields[l][v];
            x.assign(wire.begin() + r.p, wire.begin() + r.p + width);
            r.p += width;
            if (l) {
                require(leaves[l].emplace(pos, leaf(l, v, x)).second, "position");
            }
            if (p.bits[l] == 32) {
                auto& raw = p.raw[v];
                raw.resize(p.dim);
                std::memcpy(raw.data(), x.data(), width);
            }
        }
    }
    auto code = [&](Id v) -> const Bytes& { return fields.front().at(v); };
    require(code(a.entry) == a.entry_code, "entry");
    std::map<Id, std::vector<Id>> links;
    for (Id n = r.count(16); n; n--) {
        Id v = r.u32();
        require(v < a.n && r.u32() == 0 && r.u32() == v && !links.count(v), "expansion");
        auto& ns = links[v];
        for (Id k = r.count(4); k; k--) {
            ns.push_back(r.u32());
        }
        leaves[0][v] = expansion(a, v, ns, code);
    }
    for (size_t l = 0; l < fields.size(); l++) {
        require(check_proof(r, a.roots[l], a.n, leaves[l]), "multiproof");
    }
    r.end();
    auto trace = route(p, q, E, a.entry, 0, code, [&](Id v, Id) { return links.at(v); });
    require(trace.disclosed.size() == fields.front().size() && trace.opened.size() == links.size(),
            "trace");
    std::vector<precision::KeyScore> ranked;
    for (auto& [v, x] : p.raw) {
        ranked.push_back(precision::raw_key(q, x.data(), p.dim, v));
    }
    require(ranked.size() >= 10, "missing result");
    std::sort(ranked.begin(), ranked.end());
    for (int i = 0; i < 10; i++) {
        require(answer[i] == ranked[i].id, "ranking");
    }
    double tau = ranked[9].point.evaluate(false).hi;
    for (Id v : trace.disclosed) {
        for (size_t l = 1; l < fields.size(); l++) {
            bool need = p.needs(q, fields, v, l - 1, tau);
            require(need == bool(fields[l].count(v)), "refinement");
            if (!need) {
                break;
            }
        }
    }
}
} // namespace

int main(int argc, char** argv) try {
    using namespace qvann;
    auto c = args(argc, argv);
    require(c.result_sizes == std::vector<int>{10} && c.budgets.size() == 1,
            "requires k10 and fixed E");
    auto base = read_fvecs(c.dataset + "/sift_base.fvecs", c.base);
    auto queries = read_queries(c);
    require(base.rows() == size_t(c.base) && base.dimension == queries.dimension &&
                base.dimension % 4 == 0,
            "shape");
    auto data = data_hash(base);
    std::ofstream(c.output + "/input.json")
        << "{\"base_sha256\":\"" << hex(data) << "\"}\n";
    auto truth = ground_truth(base, queries, 10);
    auto path = c.cache + "/" + hex(data).substr(0, 16) + "_M" + std::to_string(c.M) + "_efc" +
                std::to_string(c.ef_construction) + ".index";
    omp_set_num_threads(c.build_threads);
    auto g = build_graph(base, c.M, c.ef_construction, path);
    omp_set_num_threads(1);
    base.values.clear();
    base.values.shrink_to_fit();
    int components = 0;
    auto order = bfs_order(g, components);
    Profile server;
    {
        Lookup metadata(g);
        server.dim = metadata.dim;
        server.lo = metadata.lo;
        server.hi = metadata.hi;
    }
    std::ofstream f(c.output + "/precision.csv");
    f.exceptions(std::ios::badbit | std::ios::failbit);
    f << "schedule,E,query,repeat,hits,candidates,refined,raw,vo_bytes,verify_ms,verified\n"
      << std::setprecision(12);
    int E = c.budgets.front();
    for (auto bits : std::vector<Schedule>{{32},
                                           {4, 32},
                                           {4, 6, 32},
                                           {4, 8, 32},
                                           {4, 6, 8, 32},
                                           {2, 6, 32},
                                           {8, 32},
                                           {12, 32},
                                           {16, 32}}) {
        server.bits = bits;
        server.raw.clear();
        Profile client = server;
        Store store(g, server, order, data);
        std::string name;
        for (int b : bits) {
            name += b == 32 ? "raw" : "SQ" + std::to_string(b) + "-";
        }
        for (int rep = 0; rep < c.repeats; rep++) {
            for (int qi = 0; qi < c.queries; qi++) {
                auto q = queries.row(qi);
                auto packet = generate(g, store, server, q, E);
                auto start = Clock::now();
                verify_packet(packet.wire, store.a, client, q, E);
                double t = ms(start);
                int hits = 0;
                for (Id id : packet.answer) {
                    hits += std::count(truth[qi].begin(), truth[qi].end(), id);
                }
                f << name << ',' << E << ',' << qi + c.query_offset << ',' << rep << ',' << hits
                  << ',' << packet.candidates << ',' << packet.refined << ',' << packet.raw << ','
                  << packet.wire.size() << ',' << t << ",1\n";
                if (!qi && !rep) {
                    packet.wire.back() ^= 1;
                    bool failed = false;
                    try {
                        verify_packet(packet.wire, store.a, client, q, E);
                    } catch (const std::exception&) {
                        failed = true;
                    }
                    require(failed, "altered packet accepted");
                }
            }
        }
    }
    return 0;
} catch (const std::exception& e) {

    std::cerr << e.what() << std::endl;
    return 1;
}
