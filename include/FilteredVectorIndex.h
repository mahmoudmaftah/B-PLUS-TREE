#ifndef FILTERED_VECTOR_INDEX_H
#define FILTERED_VECTOR_INDEX_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <limits>
#include <mutex>
#include <queue>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#include "../hnswlib/hnswlib/hnswlib.h"
#include "./BPlusTree4.h"

// Nearest-neighbor search restricted to rows whose scalar attribute lies in a
// range. Two access paths can answer a query:
//
//   Scan   reads the matching rows from the B+ tree and computes every
//          distance. Exact, and its cost is known in advance.
//   Graph  walks the HNSW graph from the query outwards and keeps the rows
//          that match. Cheap when many rows match, but its cost depends on
//          where the matching rows are.
//
// The planner counts the matching rows with the B+ tree in O(log n) and picks
// the cheaper path using costs measured on this machine. Its estimate assumes
// that the attribute is independent of the vectors. When it is not, the walk
// can be arbitrarily slow, so a planned walk may only spend what the scan
// would have cost; after that the query switches to the scan.
//
// Searches may run concurrently with each other, but not with updates.
class FilteredVectorIndex {
public:
    enum class Plan { Auto, Scan, Graph };

    struct Neighbor {
        float distance; // squared L2
        size_t id;      // position in insertion order
    };

    struct Stats {
        Plan plan = Plan::Auto; // path chosen first
        bool switched = false;  // the walk ran out of budget
        int matching = 0;       // rows inside the range
        size_t distances = 0;   // distance computations
    };

    // What the two paths cost on this machine, in nanoseconds. An unfiltered
    // walk with parameter ef takes exp(graphLogScale) * ef^graphExponent.
    struct Costs {
        double scanPerRow = 0, graphPerDistance = 0, graphLogScale = 0, graphExponent = 1;
    };

    explicit FilteredVectorIndex(int dimension, size_t capacity = 1024, int M = 16, int efConstruction = 200)
        : dim(dimension), space(dimension), graph(&space, std::max<size_t>(capacity, 1), M, efConstruction), tree(64) {}

    size_t size() const { return tree.size(); }
    int countInRange(float lo, float hi) const { return tree.countInRange(lo, hi); }
    hnswlib::HierarchicalNSW<float>& hnsw() { return graph; }

    // Adds one row and returns its id.
    size_t insert(const std::vector<float>& vec, float attribute) {
        if ((int)vec.size() != dim) throw std::invalid_argument("vector has the wrong dimension");
        checkAttribute(attribute);
        size_t id = rowOf.size();
        if (id == graph.max_elements_) graph.resizeIndex(2 * id);
        graph.addPoint(vec.data(), id);
        registerRow(id, attribute);
        if (tree.size() >= 1000 && (size_t)tree.size() >= 2 * calibratedSize) calibrate();
        return id;
    }

