# QVANN

**A Quantization-Driven Authenticated Index for Efficient Verifiable ANN Search**

QVANN combines SQ4 graph traversal, progressive SQ4/SQ6/raw certification, and expansion-centric Merkle authentication. Clients verify search execution and returned results using verification objects and trusted index commitments.

## Build

Linux x86-64/WSL, C++17, CMake 3.18+, Boost.Multiprecision headers, OpenSSL 1.1.1+, OpenMP, OpenBLAS and Python 3.

```bash
git clone https://github.com/CHAN-dong/QVANN.git
cd QVANN
bash scripts/install.sh
python3 scripts/deps.py --jobs 2
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQVANN_DEPS_DIR="$PWD/.deps"
cmake --build build -j2
python3 scripts/smoke.py
```

The Release build includes `qvann`, `annproof`, `vlah`, `mr`, `granularity`, `quantization`, `precision_audit` and Linux maintenance programs. Dependencies are pinned in `deps/versions.json`; installation details are in [docs/reproduce.md](docs/reproduce.md).

## Data

Install the data-conversion and plotting packages:

```bash
python3 -m venv .venv
source .venv/bin/activate
pip install -r requirements.txt
python scripts/prepare.py --dataset sift --source /downloads/sift-128-euclidean.hdf5 --output data/sift
```

Use separate directories for SIFT1M and BIGANN scalability prefixes. Prepare SIFT, NYTimes, GloVe, DEEP and OpenAI under `data/{sift,nytimes,glove,deep,openai}/`. Each directory contains `sift_base.fvecs` and `sift_query.fvecs`. Download links and preprocessing steps are in the [data guide](docs/reproduce.md#data-preparation).

**OpenAI-ArXiv** contains 2,321,096 arXiv abstract embeddings generated with OpenAI's ada-002 model, with 1536 dimensions and 20,000 queries. The evaluation uses the full base dataset, preserving float32 coordinates and squared L2 distance. Prepare the [BigANN binary files](docs/reproduce.md#openai-arxiv) with:

```bash
python scripts/prepare.py --dataset openai --source /downloads/openai_base.bin \
  --queries /downloads/openai_query.bin --output data/openai
```

## Run

```bash
python scripts/run.py --dataset data/sift --preset sift --output results/qvann
python scripts/baseline.py annproof --dataset data/sift --preset sift --output results/annproof
python scripts/baseline.py vlah --dataset data/sift --preset sift --output results/vlah
python scripts/baseline.py mr --dataset data/sift --preset sift --output results/mr
```

Baseline defaults are in [configs/baselines.json](configs/baselines.json). Each dataset uses 100 queries (zero-based rows 100–199) with k=10 and 3 repetitions. See [baseline parameters and commands](docs/baselines.md).

## Experiments

Overall performance and authentication granularity:

```bash
python scripts/compare.py --data-root data --output results/table2
python scripts/plot.py table2 --input results/table2/measurements.csv --output results/table2/plots
python scripts/reproduce.py figure11 --data-root data --output results/figure11
python scripts/plot.py figure11 --input results/figure11/measurements.csv --output results/figure11/plots
```

`compare.py` runs QVANN, ANNProof, VLAH and MR-tree. `--datasets sift,deep` selects datasets; `--methods qvann,annproof` selects methods. Figure 11 evaluates Record-wise, Node-wise, Node-wise+ and ER authentication. Configurations are in `configs/paper.json` and `configs/baselines.json`.

Outputs include per-query CSVs, run parameters, input/index checksums, summary tables and figures.

### Precision studies and verification checks

```bash
python scripts/run.py --preset deep --dataset data/deep --precision --output results/deep-precision
python scripts/run.py --preset sift --dataset data/sift --audit --output results/sift-audit
python scripts/run.py --preset sift --dataset data/sift --k 1,5,10,20,50,100 --output results/sift-k
python scripts/annproof_ablation.py --data-root data --output results/annproof-levels
```

See the [experiment guide](docs/reproduce.md#precision-and-verification) for the Table 4/5 schedules, exact-arithmetic checks, coverage limits and timing conventions. The verifier checks the prescribed traversal and exact top-k within the discovered candidates. Recall against the full dataset is measured separately.

## Layout

`src/` contains the index, optimization, query, verification and baseline implementations. `scripts/` provides data preparation and experiment entry points; `tests/` provides query and integrity checks. See [build and test results](docs/validation.md).

## Index maintenance

VLAH has no update driver. Figure 10 measures average microseconds per updated vector for a 0.1% batch.
Use a new output directory for each invocation.

```bash
python scripts/maintenance.py --preset sift --dataset data/sift --output results/update-sift
```

The default run includes QVANN, ANNProof insertion and dynamic MR-tree.
Add `--v3db-model DIR` for V3DB snapshot reconstruction with a trained IVF-PQ model.
See `python scripts/maintenance.py --help` for inputs and options.
