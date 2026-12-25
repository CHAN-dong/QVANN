#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <vector>
using namespace std;

// Exact nearest residual codeword in 1--3 dimensions, tie by code ID.
struct Kd {
    int w;
    const int* p;
    vector<int> a;

    void build(int l, int r, int j) {
        if (r - l <= 12) {
            return;
        }
        int m = (l + r) / 2;
        nth_element(a.begin() + l, a.begin() + m, a.begin() + r,
                    [&](int x, int y) { return p[x * w + j] < p[y * w + j]; });
        build(l, m, (j + 1) % w);
        build(m, r, (j + 1) % w);
    }

    void get(int l, int r, int j, int* q, int& id, long& best) const {
        if (r - l <= 12) {
            for (; l < r; ++l) {
                int i = a[l];
                long s = 0;
                for (int k = 0; k < w; k++) {
                    long z = q[k] - p[i * w + k];
                    s += z * z;
                }
                if (s < best || (s == best && i < id)) {
                    id = i;
                    best = s;
                }
            }
            return;
        }
        int m = (l + r) / 2;
        long dx = q[j] - p[a[m] * w + j];
        int h = (j + 1) % w;
        if (dx < 0) {
            get(l, m, h, q, id, best);
            if (dx * dx <= best) {
                get(m, r, h, q, id, best);
            }
        } else {
            get(m, r, h, q, id, best);
            if (dx * dx <= best) {
                get(l, m, h, q, id, best);
            }
        }
    }
};

extern "C" void encode(int n, int d, int M, int K, const uint16_t* x, const int* cent,
                       const int* label, const int* book, uint16_t* code) {
    int w = d / M;
    vector<Kd> trees(M);
    for (int i = 0; i < M; i++) {
        auto& z = trees[i];
        z.w = w;
        z.p = book + i * K * w;
        z.a.resize(K);
        iota(z.a.begin(), z.a.end(), 0);
        z.build(0, K, 0);
    }
#pragma omp parallel for schedule(dynamic, 512)
    for (int i = 0; i < n; i++) {
        auto y = x + (long)i * d;
        auto c = cent + label[i] * d;
        for (int j = 0; j < M; j++) {
            int q[3], id = 0;
            long best = LONG_MAX;
            for (int k = 0; k < w; k++) {
                q[k] = int(y[j * w + k]) - c[j * w + k];
            }
            trees[j].get(0, K, 0, q, id, best);
            code[(long)i * M + j] = id;
        }
    }
}
