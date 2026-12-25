#include "common.hpp"
#include <openssl/evp.h>

// Dynamic MR-tree (Yang et al., VLDB Journal 2009). Fanout 16, leaf capacity 64.
// Balanced spatial packing with largest sampled range, then R* updates.
struct Box {
    F lo, hi;

    Box() : lo(d, INFINITY), hi(d, -INFINITY) {}
};

struct Node : Box {
    V ids;
    int parent = -1, h = 0;
    H hash{};
    bool dirty = false, alive = true;
};

vector<Node> tree;
V where;
int rootid, splitCount, reinsertCount;
vector<V> dirty;
set<int> reinserted;
EVP_PKEY* key;

int capacity(int h) {
    return h ? 16 : 64;
}

int minimum(int h) {
    return h ? 6 : 25;
}

int newNode(int h) {
    tree.emplace_back();
    tree.back().h = h;
    return int(tree.size()) - 1;
}

const float* low(int v, int h) {
    return h ? tree[v].lo.data() : vec(v);
}

const float* high(int v, int h) {
    return h ? tree[v].hi.data() : vec(v);
}

void include(Box& b, int v, int h) {
    auto l = low(v, h), r = high(v, h);
    for (int j = 0; j < d; j++) {
        b.lo[j] = min(b.lo[j], l[j]);
        b.hi[j] = max(b.hi[j], r[j]);
    }
}

void mark(int i) {
    auto& a = tree[i];
    if (!a.dirty) {
        a.dirty = true;
        dirty[a.h].push_back(i);
    }
}

void refresh(int i) {
    Node& a = tree[i];
    fill(a.lo.begin(), a.lo.end(), INFINITY);
    fill(a.hi.begin(), a.hi.end(), -INFINITY);
    for (int v : a.ids) {
        include(a, v, a.h);
        if (a.h) {
            tree[v].parent = i;
        } else {
            where[v] = i;
        }
    }
    mark(i);
}

H digestNode(int i) {
    auto& a = tree[i];
    B b;
    b.reserve(8 + a.ids.size() * (a.h ? 32 : 4 + 4 * d));
    p::u32(b, a.h ? 2 : 1);
    p::u32(b, a.ids.size());
    for (int v : a.ids) {
        if (a.h) {
            p::digest(b, tree[v].hash);
        } else {
            p::u32(b, v);
            append(b, vec(v), 4 * d);
        }
    }
    H content = p::hash(b);
    b.clear();
    p::u32(b, 0x4e4f4445);
    append(b, a.lo.data(), d * 4);
    append(b, a.hi.data(), d * 4);
    p::digest(b, content);
    return p::hash(b);
}

H ads(int count) {
    for (auto& a : dirty) {
        for (int i : a) {
            if (tree[i].alive) {
                tree[i].hash = digestNode(i);
                tree[i].dirty = false;
            }
        }
        a.clear();
    }
    B b;
    for (uint32_t x : {0x4d523031u, uint32_t(count), uint32_t(d), 16u, 64u}) {
        p::u32(b, x);
    }
    p::digest(b, tree[rootid].hash);
    return p::hash(b);
}

void pack(V& ids, int l, int r, int groups, int h, V& out) {
    if (groups == 1) {
        int i = newNode(h);
        tree[i].ids.assign(ids.begin() + l, ids.begin() + r);
        refresh(i);
        out.push_back(i);
        return;
    }
    Box b;
    for (int j = 0; j < min(256, r - l); j++) {
        include(b, ids[l + int64_t(j) * (r - l) / min(256, r - l)], h);
    }
    int ax = 0;
    for (int j = 1; j < d; j++) {
        if (b.hi[j] - b.lo[j] > b.hi[ax] - b.lo[ax]) {
            ax = j;
        }
    }
    int a = groups / 2, mid = l + int64_t(a) * (r - l) / groups;
    nth_element(ids.begin() + l, ids.begin() + mid, ids.begin() + r, [&](int u, int v) {
        return P(low(u, h)[ax] + high(u, h)[ax], u) < P(low(v, h)[ax] + high(v, h)[ax], v);
    });
    pack(ids, l, mid, a, h, out);
    pack(ids, mid, r, groups - a, h, out);
}