    // Adds n rows stored one after the other, building the graph in parallel.
    void insertMany(const float* data, const std::vector<float>& attributes,
                    unsigned threads = std::thread::hardware_concurrency()) {
        size_t first = rowOf.size(), n = attributes.size();
        for (float a : attributes) checkAttribute(a);
        if (first + n > graph.max_elements_) graph.resizeIndex(first + n);
        std::atomic<size_t> next{0};
        std::exception_ptr error;
        std::mutex errorMutex;
        auto work = [&] {
            try {
                for (size_t i; (i = next++) < n;) graph.addPoint(data + i * dim, first + i);
            } catch (...) {
                std::lock_guard<std::mutex> lock(errorMutex);
                error = std::current_exception();
                next = n;
            }
        };
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < std::max(1u, threads); t++) pool.emplace_back(work);
        for (auto& t : pool) t.join();
        if (error) std::rethrow_exception(error);
        for (size_t i = 0; i < n; i++) registerRow(first + i, attributes[i]);
        calibrate();
    }

    void remove(size_t id) {
        float& a = attributeAt(id);
        tree.remove(a, rowOf[id]);
        a = std::numeric_limits<float>::quiet_NaN(); // matches no range
    }

    // Changes the attribute of a row without touching the graph.
    void update(size_t id, float attribute) {
        checkAttribute(attribute);
        float& a = attributeAt(id);
        tree.remove(a, rowOf[id]);
        tree.insert(attribute, rowOf[id]);
        a = attribute;
    }

    // Returns up to k rows with lo <= attribute <= hi, nearest first. ef is the
    // number of matching rows the walk collects before it may stop: larger is
    // slower and more accurate.
    std::vector<Neighbor> search(const std::vector<float>& query, int k, float lo, float hi, int ef = 100,
                                 Plan plan = Plan::Auto, Stats* stats = nullptr) const {
        if ((int)query.size() != dim) throw std::invalid_argument("query has the wrong dimension");
        Stats local;
        Stats& st = stats ? *stats : local;
        st = Stats();
        st.matching = tree.countInRange(lo, hi);
        if (k <= 0 || st.matching == 0) return {};
        ef = std::max(ef, k);

        Budget budget;
        if (plan == Plan::Auto) {
            double scan = scanCost(st.matching);
            plan = calibratedSize > 0 && graphCost(st.matching, ef) < scan ? Plan::Graph : Plan::Scan;
            if (plan == Plan::Graph) budget = {(size_t)(scan / costs.graphPerDistance), scan};
        }
        st.plan = plan;

        Heap best;
        if (plan == Plan::Graph && !walk(query.data(), ef, lo, hi, budget, best, st)) {
            st.switched = true;
            best = Heap();
        }
        if (plan == Plan::Scan || st.switched) scan(query.data(), k, lo, hi, best, st);

        while ((int)best.size() > k) best.pop();
        std::vector<Neighbor> result(best.size());
        for (size_t i = best.size(); i-- > 0; best.pop()) {
            result[i] = {best.top().first, graph.getExternalLabel(best.top().second)};
        }
        return result;
    }

    // Measures what both access paths cost here. Runs automatically after a
    // bulk load and whenever inserts have doubled the index.
    void calibrate() {
        std::mt19937 rng(1);
        std::uniform_int_distribution<size_t> pick(0, std::max<size_t>(rowOf.size(), 1) - 1);
        std::vector<float> sample; // attributes of random rows, sorted
        for (int i = 0; i < 1000 && tree.size() > 0; i++) {
            float a = attributes[pick(rng)];
            if (!std::isnan(a)) sample.push_back(a);
        }
        if (sample.empty()) return;
        std::sort(sample.begin(), sample.end());
        const size_t n = tree.size();
        const float inf = std::numeric_limits<float>::infinity();

        // Every measurement uses new ranges and new queries. Repeating the
        // same ones would time the CPU cache instead of memory.
        size_t gap = std::min(sample.size() - 1, 1 + 5000 * sample.size() / n);
        std::uniform_int_distribution<size_t> pickRange(0, sample.size() - 1 - gap);
        Stats scanned;
        double scanNs = timeRepeated([&] {
            size_t i = pickRange(rng);
            Heap best;
            scan(vectorAt((Row)pick(rng)), 10, sample[i], sample[i + gap], best, scanned);
        });
        Costs c;
        c.scanPerRow = scanNs / scanned.distances;

        // Fit time = exp(a) * ef^b on unfiltered walks.
        double sx = 0, sy = 0, sxx = 0, sxy = 0, totalNs = 0, totalDistances = 0;
        int points = 0;
        for (int ef = 16; ef <= 4096 && (size_t)ef <= std::max<size_t>(n / 4, 64); ef *= 4) {
            Stats walked;
            int walks = 0;
            double ns = timeRepeated([&] {
                Heap best;
                walk(vectorAt((Row)pick(rng)), ef, -inf, inf, Budget(), best, walked);
                walks++;
            });
            double x = std::log((double)ef), y = std::log(ns / walks);
            sx += x, sy += y, sxx += x * x, sxy += x * y;
            totalNs += ns;
            totalDistances += walked.distances;
            points++;
        }
        double denom = points * sxx - sx * sx;
        c.graphExponent = denom > 0 ? std::max(0.1, (points * sxy - sx * sy) / denom) : 1.0;
        c.graphLogScale = (sy - c.graphExponent * sx) / points;
        c.graphPerDistance = totalNs / totalDistances;
        setCosts(c);
    }

    const Costs& getCosts() const { return costs; }
    void setCosts(const Costs& c) {
        costs = c;
        calibratedSize = rowOf.size();
    }

    // Estimated cost in nanoseconds of each path.
    double scanCost(int matching) const { return costs.scanPerRow * matching; }
    double graphCost(int matching, int ef) const {
        // If matches are spread evenly, finding ef of them means visiting
        // about as many rows as an unfiltered walk with ef / selectivity.
        double visited = std::min<double>(double(ef) * rowOf.size() / matching, rowOf.size());
        return std::exp(costs.graphLogScale + costs.graphExponent * std::log(visited));
    }

