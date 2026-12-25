#pragma once
#include "baselines/common.h"
#include <atomic>
#include <cassert>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_set>
using namespace std;
namespace p = paper_repro;
using H = p::Hash;
using B = p::Bytes;
using P = pair<float, int>;
using V = vector<int>;
using F = vector<float>;
using p::Clock;
using p::require;
string ds, folder, out, method, op;
int n, d, m, E, M, ef, efc, rate, rep;
F base, queries, ins, mods;
V targets, truth;

const float* vec(int i) {
    return base.data() + size_t(i) * d;
}

template <class T> vector<T> load(string name, size_t count) {
    vector<T> a(count);
    ifstream f(folder + name, ios::binary);
    f.read((char*)a.data(), count * sizeof(T));
    require(bool(f), name);
    return a;
}

int num(int t) {
    return (int64_t(n) * t + 500) / 1000;
}

void setup(int argc, char** argv) {
    require(argc >= 6 && getenv("IM_WORK") && getenv("OUT"), "use scripts/maintenance.py");
    ds = argv[1];
    n = atoi(argv[2]);
    d = atoi(argv[3]);
    E = atoi(argv[4]);
    ef = atoi(argv[5]);
    require(argc >= 8, "missing graph settings");
    M = atoi(argv[6]);
    efc = atoi(argv[7]);
    require(M > 0 && efc >= M, "invalid graph settings");
    require(n >= 1000 && d > 0 && d % 4 == 0 && E >= 10 && ef >= 10, "invalid parameters");
    folder = string(getenv("IM_WORK")) + "/" + ds + "/";
    out = string(getenv("OUT")) + "/";
    base = load<float>("base", size_t(n) * d);
    base.resize(size_t(n + num(10)) * d);
    targets = load<int>("ids", num(10));
    for (int i : targets) {
        require(i >= 0 && i < n, "invalid target");
    }
    queries = load<float>("queries", 100 * d);
    mods = load<float>("modify", size_t(num(10)) * d);
    ins = load<float>("insert", size_t(num(10)) * d);
}

int idat(int i) {
    return op == "insert" ? n + i : targets[i];
}

void storevec(int i) {
    memcpy(base.data() + size_t(idat(i)) * d, (op == "insert" ? ins : mods).data() + size_t(i) * d,
           d * 4);
}

void append(B& b, const void* v, size_t len) {
    auto x = (const uint8_t*)v;
    b.insert(b.end(), x, x + len);
}

void report(Clock::time_point a, Clock::time_point b, Clock::time_point c, int hits, string digest,
            string detail) {
    double x = chrono::duration<double, milli>(b - a).count(),
           y = chrono::duration<double, milli>(c - b).count();
    ofstream f(out + method + "_" + ds + ".csv", ios::app);
    f << setprecision(15) << ds << "," << method << ",Incremental," << op << "," << rate << "," << m
      << "," << rep << "," << x << "," << y << "," << x + y << "," << (x + y) * 1000 / m << ","
      << hits / 10. << ",1," << digest << "," << detail << endl;
    require(bool(f), "csv write");
    cout << ds << " " << method << " " << op << " " << rate << " " << rep << " " << x << "+" << y
         << " hits=" << hits << endl;
}

template <class T> void runs(string name, T execute) {
    method = name;
    string path = out + method + "_" + ds + ".csv";
    require(!filesystem::exists(path), "existing " + path);
    ofstream(path) << "dataset,method,mode,operation,per_mille,count,repeat,index_ms,ads_ms,total_"
                      "ms,us_vector,recall10_pct,checked,digest,detail\n";
    for (int t : {1}) {
        for (string u : {"insert", "delete", "modify"}) {
            if (name == "ANNProof" && u != "insert") {
                continue;
            }
            op = u;
            rate = t;
            m = num(t);
            truth = load<int>(u + to_string(t), 1000);
            for (rep = 1; rep <= 5; rep++) {
                cout.flush();
                pid_t child = fork();
                require(child >= 0, "fork");
                if (!child) {
                    try {
                        execute();
                        _exit(0);
                    } catch (exception& e) {
                        cerr << e.what() << endl;
                        _exit(1);
                    }
                }
                int st;
                require(waitpid(child, &st, 0) == child && st == 0, "child failed " + name + u);
            }
        }
    }
}

int match(int q, int id) {
    return count(truth.begin() + 10 * q, truth.begin() + 10 * q + 10, id);
}