void init() {
    dirty.resize(32);
    where.resize(n + num(10), -1);
    V ids(n);
    iota(ids.begin(), ids.end(), 0);
    tree.reserve(n / 15 + 1000);
    for (int h = 0;; h++) {
        V up;
        int k = (ids.size() + capacity(h) - 1) / capacity(h);
        pack(ids, 0, ids.size(), k, h, up);
        if (up.size() == 1) {
            rootid = up[0];
            break;
        }
        ids.swap(up);
    }
    ads(n);
    EVP_PKEY_CTX* c = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    require(c && EVP_PKEY_keygen_init(c) == 1 && EVP_PKEY_keygen(c, &key) == 1, "key");
    EVP_PKEY_CTX_free(c);
}

long double volume(const Box& b, const Box* other = nullptr) {
    // Extended exponent range avoids zero products on the high-dimensional data.
    long double v = 1;
    for (int i = 0; i < d; i++) {
        double w =
            other ? min(b.hi[i], other->hi[i]) - max(b.lo[i], other->lo[i]) : b.hi[i] - b.lo[i];
        if (w <= 0) {
            return 0;
        }
        v *= w;
    }
    return v;
}

int choose(int v, int h) {
    int z = rootid;
    while (tree[z].h > h) {
        tuple<long double, long double, long double, int> best{INFINITY, INFINITY, INFINITY, -1};
        for (int id : tree[z].ids) {
            auto& a = tree[id];
            Box b = a;
            include(b, v, h);
            auto s = volume(a), delta = volume(b) - s;
            long double overlap = 0;
            if (tree[z].h == 1 && delta > 0) {
                for (int k : tree[z].ids) {
                    if (k != id) {
                        overlap += volume(b, &tree[k]) - volume(a, &tree[k]);
                    }
                }
            }
            best = min(best, make_tuple(overlap, delta, s, id));
        }
        z = get<3>(best);
    }
    return z;
}

int splitNode(int u) {
    int h = tree[u].h, N = tree[u].ids.size(), mi = minimum(h);
    V ord = tree[u].ids;
    int axis = 0;
    double best = INFINITY;
    // Sum margins over all legal splits, with each ordering.
    vector<double> lengths(N + 1);
    auto order = [&](int j, int side) {
        sort(ord.begin(), ord.end(), [&](int a, int b) {
            auto f = side ? high : low;
            return P(f(a, h)[j], a) < P(f(b, h)[j], b);
        });
    };
    // For a fixed split axis, accumulate side lengths with running extrema.
    for (int j = 0; j < d; j++) {
        double margin = 0;
        for (int side = 0; side < 2; side++) {
            order(j, side);
            for (int dir = 0; dir < 2; dir++) {
                Box b;
                double s = 0;
                for (int k = 0; k < N - mi; k++) {
                    int v = ord[dir ? N - 1 - k : k];
                    auto l = low(v, h), r = high(v, h);
                    if (k == 0) {
                        include(b, v, h);
                        for (int z = 0; z < d; z++) {
                            s += r[z] - l[z];
                        }
                    } else {
#pragma omp simd reduction(+ : s)
                        for (int z = 0; z < d; z++) {
                            s += max(0.f, b.lo[z] - l[z]) + max(0.f, r[z] - b.hi[z]);
                            b.lo[z] = min(b.lo[z], l[z]);
                            b.hi[z] = max(b.hi[z], r[z]);
                        }
                    }
                    if (k + 1 >= mi) {
                        margin += s;
                    }
                }
            }
            if (!h) {
                margin *= 2;
                break;
            }
        }
        if (margin < best) {
            axis = j;
            best = margin;
        }
    }
    pair<long double, long double> cost{INFINITY, INFINITY};
    V sol;
    int cut = 0;
    for (int side = 0; side < 2; side++) {
        order(axis, side);
        for (int k = mi; k <= N - mi; k++) {
            Box a, b;
            for (int j = 0; j < N; j++) {
                include(j < k ? a : b, ord[j], h);
            }
            auto val = make_pair(volume(a, &b), volume(a) + volume(b));
            if (val < cost) {
                cost = val;
                sol = ord;
                cut = k;
            }
        }
    }
    require(cut > 0, "split");
    int z = newNode(h);
    splitCount++;
    tree[u].ids.assign(sol.begin(), sol.begin() + cut);
    tree[z].ids.assign(sol.begin() + cut, sol.end());
    refresh(u);
    refresh(z);
    return z;
}

