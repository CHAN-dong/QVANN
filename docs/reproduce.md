# Build and experiments

## Dependencies

Run `bash scripts/install.sh` and `python3 scripts/deps.py --jobs 2` on
Debian/Ubuntu x86-64. The build uses SSE4/POPCNT, OpenBLAS, OpenMP and OpenSSL.

| Dependency | Source version |
|---|---|
| Modified Faiss | 1.5.2; `efficient/faiss-learned-termination` commit `ec2e252e1a316f5a3cb2e108082507ccbfa29ed1` plus `deps/faiss.patch` |
| LightGBM | 2.3.1; commit `471d0aaaaa8574b9a1da2302e992f61b01e3d155` |
| CMake | 3.18+ |
| OpenSSL | 1.1.1+ |
| Compiler | C++17 |

The installer builds both libraries and writes source/compiler/library checksums
to `.deps/build.json`. Use `scripts/deps.py --prefix /path/to/deps` and configure
with `-DQVANN_DEPS_DIR=/path/to/deps` to select another dependency directory.
`requirements.lock` lists the tested Python 3.14 packages; `requirements.txt`
provides package ranges for data conversion and plotting.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQVANN_DEPS_DIR="$PWD/.deps"
cmake --build build -j2
python3 scripts/smoke.py
```

Set `-DQVANN_BUILD_BASELINES=OFF` to build only QVANN and its tests. Baseline
executables share the same dependency installation. Merkle authentication uses SHA-256. MR-tree links OpenSSL directly.

## Data preparation

| Dataset | Download | Size / dimension | Preprocessing |
|---|---|---|---|
| SIFT1M (default) | [HDF5](https://ann-benchmarks.com/sift-128-euclidean.hdf5) | 1,000,000 / 128 | Original train and test rows, no normalization |
| BIGANN (Figure 7) | [BIGANN base](https://dl.fbaipublicfiles.com/billion-scale-ann-benchmarks/bigann/base.1B.u8bin), [queries](https://dl.fbaipublicfiles.com/billion-scale-ann-benchmarks/bigann/query.public.10K.u8bin) | 100,000–10,000,000 / 128 | Choose a prefix for each scale, uint8 to float32 |
| NYTimes | [HDF5](https://ann-benchmarks.com/nytimes-256-angular.hdf5) | 289,761 / 256 | Remove zero base rows; unit normalization |
| GloVe | [HDF5](https://ann-benchmarks.com/glove-100-angular.hdf5) | 1,183,514 / 100 | Unit normalization |
| DEEP | [Base](https://storage.yandexcloud.net/yandex-research/ann-datasets/DEEP/base.1B.fbin), [queries](https://storage.yandexcloud.net/yandex-research/ann-datasets/DEEP/query.public.10K.fbin) | 1,000,000 / 96 | First 1M base rows; float32 |
| OpenAI-ArXiv | [Base](https://comp21storage.z5.web.core.windows.net/arxiv-openaiv2-2M/openai_base.bin), [queries](https://comp21storage.z5.web.core.windows.net/arxiv-openaiv2-2M/openai_query.bin) | 2,321,096 / 1536 | Full base dataset; float32; squared L2 |

```bash
python scripts/prepare.py --dataset sift --source /downloads/sift-128-euclidean.hdf5 --output data/sift
python scripts/prepare.py --dataset sift --source /downloads/base.1M.prefix.u8bin \
  --queries /downloads/query.public.10K.u8bin --output data/bigann1m
python scripts/prepare.py --dataset nytimes --source /downloads/nytimes-256-angular.hdf5 --output data/nytimes
python scripts/prepare.py --dataset glove --source /downloads/glove-100-angular.hdf5 --output data/glove
python scripts/prepare.py --dataset deep --source /downloads/base.1M.prefix.fbin \
  --queries /downloads/query.public.10K.fbin --output data/deep
```

SIFT1M and a million-row BIGANN prefix use different base and query files.
Keep their caches and results separate. For Figure 7 use BIGANN and DEEP prefixes
at 0.1M, 0.5M, 1M, 5M and 10M. Set the base count during preparation and
at query time. Tune each method separately at each scale near 95% Recall@10
and report achieved recall. The Table 2 budgets do not imply equal recall
across scales. V3DB was measured only through 1M on these two collections.

Download the BIGANN first-million prefix and queries:

```bash
curl -fL --retry 3 --range 0-128000007 --max-filesize 128000008 \
  https://dl.fbaipublicfiles.com/billion-scale-ann-benchmarks/bigann/base.1B.u8bin \
  -o base.1M.prefix.u8bin
curl -fL --retry 3 https://dl.fbaipublicfiles.com/billion-scale-ann-benchmarks/bigann/query.public.10K.u8bin \
  -o query.public.10K.u8bin
