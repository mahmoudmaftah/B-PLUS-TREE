// Filtered nearest-neighbor search on SIFT-1M: queries per second of one
// thread at a target recall@10, for five methods sharing one HNSW graph.
//
//   filtered_search DIR [rows]     DIR is the output of bench/prepare_sift.py
#include "../include/FilteredVectorIndex.h"
#include "../include/probabilisticVectorIndex.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <numeric>
#include <string>

using Clock = std::chrono::steady_clock;
using Plan = FilteredVectorIndex::Plan;
static const int K = 10;
static const double TARGET = 0.95;

static std::vector<float> load(const std::string& path, int& n, int& dim, int limit) {
    std::ifstream in(path, std::ios::binary);
    int header[2];
    if (!in.read((char*)header, sizeof header)) {
        std::fprintf(stderr, "cannot read %s\n", path.c_str());
        std::exit(1);
    }
    n = std::min(header[0], limit), dim = header[1];
    std::vector<float> data((size_t)n * dim);
    if (!in.read((char*)data.data(), data.size() * sizeof(float))) {
        std::fprintf(stderr, "%s is truncated\n", path.c_str());
        std::exit(1);
    }
    return data;
}

struct Query {
    std::vector<float> vector;
    float lo, hi;
    std::vector<size_t> truth;
};

struct Result {
    double recall = 0, qps = 0, p99Ms = 0;
};

using Search = std::function<std::vector<size_t>(const Query&)>;

static Result measure(const std::vector<Query>& queries, const Search& search) {
    std::vector<double> ms;
    double hits = 0, total = 0, sum = 0;
    for (const Query& q : queries) {
        auto start = Clock::now();
        auto ids = search(q);
        ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        sum += ms.back();
        for (size_t id : ids) hits += std::count(q.truth.begin(), q.truth.end(), id);
        total += q.truth.size();
        if (sum > 15000 && ms.size() >= 50) break; // very slow methods get fewer queries
    }
    std::sort(ms.begin(), ms.end());
    return {hits / total, 1000.0 * ms.size() / sum, ms[ms.size() * 99 / 100]};
}