void insertEntry(int v, int h) {
    int u = choose(v, h);
    tree[u].ids.push_back(v);
    while (u >= 0) {
        refresh(u);
        int par = tree[u].parent, k = tree[u].h;
        if (int(tree[u].ids.size()) > capacity(k)) {
            if (par >= 0 && reinserted.insert(k).second) {
                vector<pair<double, int>> rank;
                for (int w : tree[u].ids) {
                    double sum = 0;
                    for (int j = 0; j < d; j++) {
                        double a = low(w, k)[j] + high(w, k)[j] - tree[u].lo[j] - tree[u].hi[j];
                        sum += a * a;
                    }
                    rank.emplace_back(sum, w);
                }
                sort(rank.begin(), rank.end());
                int keep = rank.size() - int(round(.3 * capacity(k)));
                tree[u].ids.clear();
                for (int i = 0; i < keep; i++) {
                    tree[u].ids.push_back(rank[i].second);
                }
                for (int t = u; t >= 0; t = tree[t].parent) {
                    refresh(t);
                }
                for (int i = keep; i < int(rank.size()); i++) {
                    reinsertCount++;
                    insertEntry(rank[i].second, k);
                }
                return;
            }
            int z = splitNode(u);
            if (par < 0) {
                rootid = newNode(k + 1);
                tree[rootid].ids = {u, z};
                refresh(rootid);
                return;
            }
            tree[par].ids.push_back(z);
        }
        u = par;
    }
}

void removePoint(int id) {
    int u = where[id];
    where[id] = -1;
    vector<pair<int, int>> orphan;
    while (u >= 0) {
        auto& a = tree[u];
        auto ix = find(a.ids.begin(), a.ids.end(), id);
        require(ix != a.ids.end(), "missing");
        a.ids.erase(ix);
        if (a.parent < 0 || int(a.ids.size()) >= minimum(a.h)) {
            for (; u >= 0; u = tree[u].parent) {
                refresh(u);
            }
            break;
        }
        a.alive = false;
        for (int v : a.ids) {
            orphan.emplace_back(a.h, v);
        }
        id = u;
        u = a.parent;
    }
    for (auto it = orphan.rbegin(); it != orphan.rend(); it++) {
        reinserted.clear();
        insertEntry(it->second, it->first);
    }
    while (tree[rootid].h && tree[rootid].ids.size() == 1) {
        tree[rootid].alive = false;
        rootid = tree[rootid].ids.front();
        tree[rootid].parent = -1;
    }
}

// Compute exact squared distances without timing them as maintenance.
// Each post-update traversal searches the live leaf IDs, no ANN filtering.
vector<double> distances, extraI, extraM;

void compute(const F& x, int count, vector<double>& dist) {
    dist.resize(size_t(count) * 100);
    for (int i = 0; i < count; i++) {
        for (int q = 0; q < 100; q++) {
            double z = 0;
#pragma omp simd reduction(+ : z)
            for (int j = 0; j < d; j++) {
                double a = double(x[size_t(i) * d + j]) - queries[q * d + j];
                z += a * a;
            }
            dist[size_t(i) * 100 + q] = z;
        }
    }
}