```

The DEEP first-million prefix occupies bytes 0–384000007 of the base fbin file:

```bash
curl -fL --retry 3 --range 0-384000007 --max-filesize 384000008 \
  'https://storage.yandexcloud.net/yandex-research/ann-datasets/DEEP/base.1B.fbin' \
  -o base.1M.prefix.fbin
```

Check HTTP 206 and the matching Content-Range. Normalization uses float64 norms
and float32 reciprocal scaling. NYTimes preserves query row numbers, including
its nine zero query rows outside the selected query window. The retained base ID
map is saved as `base_original_ids.npy`.

Each prepared directory contains `sift_base.fvecs`, `sift_query.fvecs` and
`provenance.json`. An fvecs record contains a little-endian int32 dimension and
float32 coordinates. The program computes ground truth for the selected base
and query rows.

### OpenAI-ArXiv

The dataset contains OpenAI ada-002 embeddings of arXiv paper abstracts:
2,321,096 base vectors, 1536 dimensions, and 20,000 queries. It is provided by
[BigANN's OpenAIArXivDataset](https://github.com/harsha-simhadri/big-ann-benchmarks/blob/main/benchmark/datasets.py).
The benchmark identifier is `openai-2M`. Each binary file starts with two
little-endian int32 values, N and D, followed by contiguous float32 vectors.
Preparation preserves the coordinates and dimension. Distance is squared L2.

```bash
curl -fL --retry 3 https://comp21storage.z5.web.core.windows.net/arxiv-openaiv2-2M/openai_base.bin -o openai_base.bin
curl -fL --retry 3 https://comp21storage.z5.web.core.windows.net/arxiv-openaiv2-2M/openai_query.bin -o openai_query.bin
python scripts/prepare.py --dataset openai --source openai_base.bin \
  --queries openai_query.bin --output data/openai
python scripts/run.py --dataset data/openai --preset openai --output results/openai
```

OpenAI uses E=384, M=16 and efConstruction=200. The prepared input also
works with `scripts/baseline.py --preset openai`, for example:

```bash
python scripts/baseline.py annproof --dataset data/openai --preset openai --output results/annproof-openai
```

## QVANN launch presets

The paper uses Linux with an Intel Xeon Platinum 8369C (2.90 GHz) and 512 GB RAM.

| Dataset | N | M | efConstruction | E | Queries | Offset | Repeats |
|---|---:|---:|---:|---:|---:|---:|---:|
| SIFT | 1,000,000 | 8 | 100 | 128 | 100 | 100 | 3 |
| NYTimes | 289,761 | 16 | 200 | 256 | 100 | 100 | 3 |
| GloVe | 1,183,514 | 16 | 200 | 1536 | 100 | 100 | 3 |
| DEEP | 1,000,000 | 16 | 200 | 64 | 100 | 100 | 3 |
| OpenAI | 2,321,096 | 16 | 200 | 384 | 100 | 100 | 3 |

QVANN uses k=10, SQ4 top-1 routing, SQ4/SQ6/raw refinement, BFS refinement ordering
and SHA-256 shared multiproofs. Query and verification use one thread. E counts
unique expanded nodes. Faiss's level, auxiliary and insertion generators use
seeds 12345, 456 and 789. Graph checksums are recorded for index reuse.

Select search budgets near 95% Recall@10 and report the measured recall.
Baseline defaults and overrides are listed in [baselines.md](baselines.md).

## Experiment commands

Table 2 reports overall performance; Figure 11 evaluates authentication granularity.

```bash
python scripts/compare.py --data-root data --output results/table2
python scripts/plot.py table2 --input results/table2/measurements.csv --output results/table2/plots
python scripts/reproduce.py figure11 --data-root data --output results/figure11
python scripts/plot.py figure11 --input results/figure11/measurements.csv --output results/figure11/plots
```

Figure 11 uses SIFT1M, M={8,16,32,64}, efConstruction=200, k=10, query rows 100–199,
and three repeats. E is selected near 95% recall. Record-wise, Node-wise, Node-wise+ and ER
share traversal and refinement records. Measurement order rotates between
variants, with one warmup per query/variant.

For a smaller input prefix:

```bash
python scripts/compare.py --data-root data --datasets sift --base 5000 \
  --queries 2 --repeats 1 --output results/sift-small
