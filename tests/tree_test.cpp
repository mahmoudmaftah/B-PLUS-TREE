// Compares the B+ tree with std::multimap under random inserts and deletes,
// and checks the structural invariants of every node.
#include "../include/BPlusTree4.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>

#define CHECK(c) \
    do { if (!(c)) { std::printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #c); std::exit(1); } } while (0)

using Tree = BPlusTree<float, int>;

static int checkNode(const Tree::Node* n, int order, bool isRoot, const float* lo, const float* hi, int depth, int& leafDepth) {
    CHECK((int)n->keys.size() < order);
    if (!isRoot) CHECK((int)n->keys.size() >= (order - 1) / 2);
    for (size_t i = 0; i < n->keys.size(); i++) {
        if (i) CHECK(n->keys[i - 1] < n->keys[i]);
        if (lo) CHECK(n->keys[i] >= *lo);
        if (hi) CHECK(n->keys[i] < *hi);
    }
    int total = 0;
    if (n->isLeaf) {
        if (leafDepth < 0) leafDepth = depth;
        CHECK(leafDepth == depth);
        CHECK(n->values.size() == n->keys.size());
        for (auto& v : n->values) {
            CHECK(!v.empty());
            total += (int)v.size();
        }
    } else {
        CHECK(n->children.size() == n->keys.size() + 1);
        for (size_t i = 0; i < n->children.size(); i++) {
            total += checkNode(n->children[i], order, false, i ? &n->keys[i - 1] : lo,
                               i < n->keys.size() ? &n->keys[i] : hi, depth + 1, leafDepth);
        }
    }
    CHECK(total == n->subtree_size);
    return total;
}

int main() {
    std::mt19937 rng(3);
    for (int order : {3, 4, 5, 8, 64}) {
        Tree tree(order);
        std::multimap<float, int> model;
        // Keys in [0, 1): the old range count was wrong for these.
        auto key = [&] { return (rng() % 700) / 700.0f; };
        for (int step = 0; step < 60000; step++) {
            bool growing = (step / 10000) % 2 == 0;
            float k = key();
            if (rng() % 10 < (growing ? 7u : 2u)) {
                tree.insert(k, step);
                model.emplace(k, step);
            } else if (rng() % 2) {
                tree.remove(k);
                model.erase(k);
            } else if (auto it = model.lower_bound(k); it != model.end()) {
                tree.remove(it->first, it->second);
                model.erase(it);
            }
            if (step % 50 == 0) {
                float a = key(), b = key();
                if (b < a) std::swap(a, b);
                auto first = model.lower_bound(a), last = model.upper_bound(b);
                std::vector<int> want, got = tree.rangeQuery(a, b);
                for (auto it = first; it != last; ++it) want.push_back(it->second);
                CHECK(tree.countInRange(a, b) == (int)want.size());
                std::sort(want.begin(), want.end());
                std::sort(got.begin(), got.end());
                CHECK(got == want);
                CHECK((tree.searchAll(a) != nullptr) == (model.count(a) > 0));
                int leafDepth = -1;
                CHECK(checkNode(tree.getRoot(), order, true, nullptr, nullptr, 0, leafDepth) == (int)model.size());
            }
        }
        while (!model.empty()) {
            tree.remove(model.begin()->first);
            model.erase(model.begin()->first);
        }
        CHECK(tree.size() == 0);
        tree.insert(0.5f, 1);
        CHECK(tree.countInRange(0.5f, 0.5f) == 1 && tree.countInRange(0.6f, 0.4f) == 0);
    }
    std::puts("tree: ok");
}