private:
    using Row = hnswlib::tableint;
    using Heap = std::priority_queue<std::pair<float, Row>>; // farthest on top
    using Clock = std::chrono::steady_clock;

    // Long walks outgrow the CPU cache and get slower per distance, so the
    // elapsed time is limited as well.
    struct Budget {
        size_t distances = std::numeric_limits<size_t>::max();
        double ns = std::numeric_limits<double>::infinity();
    };

    int dim;
    hnswlib::L2Space space;
    hnswlib::HierarchicalNSW<float> graph;
    BPlusTree<float, Row> tree;    // attribute -> row
    std::vector<float> attributes; // by row
    std::vector<Row> rowOf;        // by id

    size_t calibratedSize = 0;
    Costs costs;

    static double elapsedNs(Clock::time_point start) {
        return std::chrono::duration<double, std::nano>(Clock::now() - start).count();
    }
    // Calls fn for at least 20 ms and returns the total time, because some
    // clocks tick only once per millisecond.
    template <typename Fn>
    static double timeRepeated(Fn fn) {
        auto start = Clock::now();
        for (;;) {
            fn();
            double ns = elapsedNs(start);
            if (ns >= 20e6) return ns;
        }
    }
    static void checkAttribute(float a) {
        if (std::isnan(a)) throw std::invalid_argument("attribute must not be NaN");
    }
    float& attributeAt(size_t id) {
        if (id >= rowOf.size() || std::isnan(attributes[rowOf[id]])) throw std::out_of_range("no such row");
        return attributes[rowOf[id]];
    }
    void registerRow(size_t id, float attribute) {
        Row row = graph.label_lookup_.at(id);
        if (attributes.size() <= row) attributes.resize(row + 1);
        attributes[row] = attribute;
        rowOf.push_back(row);
        tree.insert(attribute, row);
    }

    const float* vectorAt(Row row) const { return (const float*)graph.getDataByInternalId(row); }
    float distance(const float* query, Row row) const {
        return graph.fstdistfunc_(query, vectorAt(row), graph.dist_func_param_);
    }
    static void prefetch(const void* p) {
#if defined(__GNUC__)
        __builtin_prefetch(p);
        __builtin_prefetch((const char*)p + 64);
#endif
    }

    Heap scanRows(const float* query, const std::vector<Row>& rows, int k) const {
        Heap best;
        for (size_t i = 0; i < rows.size(); i++) {
            if (i + 8 < rows.size()) prefetch(vectorAt(rows[i + 8]));
            float d = distance(query, rows[i]);
            if ((int)best.size() < k) {
                best.emplace(d, rows[i]);
            } else if (d < best.top().first) {
                best.pop();
                best.emplace(d, rows[i]);
            }
        }
        return best;
    }

    void scan(const float* query, int k, float lo, float hi, Heap& best, Stats& st) const {
        std::vector<Row> rows = tree.rangeQuery(lo, hi);
        best = scanRows(query, rows, k);
        st.distances += rows.size();
    }

    // Best-first walk that expands every row but collects only matching ones.
    // Returns false if it used up its budget.
    bool walk(const float* query, int ef, float lo, float hi, Budget budget, Heap& best, Stats& st) const {
        const bool limited = budget.ns < std::numeric_limits<double>::infinity();
        const auto start = limited ? Clock::now() : Clock::time_point();
        size_t used = 1;
        Row entry = graph.enterpoint_node_;
        float entryDistance = distance(query, entry);
        for (int level = graph.maxlevel_; level > 0; level--) {
            for (bool improved = true; improved;) {
                improved = false;
                auto* links = graph.get_linklist(entry, level);
                int count = graph.getListCount(links);
                const Row* neighbors = (const Row*)(links + 1);
                for (int i = 0; i < count; i++) {
                    float d = distance(query, neighbors[i]);
                    used++;
                    if (d < entryDistance) {
                        entryDistance = d;
                        entry = neighbors[i];
                        improved = true;
                    }
                }
            }
        }

        struct VisitedGuard {
            hnswlib::VisitedListPool& pool;
            hnswlib::VisitedList* list;
            ~VisitedGuard() { pool.releaseVisitedList(list); }
        } visited{*graph.visited_list_pool_, graph.visited_list_pool_->getFreeVisitedList()};
        auto* mark = visited.list->mass;
        auto tag = visited.list->curV;

        auto matches = [&](Row row) { return attributes[row] >= lo && attributes[row] <= hi; };
        std::priority_queue<std::pair<float, Row>, std::vector<std::pair<float, Row>>, std::greater<>> frontier;
        frontier.emplace(entryDistance, entry);
        mark[entry] = tag;
        if (matches(entry)) best.emplace(entryDistance, entry);

        bool finished = true;
        for (unsigned expanded = 1; !frontier.empty(); expanded++) {
            auto [d, row] = frontier.top();
            if ((int)best.size() == ef && d > best.top().first) break;
            if (used > budget.distances || (limited && expanded % 64 == 0 && elapsedNs(start) > budget.ns)) {
                finished = false;
                break;
            }
            frontier.pop();
            auto* links = graph.get_linklist0(row);
            int count = graph.getListCount(links);
            const Row* neighbors = (const Row*)(links + 1);
            for (int i = 0; i < count; i++) {
                if (i + 1 < count) {
                    prefetch(vectorAt(neighbors[i + 1]));
                    prefetch(&mark[neighbors[i + 1]]);
                }
                Row next = neighbors[i];
                if (mark[next] == tag) continue;
                mark[next] = tag;
                float nd = distance(query, next);
                used++;
                if ((int)best.size() == ef && nd >= best.top().first) continue;
                frontier.emplace(nd, next);
                if (matches(next)) {
                    best.emplace(nd, next);
                    if ((int)best.size() > ef) best.pop();
                }
            }
        }
        st.distances += used;
        return finished;
    }
};

#endif // FILTERED_VECTOR_INDEX_H
