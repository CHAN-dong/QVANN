#include "index/graph.h"
#include "common.hpp"
#include "optimize/expansion/record.h"
#include "optimize/traversal/routing.h"
namespace o = qvann;
vector<array<float, 65>> grid;
vector<V> adj, pred;
vector<char> live;
int entry, cap;
unique_ptr<o::Lookup> codec;
unordered_map<int, V> old;
unordered_set<int> revchanged;
vector<int> visited;
int tick;

inline float l2(const float* x, int i) {
    return vann::squared_l2(x, vec(i), d);
}

void replace_edges(int u, V v) {
    sort(v.begin(), v.end());
    v.erase(unique(v.begin(), v.end()), v.end());
    require(v.size() <= 4096, "degree bound: rebuild required");
    if (v == adj[u]) {
        return;
    }
    old.try_emplace(u, adj[u]);
    for (int a : adj[u]) {
        if (!binary_search(v.begin(), v.end(), a)) {
            auto& r = pred[a];
            auto it = find(r.begin(), r.end(), u);
            require(it != r.end(), "reverse");
            r.erase(it);
            revchanged.insert(a);
        }
    }
    for (int a : v) {
        if (!binary_search(adj[u].begin(), adj[u].end(), a)) {
            pred[a].push_back(u);
            revchanged.insert(a);
        }
    }
    adj[u] = move(v);
}

void erase_node(int u) {
    V incoming = pred[u], s = adj[u];
    int h = -1;
    for (int v : s) {
        if (h < 0 || o::precision::raw_key(vec(u), vec(v), d, v) <
                         o::precision::raw_key(vec(u), vec(h), d, h)) {
            h = v;
        }
    }
    for (int a : incoming) {
        auto v = adj[a];
        v.erase(find(v.begin(), v.end(), u));
        if (h >= 0 && h != a) {
            v.push_back(h);
        }
        replace_edges(a, move(v));
    }
    replace_edges(u, {});
    live[u] = 0;
    if (h >= 0) {
        auto v = adj[h];
        for (int b : s) {
            if (h != b) {
                v.push_back(b);
            }
        }
        replace_edges(h, move(v));
    }
    if (entry == u) {
        entry = h;
    }
    require(entry >= 0, "no successor at entry");
}

// NSW search. With quantized routing, expand exactly E distinct vertices.
vector<P> search_layer(const float* x, int width, bool coarse) {
    if (coarse) {
        auto trace = o::route(
            *codec, x, width, entry, 0, [](o::Id i) { return codec->sq(i); },
            [](o::Id i, o::Id) { return vector<o::Id>(adj[i].begin(), adj[i].end()); });
        // Match the query protocol's distance ordering for post-update recall.
        vector<o::precision::KeyScore> ranked;
        for (auto i : trace.disclosed) {
            ranked.push_back(o::precision::raw_key(x, vec(i), d, i));
        }
        sort(ranked.begin(), ranked.end());
        vector<P> results;
        for (const auto& key : ranked) {
            results.emplace_back(l2(x, key.id), key.id);
        }
        return results;
    }
    ++tick;
    priority_queue<P, vector<P>, greater<P>> todo;
    priority_queue<P> best;

    auto see = [&](int i) {
        if (visited[i] == tick) {
            return;
        }
        visited[i] = tick;
        P p0(l2(x, i), i);
        if (int(best.size()) < width || p0 < best.top()) {
            todo.push(p0);
            best.push(p0);
            if (int(best.size()) > width) {
                best.pop();
            }
        }
    };
    see(entry);
    while (!todo.empty()) {
        auto e = todo.top();
        todo.pop();
        if ((int(best.size()) == width && e > best.top())) {
            break;
        }
        for (int i : adj[e.second]) {
            see(i);
        }
    }
    vector<P> res;
    while (best.size()) {
        auto a = best.top();
        best.pop();
        res.push_back(a);
    }
    sort(res.begin(), res.end());
    return res;
}

V select_edges(int u, vector<P> pool, int limit) {
    V v;
    for (auto [du, i] : pool) {
        bool ok = true;
        for (int j : v) {
            if (l2(vec(i), j) < du) {
                ok = false;
                break;
            }
        }
        if (ok) {
            v.push_back(i);
        }
        if (int(v.size()) == limit) {
            break;
        }
    }
    return v;
}

void insert_node(int u) {
    auto pool = search_layer(vec(u), efc, false);
    V v = select_edges(u, pool, M);
    live[u] = 1;
    replace_edges(u, v);
    for (int a : v) {
        auto updated = adj[a];
        updated.push_back(u);
        if (int(updated.size()) > 2 * M) {
            vector<P> sorted;
            for (int i : updated) {
                sorted.emplace_back(l2(vec(a), i), i);
            }
            sort(sorted.begin(), sorted.end());
            updated = select_edges(a, sorted, 2 * M);
        }
        replace_edges(a, move(updated));
    }
}

int recall(bool q) {
    int hits = 0;
    for (int i = 0; i < 100; i++) {
        auto r = search_layer(queries.data() + i * d, q ? E : ef, q);
        require(r.size() >= 10, "short search");
        for (int j = 0; j < 10; j++) {
            require(live[r[j].second], "dead answer");
            hits += match(i, r[j].second);
        }
    }
    return hits;
}