int check() {
    V order;
    vector<char> seen(where.size());
    for (int u = 0; u < int(tree.size()); u++) {
        if (tree[u].alive) {
            auto& a = tree[u];
            require(!a.dirty && a.ids.size() <= size_t(capacity(a.h)) &&
                        (u == rootid || int(a.ids.size()) >= minimum(a.h)),
                    "occupancy");
            if (a.h) {
                for (int v : a.ids) {
                    require(tree[v].parent == u && tree[v].alive && tree[v].h == a.h - 1, "child");
                }
            } else {
                for (int v : a.ids) {
                    require(where[v] == u && !seen[v], "leaf");
                    seen[v] = 1;
                    order.push_back(v);
                }
            }
        }
    }
    for (int j = 0; j < m; j++) {
        int v = idat(j);
        require(seen[v] == (op != "delete"), "state");
        if (op != "delete") {
            require(!memcmp(vec(v), (op == "insert" ? ins : mods).data() + size_t(j) * d, d * 4),
                    "vector");
            memcpy(distances.data() + size_t(v) * 100,
                   (op == "insert" ? extraI : extraM).data() + size_t(j) * 100, 800);
        }
    }
    require(int(order.size()) == n + (op == "insert" ? m : op == "delete" ? -m : 0), "size");
    using Pair = pair<double, int>;
    priority_queue<Pair> pq[100];
    double cutoff[100];
    fill_n(cutoff, 100, INFINITY);
    for (int v : order) {
        auto x = distances.data() + size_t(v) * 100;
        for (int q = 0; q < 100; q++) {
            if (x[q] <= cutoff[q]) {
                auto& a = pq[q];
                a.emplace(x[q], v);
                if (a.size() > 10) {
                    a.pop();
                }
                if (a.size() == 10) {
                    cutoff[q] = a.top().first;
                }
            }
        }
    }
    int hits = 0;
    for (int q = 0; q < 100; q++) {
        while (!pq[q].empty()) {
            hits += match(q, pq[q].top().second);
            pq[q].pop();
        }
    }
    require(hits == 1000, "exact recall " + to_string(hits));
    return hits;
}

void batch() {
    auto start = Clock::now();
    for (int i = 0; i < m; i++) {
        if (op != "insert") {
            removePoint(idat(i));
        }
        if (op != "delete") {
            storevec(i);
            reinserted.clear();
            insertEntry(idat(i), 0);
        }
    }
    auto mid = Clock::now();
    int total = n + (op == "insert" ? m : op == "delete" ? -m : 0);
    H a = ads(total);
    auto ctx = EVP_MD_CTX_new();
    unsigned char sig[64];
    size_t len = 64;
    require(EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key) == 1 &&
                EVP_DigestSign(ctx, sig, &len, a.data(), 32) == 1,
            "sign");
    EVP_MD_CTX_free(ctx);
    auto stop = Clock::now();
    ctx = EVP_MD_CTX_new();
    require(EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, key) == 1 &&
                EVP_DigestVerify(ctx, sig, len, a.data(), 32) == 1,
            "verify");
    EVP_MD_CTX_free(ctx);
    for (int i = 0; i < m; i++) {
        for (int t = where[idat(i)]; t >= 0; t = tree[t].parent) {
            require(tree[t].hash == digestNode(t), "path hash");
            if (i >= 12) {
                break;
            }
        }
    }
    report(start, mid, stop, check(), p::hex(a),
           "splits=" + to_string(splitCount) + ";reinserts=" + to_string(reinsertCount));
}

int main(int argc, char** argv) try {
    setup(argc, argv);
    init();
    cout << "initial " << ds << endl;
    compute(base, n, distances);
    distances.resize(size_t(n + num(10)) * 100);
    compute(ins, num(10), extraI);
    compute(mods, num(10), extraM);
    runs("MR-tree", batch);
    EVP_PKEY_free(key);
} catch (exception& e) {

    cerr << e.what() << endl;
    return 1;
}
