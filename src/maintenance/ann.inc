// ANNProof uses the shared NSW (layer zero). Rebuild dirty 10k shards.
// Serialize the same ID, vector and adjacency bytes as paper_repro::leaf.
vector<H> VHash, IdHash;
vector<p::Tree> nodes, ident;

void vectorhash(int u) {
    VHash[u] = vann::sha256(vec(u), 4 * d);
    uint32_t id = u;
    IdHash[u] = p::pair_hash(vann::sha256(&id, 4), VHash[u]);
}

H annleaf(int u) {
    B a;
    p::u32(a, 1);
    p::u32(a, adj[u].size());
    for (int j : adj[u]) {
        p::u32(a, j);
        p::f32(a, sqrtf(l2(vec(u), j)));
    }
    B b;
    p::u32(b, u);
    p::digest(b, VHash[u]);
    p::digest(b, p::hash(a));
    return p::hash(b);
}

p::Tree shard(int lo, int hi, bool ids) {
    vector<H> leaves(hi - lo);
    for (int j = lo; j < hi; j++) {
        leaves[j - lo] = ids ? IdHash[j] : annleaf(j);
    }
    return p::Tree(move(leaves));
}

void ann() {
    auto start = Clock::now();
    for (int i = 0; i < m; i++) {
        storevec(i);
        insert_node(n + i);
    }
    auto mid = Clock::now();
    set<int> touched;
    for (auto& [u, v] : old) {
        if (u < n && adj[u] != v) {
            touched.insert(u / 10000);
        }
    }
    for (int i = n; i < n + m; i++) {
        vectorhash(i);
    }
    // Fill the partially occupied final shard before creating another one.
    // This preserves the lookup invariant (shard, offset) = divmod(id, 10000).
    for (int s = n / 10000; s <= (n + m - 1) / 10000; ++s) {
        touched.insert(s);
        auto tree = shard(s * 10000, min(n + m, (s + 1) * 10000), true);
        if (s == int(ident.size())) {
            ident.push_back(move(tree));
        } else {
            ident[s] = move(tree);
        }
    }
    for (int s : touched) {
        auto tree = shard(s * 10000, min(n + m, (s + 1) * 10000), false);
        if (s == int(nodes.size())) {
            nodes.push_back(move(tree));
        } else {
            nodes[s] = move(tree);
        }
    }
    B roots;
    for (auto& a : nodes) {
        p::digest(roots, a.root());
    }
    for (auto& a : ident) {
        p::digest(roots, a.root());
    }
    auto root = p::hash(roots);
    auto stop = Clock::now();
    audit_graph();
    for (auto& [u, v] : old) {
        int s = u / 10000;
        int j = u % 10000;
        require(nodes[s].levels[0][j] == annleaf(u) && ident[s].levels[0][j] == IdHash[u], "shard");
    }
    report(start, mid, stop, recall(false), p::hex(root),
           "dirty_shards=" + to_string(touched.size()));
}

int main(int argc, char** argv) try {
    setup(argc, argv);
    require(argc == 10, "use scripts/maintenance.py");
    string which = argv[9];
    require(which == "QVANN" || which == "ANNProof", "method");
    cap = n + num(10);
    visited.resize(cap);
    o::Matrix matrix{d, {}};
    base.resize(size_t(n) * d);
    matrix.values.swap(base);
    auto h = o::build_graph(matrix, M, efc, argv[8]);
    matrix.values.swap(base);
    base.resize(size_t(cap) * d);
    require(bool(h.index), "index");
    require(!memcmp(h.vector(0), base.data(), size_t(n) * 4 * d), "source");
    entry = h.index->hnsw.entry_point;
    adj.resize(cap);
    pred.resize(cap);
    live.resize(cap);
    for (int i = 0; i < n; i++) {
        live[i] = 1;
        adj[i] = h.neighbors(i, 0);
        sort(adj[i].begin(), adj[i].end());
        require(adjacent_find(adj[i].begin(), adj[i].end()) == adj[i].end(), "dup");
        for (int j : adj[i]) {
            pred[j].push_back(i);
        }
    }
    if (which == "QVANN") {
        codec = make_unique<o::Lookup>(h);
        for (int j = 0; j < d; j++) {
            grid.push_back(o::precision::cuts(codec->lo[j], codec->hi[j]));
        }
        h.index.reset();
        codec->high.resize(size_t(cap) * d / 2);
        codec->low.resize(size_t(cap) * d / 4);
        B ctx;
        append(ctx, codec->lo.data(), 4 * d);
        append(ctx, codec->hi.data(), 4 * d);
        context = p::hash(ctx);
        int width = 1;
        while (width < cap) {
            width *= 2;
        }
        for (int l = 0; l < 3; l++) {
            vector<H> data(width);
            for (int i = 0; i < n; i++) {
                data[i] = leaf(l, i);
            }
            trees.emplace_back(move(data));
        }
        runs(which, qv);
    } else {
        h.index.reset();
        VHash.resize(cap);
        IdHash.resize(cap);
        for (int i = 0; i < n; i++) {
            vectorhash(i);
        }
        for (int i = 0; i < n; i += 10000) {
            nodes.push_back(shard(i, min(i + 10000, n), false));
            ident.push_back(shard(i, min(i + 10000, n), true));
            p::Record r;
            r.id = i;
            r.vector.assign(vec(i), vec(i) + d);
            r.links.resize(1);
            for (int j : adj[i]) {
                r.links[0].push_back({uint32_t(j), sqrtf(l2(vec(i), j))});
            }
            require(p::leaf(r) == annleaf(i) && p::identifier_leaf(r) == IdHash[i],
                    "record encoding");
        }
        runs(which, ann);
    }
} catch (exception& e) {

    cerr << e.what() << endl;
    return 1;
}
