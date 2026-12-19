#include "../include/FilteredVectorIndex.h"
#include "../include/naiveVectorIndex.h"
#include "../include/probabilisticVectorIndex.h"
#include "../include/vectorIndex.h"

#include <cstdio>
#include <cstdlib>
#include <set>

#define CHECK(c) \
    do { if (!(c)) { std::printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #c); std::exit(1); } } while (0)

using Plan = FilteredVectorIndex::Plan;
static const int D = 24, K = 10;

struct Data {
    std::vector<std::vector<float>> x;
    std::vector<float> s;
    std::vector<bool> live;
};

static std::vector<size_t> bruteForce(const Data& data, const std::vector<float>& q, float lo, float hi) {
    std::vector<std::pair<float, size_t>> all;
    for (size_t i = 0; i < data.x.size(); i++) {
        if (!data.live[i] || data.s[i] < lo || data.s[i] > hi) continue;
        float d = 0;
        for (int j = 0; j < D; j++) d += (q[j] - data.x[i][j]) * (q[j] - data.x[i][j]);
        all.push_back({d, i});
    }
    std::sort(all.begin(), all.end());
    std::vector<size_t> ids;
    for (size_t i = 0; i < all.size() && i < (size_t)K; i++) ids.push_back(all[i].second);
    return ids;
}

int main() {
    std::mt19937 rng(5);
    std::normal_distribution<float> normal;
    std::uniform_real_distribution<float> uniform(0, 1);
    auto randomVector = [&] {
        std::vector<float> v(D);
        for (float& f : v) f = normal(rng);
        return v;
    };

    // Half bulk loaded, half inserted one by one past the initial capacity.
    Data data;
    const int n = 12000;
    std::vector<float> flat;
    for (int i = 0; i < n; i++) {
        data.x.push_back(randomVector());
        data.s.push_back(uniform(rng));
        data.live.push_back(true);
        if (i < n / 2) flat.insert(flat.end(), data.x[i].begin(), data.x[i].end());
    }
    FilteredVectorIndex index(D);
    index.insertMany(flat.data(), std::vector<float>(data.s.begin(), data.s.begin() + n / 2));
    for (int i = n / 2; i < n; i++) CHECK(index.insert(data.x[i], data.s[i]) == (size_t)i);
    for (int i = 0; i < n; i += 7) {
        index.remove(i);
        data.live[i] = false;
    }
    for (int i = 1; i < n; i += 7) index.update(i, data.s[i] = uniform(rng));

    // Fixed costs make the planner's choices independent of machine load.
    CHECK(index.getCosts().scanPerRow > 0 && index.getCosts().graphPerDistance > 0);
    FilteredVectorIndex::Costs costs;
    costs.scanPerRow = 25, costs.graphPerDistance = 60, costs.graphLogScale = 7.8, costs.graphExponent = 0.8;
    index.setCosts(costs);

    std::set<Plan> used;
    for (float width : {0.0001f, 0.001f, 0.01f, 0.1f, 0.5f, 1.0f}) {
        double hits = 0, total = 0;
        for (int t = 0; t < 100; t++) {
            auto q = randomVector();
            float lo = uniform(rng) * (1 - width), hi = lo + width;
            auto want = bruteForce(data, q, lo, hi);

            auto exact = index.search(q, K, lo, hi, 100, Plan::Scan);
            CHECK(exact.size() == want.size());
            for (size_t i = 0; i < want.size(); i++) CHECK(exact[i].id == want[i]);

            for (Plan plan : {Plan::Auto, Plan::Graph}) {
                FilteredVectorIndex::Stats st;
                auto got = index.search(q, K, lo, hi, 80, plan, &st);
                CHECK(got.size() == want.size());
                for (size_t i = 0; i < got.size(); i++) {
                    CHECK(data.live[got[i].id] && data.s[got[i].id] >= lo && data.s[got[i].id] <= hi);
                    CHECK(i == 0 || got[i - 1].distance <= got[i].distance);
                }
                if (plan == Plan::Auto) {
                    used.insert(st.plan);
                    for (auto& g : got) hits += std::count(want.begin(), want.end(), g.id);
                    total += want.size();
                }
            }
        }
        CHECK(total == 0 || hits / total > 0.93);
    }
    CHECK(used.count(Plan::Scan) && used.count(Plan::Graph));

    // Attribute = distance from the query: the matching rows are the farthest
    // ones, which breaks the independence assumption. The budget must bound
    // the work by about twice that of a scan, and the answer is then exact.
    auto q = randomVector();
    std::vector<std::pair<float, size_t>> byDistance;
    for (int i = 0; i < n; i++) {
        if (!data.live[i]) continue;
        float d = 0;
        for (int j = 0; j < D; j++) d += (q[j] - data.x[i][j]) * (q[j] - data.x[i][j]);
        index.update(i, data.s[i] = d);
        byDistance.push_back({d, i});
    }
    std::sort(byDistance.begin(), byDistance.end());
    float far = byDistance[byDistance.size() / 2].first;
    FilteredVectorIndex::Stats st;
    auto got = index.search(q, K, far, 1e9f, 50, Plan::Auto, &st);
    auto want = bruteForce(data, q, far, 1e9f);
    CHECK(st.plan == Plan::Graph && st.switched);
    CHECK(st.distances < 2 * (size_t)st.matching);
    for (int i = 0; i < K; i++) CHECK(got[i].id == want[i]);
    std::printf("correlated filter: %d rows match, %zu distances, switched=%d\n", st.matching, st.distances, st.switched);

    CHECK(index.search(q, K, 2e9f, 3e9f).empty());
    CHECK(FilteredVectorIndex(D).search(q, K, 0, 1).empty());

    // The earlier designs must return the same kind of answer on fresh data.
    NaiveVectorIndex naive;
    VectorIndex fixedO(8);
    ProbabilisticVectorIndex binomial(8);
    for (int i = 0; i < 3000; i++) {
        float s = uniform(rng);
        naive.insert(data.x[i], s);
        fixedO.insert(data.x[i], s);
        binomial.insert(data.x[i], s);
    }
    double fixedHits = 0, binomialHits = 0;
    for (int t = 0; t < 100; t++) {
        auto q2 = randomVector();
        auto truth = naive.query(q2, K, 0.3f, 0.5f);
        for (int id : fixedO.query(q2, K, 0.3f, 0.5f)) fixedHits += std::count(truth.begin(), truth.end(), id);
        for (int id : binomial.query(q2, K, 0.3f, 0.5f)) binomialHits += std::count(truth.begin(), truth.end(), id);
    }
    CHECK(fixedHits > 950 && binomialHits > 900);
    std::puts("filtered index: ok");
}