struct RangeFilter : hnswlib::BaseFilterFunctor {
    const std::vector<float>& s;
    float lo, hi;
    RangeFilter(const std::vector<float>& s, float lo, float hi) : s(s), lo(lo), hi(hi) {}
    bool operator()(hnswlib::labeltype id) override { return s[id] >= lo && s[id] <= hi; }
};

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s DIR [rows]\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    int n, nq, dim;
    auto base = load(dir + "/base.bin", n, dim, argc > 2 ? std::atoi(argv[2]) : 1 << 30);
    auto tests = load(dir + "/query.bin", nq, dim, 1 << 30);
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> uniform(0, 1);

    std::vector<float> attribute(n);
    for (float& a : attribute) a = uniform(rng);
    FilteredVectorIndex index(dim, n);
    auto start = Clock::now();
    index.insertMany(base.data(), attribute);
    std::printf("built %d rows of dimension %d in %.0f s\n", n, dim,
                std::chrono::duration<double>(Clock::now() - start).count());
    std::printf("measured costs: %.0f ns per scanned row, %.0f ns per distance in the graph\n",
                index.getCosts().scanPerRow, index.getCosts().graphPerDistance);
    auto& graph = index.hnsw();
    ProbabilisticVectorIndex binomial(4);

    auto row = [&](const std::vector<float>& m, size_t i) {
        return std::vector<float>(m.begin() + i * dim, m.begin() + (i + 1) * dim);
    };
    auto planned = [&](const Query& q, int ef, Plan plan, FilteredVectorIndex::Stats* st) {
        std::vector<size_t> ids;
        for (auto& r : index.search(q.vector, K, q.lo, q.hi, ef, plan, st)) ids.push_back(r.id);
        return ids;
    };
    auto postFilter = [&](const Query& q, size_t candidates) {
        graph.ef_ = candidates;
        auto heap = graph.searchKnn(q.vector.data(), candidates);
        std::vector<size_t> ids;
        for (; !heap.empty(); heap.pop()) {
            size_t id = heap.top().second;
            if (attribute[id] >= q.lo && attribute[id] <= q.hi) ids.push_back(id);
        }
        std::reverse(ids.begin(), ids.end());
        if (ids.size() > (size_t)K) ids.resize(K);
        return ids;
    };

    auto run = [&](const char* name, std::vector<Query> queries) {
        std::atomic<size_t> next{0};
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); t++) {
            pool.emplace_back([&] {
                for (size_t i; (i = next++) < queries.size();) queries[i].truth = planned(queries[i], K, Plan::Scan, nullptr);
            });
        }
        for (auto& t : pool) t.join();

        std::printf("\n%s\n  %-22s %8s %8s %10s %9s\n", name, "method", "setting", "recall", "queries/s", "p99 ms");
        auto print = [](const char* method, size_t setting, const Result& r) {
            std::printf("  %-22s %8zu %8.3f %10.0f %9.2f%s\n", method, setting, r.recall, r.qps, r.p99Ms,
                        r.recall < TARGET ? "   (below target)" : "");
            std::fflush(stdout);
        };
        // Reports the cheapest setting that reaches the target recall.
        auto sweep = [&](const char* method, size_t limit, std::function<Search(size_t)> make) {
            for (size_t setting = K;; setting = std::min(limit, std::max(setting + 1, setting * 5 / 4))) {
                Result r = measure(queries, make(setting));
                if (r.recall >= TARGET || setting >= limit || r.qps < 5) {
                    print(method, setting, r);
                    return;
                }
            }
        };
        print("exact scan", 0, measure(queries, [&](const Query& q) { return planned(q, K, Plan::Scan, nullptr); }));
        print("binomial (original)", 0, measure(queries, [&](const Query& q) {
                  int matching = index.countInRange(q.lo, q.hi);
                  return postFilter(q, std::min(n, binomial.requiredCandidates(n, matching, K, 0.01)));
              }));
        sweep("post-filter", std::min(n, 100000), [&](size_t candidates) {
            return [&, candidates](const Query& q) { return postFilter(q, candidates); };
        });
        sweep("hnswlib filter", 2000, [&](size_t ef) {
            return [&, ef](const Query& q) {
                graph.ef_ = ef;
                RangeFilter filter(attribute, q.lo, q.hi);
                auto heap = graph.searchKnn(q.vector.data(), K, &filter);
                std::vector<size_t> ids;
                for (; !heap.empty(); heap.pop()) ids.push_back(heap.top().second);
                return ids;
            };
        });
        int graphPlans = 0, switched = 0, total = 0;
        sweep("planner", 2000, [&](size_t ef) {
            graphPlans = switched = total = 0;
            return [&, ef](const Query& q) {
                FilteredVectorIndex::Stats st;
                auto ids = planned(q, (int)ef, Plan::Auto, &st);
                graphPlans += st.plan == Plan::Graph, switched += st.switched, total++;
                return ids;
            };
        });
        std::printf("  planner chose the graph for %d of %d queries and switched to the scan in %d\n", graphPlans, total, switched);
    };

    std::vector<size_t> order(nq);
    std::iota(order.begin(), order.end(), 0);
    std::shuffle(order.begin(), order.end(), rng);
    for (float width : {0.001f, 0.01f, 0.03f, 0.1f, 0.3f, 1.0f}) {
        std::vector<Query> queries;
        for (int i = 0; i < std::min(nq, 1000); i++) {
            float lo = uniform(rng) * (1 - width);
            queries.push_back({row(tests, order[i]), lo, lo + width, {}});
        }
        char name[100];
        std::snprintf(name, sizeof name, "Independent attribute, %.1f%% of rows match", 100 * width);
        run(name, queries);
    }

    // Attribute = rank by distance from one row. Queries near that row then
    // ask for rows that are far away.
    const std::vector<float> anchor = row(base, 0);
    hnswlib::L2Space space(dim);
    auto dist = [&](const float* a) { return space.get_dist_func()(anchor.data(), a, space.get_dist_func_param()); };
    std::vector<std::pair<float, size_t>> ranked;
    for (int i = 0; i < n; i++) ranked.push_back({dist(&base[(size_t)i * dim]), i});
    std::sort(ranked.begin(), ranked.end());
    for (int i = 0; i < n; i++) index.update(ranked[i].second, attribute[ranked[i].second] = float(i) / n);
    std::sort(order.begin(), order.end(),
              [&](size_t a, size_t b) { return dist(&tests[a * dim]) < dist(&tests[b * dim]); });
    order.resize(std::min(nq, 200));
    std::shuffle(order.begin(), order.end(), rng);
    for (float width : {0.1f, 0.5f}) {
        std::vector<Query> queries;
        for (size_t i : order) queries.push_back({row(tests, i), 1 - width, 1, {}});
        char name[100];
        std::snprintf(name, sizeof name, "Correlated attribute, %.0f%% of rows match, all far from the query", 100 * width);
        run(name, queries);
    }
}
