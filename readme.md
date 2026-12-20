# Filtered vector search with a B+ tree and HNSW

Find the *k* vectors nearest to a query among the rows whose attribute (a price, a date, a score) lies in a given range.

HNSW graphs are fast at nearest-neighbor search but know nothing about the attribute. This index pairs the graph with a B+ tree on the attribute and picks, for each query, the cheaper of two access paths:

| Path | How it works | Good when |
|---|---|---|
| **Scan** | Reads the matching rows from the B+ tree and computes every distance. Exact. | Few rows match |
| **Graph** | Walks the HNSW graph outwards from the query and keeps the rows that match. | Many rows match |

## How it works

1. **Counting.** Every B+ tree node stores the number of values below it, so the number of matching rows is known after two root-to-leaf paths, without reading the range.
2. **Planning.** After a bulk load, and again as the index grows, it times real scans and real graph walks on the current machine. The planner compares the two predicted costs.
3. **Switching.** The prediction assumes that the attribute is independent of the vectors. When it is not, a walk can visit most of the graph before it finds a match. A planned walk may therefore spend only as much as the scan was predicted to cost; after that, the query switches to the scan and returns an exact answer.

```cpp
#include "include/FilteredVectorIndex.h"

FilteredVectorIndex index(128);
size_t id = index.insert(vector, price);
auto neighbors = index.search(query, /*k=*/10, /*lo=*/20.0f, /*hi=*/50.0f);
```

Rows can also be bulk loaded with several threads, removed, or given a new attribute.

## Results

SIFT-1M (1,000,000 vectors of dimension 128), recall@10 of at least 0.95, queries per second on one thread. All methods share one graph (M = 16, efConstruction = 200). The search parameter of each method is the cheapest tested setting that reaches the target; the binomial method chooses its own.

| Rows matching | Exact scan | Binomial | Post-filter | hnswlib filter | **Planner** |
|---|---:|---:|---:|---:|---:|
| 0.1% | 14,944 | 50 | 72 | 116 | **14,609** |
| 1% | 1,577 | 391 | 548 | 856 | **1,575** |
| 3% | 523 | 963 | 1,421 | 2,196 | **2,101** |
| 10% | 157 | 2,252 | 3,635 | 4,500 | **4,187** |
| 30% | 50 | 3,804 | 6,295 | 6,746 | **6,392** |
| 100% | 16 | 5,439 | 8,706 | 8,789 | **8,464** |
| 10%, all far from the query | 154 | recall 0 | recall 0 | 3 | **74** |
| 50%, all far from the query | 30 | recall 0 | recall 0 | 5 | **15** |

- With selective filters the planner is 1.8 times (1% of rows) to 126 times (0.1%) as fast as hnswlib's built-in filter.
- From 3% upwards it walks the graph as hnswlib does, and is 4 to 7% slower in this run.
- When the matching rows are far from the query, it costs about twice as much as scanning directly, because it tries the graph first. hnswlib's filter is 3 to 25 times slower than the planner there.

Measured on an Intel Core i7-13700HX with g++ 13 on Linux (WSL 2). Ranges are random, with 1,000 queries per row of the table and 200 for the last two. Very slow methods were measured on fewer queries.

## Build and test

```bash
git clone --recursive https://github.com/mahmoudmaftah/B-PLUS-TREE.git
cd B-PLUS-TREE
make test
```

The B+ tree is compared with `std::multimap` under random inserts and deletes, with the invariants of every node checked along the way. The index is compared with brute force, including after removals and attribute changes.

To reproduce the table, download [SIFT-1M](http://ann-benchmarks.com/sift-128-euclidean.hdf5) and run:

```bash
python bench/prepare_sift.py sift-128-euclidean.hdf5 data
make all
./build/filtered_search data
```

## Limits

- The index lives in memory and is not persisted.
- Searches can run in parallel with each other, but not with updates.
- The planner does not learn from earlier queries, so a correlated filter pays for the failed walk every time.

## Files

| File | Content |
|---|---|
| `include/FilteredVectorIndex.h` | The index and its planner |
| `include/BPlusTree4.h` | B+ tree with duplicate keys and range counts |
| `include/probabilisticVectorIndex.h` | Earlier design: fetches enough HNSW candidates that, under a binomial model, *k* of them match with high probability |
| `include/vectorIndex.h`, `include/naiveVectorIndex.h` | Earlier design with a fixed number of candidates, and a brute-force baseline |
| `deliverables/Report.pdf` | Report on the design and the experiments |
| `bench/` | Benchmarks of the search and of the tree |

The project began in 2024 as coursework for a database systems class. The planner, the benchmark and the current B+ tree were added in December 2026.