void audit_graph() {
    require(live[entry] && count(live.begin(), live.end(), 1) == n + (op == "insert"   ? m
                                                                      : op == "delete" ? -m
                                                                                       : 0),
            "size");
    for (auto& [a, b] : old) {
        require(live[a] || adj[a].empty(), "dead outgoing");
        for (int i : adj[a]) {
            require(live[i] && i != a && count(pred[i].begin(), pred[i].end(), a) == 1, "edge");
        }
    }
    for (int i : revchanged) {
        require(live[i] || pred[i].empty(), "dead incoming");
        for (int j : pred[i]) {
            require(binary_search(adj[j].begin(), adj[j].end(), i), "pred");
        }
    }
    for (int i = 0; i < m; i++) {
        int v = idat(i);
        require(bool(live[v]) == (op != "delete"), "state");
        if (live[v]) {
            require(!memcmp(vec(v), (op == "insert" ? ins : mods).data() + size_t(i) * d, d * 4),
                    "payload");
        }
    }
}

H context;

H leaf(int level, int i) {
    if (i >= cap || !live[i]) {
        return {};
    }
    if (level == 0) {
        return o::expansion_leaf(context, i, 0, vector<uint32_t>(adj[i].begin(), adj[i].end()), d,
                                 [](unsigned j) { return codec->sq(j); });
    }
    if (level == 1) {
        return o::refinement_leaf("record/delta46/v1", i, codec->delta(i), d / 4);
    }
    return o::refinement_leaf("record/raw/v1", i, (const uint8_t*)vec(i), 4 * d);
}

vector<p::Tree> trees;
vector<V> changes(3);

void update(int l) {
    auto& a = trees[l].levels;
    V v = changes[l];
    sort(v.begin(), v.end());
    v.erase(unique(v.begin(), v.end()), v.end());
    changes[l] = v;
    for (int i : v) {
        a[0][i] = leaf(l, i);
    }
    for (size_t j = 1; j < a.size(); j++) {
        int last = -1, k = 0;
        for (int i : v) {
            if (i / 2 != last) {
                last = i / 2;
                v[k++] = last;
                a[j][last] = p::pair_hash(a[j - 1][2 * last], a[j - 1][2 * last + 1]);
            }
        }
        v.resize(k);
    }
}

H published;
atomic<int> version{0};

void qv() {
    V Z;
    auto start = Clock::now();
    for (int i = 0; i < m; i++) {
        int u = idat(i);
        if (op == "delete") {
            erase_node(u);
            continue;
        }
        auto x = (op == "insert" ? ins : mods).data() + size_t(i) * d;
        B hi(d / 2), lo(d / 4);
        for (int j = 0; j < d; j++) {
            require(isfinite(x[j]) && x[j] >= codec->lo[j] && x[j] <= codec->hi[j],
                    "range: rebuild required");
            int k = o::precision::encode(x[j], grid[j]);
            hi[j / 2] |= (k >> 2) << (4 * (j % 2));
            lo[j / 4] |= (k & 3) << (2 * (j % 4));
        }
        if (live[u] && memcmp(codec->sq(u), hi.data(), d / 2)) {
            Z.push_back(u);
            erase_node(u);
        }
        if (!live[u] || memcmp(codec->delta(u), lo.data(), d / 4)) {
            if (op == "insert" || memcmp(codec->delta(u), lo.data(), d / 4)) {
                changes[1].push_back(u);
            }
        }
        storevec(i);
        memcpy(codec->high.data() + size_t(u) * d / 2, hi.data(), d / 2);
        memcpy(codec->low.data() + size_t(u) * d / 4, lo.data(), d / 4);
        if (!live[u]) {
            insert_node(u);
        }
    }
    auto mid = Clock::now();
    for (auto& [u, v] : old) {
        if (v != adj[u]) {
            changes[0].push_back(u);
        }
    }
    for (int v : Z) {
        for (int a : pred[v]) {
            changes[0].push_back(a);
        }
    }
    for (int i = 0; i < m; i++) {
        int u = idat(i);
        if (op != "modify") {
            changes[0].push_back(u);
        }
        if (op == "delete") {
            changes[1].push_back(u);
        }
        changes[2].push_back(u);
    }
    B metadata;
    p::u64(metadata, 1);
    p::u32(metadata, entry);
    append(metadata, codec->sq(entry), d / 2);
    p::digest(metadata, context);
    for (int l = 0; l < 3; l++) {
        update(l);
        p::digest(metadata, trees[l].root());
    }
    // One batch per isolated child. The parent retains version 0 while
    // the child publishes version 1 after all three trees are ready.
    published = p::hash(metadata);
    version.store(1, memory_order_release);
    auto stop = Clock::now();
    audit_graph();
    require(version.load() == 1 && published == p::hash(metadata), "version");
    for (int l = 0; l < 3; l++) {
        auto& a = trees[l].levels;
        for (int i : changes[l]) {
            require(a[0][i] == leaf(l, i), "record");
        }
        for (int k = 0; k < min(128, int(changes[l].size())); k++) {
            int u = changes[l][k * changes[l].size() / min(128, int(changes[l].size()))];
            for (size_t j = 1; j < a.size(); j++, u /= 2) {
                require(a[j][u / 2] == p::pair_hash(a[j - 1][u & ~1], a[j - 1][u | 1]), "path");
            }
        }
    }
    for (int i = 0; i < m; i++) {
        for (int l = 0; l < 3; l++) {
            require(trees[l].levels[0][idat(i)] == leaf(l, idat(i)), "target leaf");
        }
    }
    report(start, mid, stop, recall(true), p::hex(published),
           "Z=" + to_string(Z.size()) + ";ER=" + to_string(changes[0].size()) +
               ";D1=" + to_string(changes[1].size()) + ";D2=" + to_string(changes[2].size()));
}

#include "ann.inc"