```

## Outputs

Runs retain native per-query CSVs, selected parameters, logs and checksums.
`measurements.csv` combines methods using a common schema. Table output includes
`table2.csv` and `table2.tex`; figure output includes CSV, PDF and PNG.
Q includes search and VO generation. V includes parsing, authentication, replay
and result checking. Times are in ms, chart sizes are in KB=1000 bytes, and native
KiB fields use 1024 bytes. CSV source hashes are checked when generating figures.

## Precision and verification

Use the same prepared data, graph cache, result size and expansion budget for each
comparison. The default query window is rows 100 through 199 (zero-based).
Table 2 and the QVANN row of Table 3 use the same preset, including all
1,183,514 GloVe vectors and E=1536. Use independent runs for timing.
Fixed seeds alone cannot reconstruct the same graph under parallel construction.
Compare payload, query and graph SHA-256 values before comparing measurements.

```bash
python scripts/run.py --dataset data/deep --preset deep --precision --output results/deep-precision
python scripts/run.py --dataset data/deep --preset deep --audit --output results/deep-audit
python scripts/run.py --dataset data/deep --preset deep --k 1,5,10,20,50,100 --output results/deep-k
```

* Table 4 compares raw, SQ4–raw, SQ4–SQ6–raw, SQ4–SQ8–raw and SQ4–SQ6–SQ8–raw
  on SIFT, NYTimes, GloVe and DEEP. Table 5 compares SQ2, SQ4, SQ8, SQ12, SQ16
  and raw routing on DEEP and OpenAI. The response also includes SIFT and GloVe.
  SQ2 and SQ4 refine through SQ6. Higher precisions refine directly to FP32.
* The precision run builds one graph, serializes and verifies each VO and writes
  `precision.csv`, `table4.csv` and `table5.csv`. The generic verifier computes
  interval bounds on demand across all variants. The optimized default executable
  uses lookup tables. Compare verification times within a driver. Smoke tests
  compare the SQ4–SQ6–raw counts, recall and serialized size across both paths.
* C counts distinct discovered vectors, including the entry. The pooled rho
  counts non-result candidates needing **any** refinement divided by all
  non-results. The separate raw_nonresult_pct measures FP32 disclosure.
  Raw routing has zero refinements and sends all original vectors. For SQ4,
  the two rates count SQ6 and FP32 disclosures respectively. Each KB is 1000
  bytes. For B Mbps, one-way payload transmission takes an estimated 8 × KB / B ms.
* Figure 8 varies k on SIFT and DEEP at the Table 2 search budgets.
  `summary.csv` reports achieved recall_at_k and vo_mean_kb for each k.
  The default and diagnostic launchers record the selected payload and graph
  fingerprints in `run.json`. For a single dataset, `--cache` names its graph
  directory. Multi-dataset scripts append the dataset name to their cache root.

### Numerical correctness

The default build disables fast math and floating-point contraction in QVANN.
Faiss uses -O3, -DNDEBUG, -msse4 and -mpopcnt. The data owner checks the
finest bins against exact dyadic boundaries. SQ4 uses SQ6 prefixes. Fields
are packed in coordinate order, low bits first. Each SQ6 delta takes two bits
per coordinate. The final refinement stores four little-endian FP32 bytes per
coordinate. The optimized path requires dimensions divisible by four.

The verifier checks the version and trusted quantization metadata. Expansion
records commit to sorted neighbor IDs and their codes. The wire format sends
a shared code once per discovered ID and reconstructs the records for hashing.
Both sides compare conservative squared-distance bounds to the upper endpoint
of the kth distance. Overlapping intervals trigger FP64 and, if necessary,
integer comparison before ID tie-breaking. These safeguards run inside the
measured query and verification paths.

The independent `--audit` pass runs once per query, outside the performance
measurement. It checks containment, both lower bounds, score intervals,
thresholds, exclusions, traversal and ranking against integer arithmetic.
A violated check fails the run. For the five-dataset audit, sum the CS and QU
comparison counts in each `audit.csv` once. Divide the pooled FP64 and integer
counts by the same total. Integer fallbacks are a subset of FP64 fallbacks.
Do not include timed repeats or the synthetic boundary tests.

### Coverage

The release includes the default QVANN row of Table 3. The full IVF/NSW
component ablation and the V3DB query prover require separate implementations.
The Figure 6 settings specify ranges, not a complete set of calibrated points.
No unmeasured V3DB results are generated. Use the corresponding datasets above and keep diagnostic prefixes separate.

## Figure 10

The Linux maintenance driver uses a fixed update seed and 5 independent
repetitions per operation. Each repetition starts at the same initial snapshot.
Index, authentication and total times are in milliseconds per batch.
The plotted quantity is total milliseconds multiplied by 1000 and divided by
the number of updated vectors. Recall@10 and integrity checks run outside the timer.
ANNProof supports insertion only. V3DB rebuilds the snapshot and commits to the
reshaped lists, centers and codebook. It requires Rust nightly-2026-10-16 and
a model directory containing `model.json`, `centers.npy` and `books.npy`.

The V3DB query protocol in Table 2 uses all 100 queries for recall and a
sample of 10 without replacement (seed 123) for timing and VO measurements.
The included V3DB driver implements maintenance only.

The benchmark models a single batch using isolated copies of a snapshot.
It checks updated records and paths and publishes version 1 after updating
all three roots. Data generation stays within the trusted quantization ranges.
Out-of-range or over-degree cases signal that a rebuild is required. Full
rebuilds, network deployment and retrieval of a fresh authenticated digest
from a live owner service are outside the incremental timing experiment.
