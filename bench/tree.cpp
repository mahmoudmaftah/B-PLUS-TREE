// Insertion cost of the B+ tree by order, and the cost of counting a range
// from the subtree sizes compared with walking the leaves.
#include "../include/BPlusTree4.h"

#include <chrono>
#include <cstdio>
#include <random>

using Clock = std::chrono::steady_clock;
using Tree = BPlusTree<float, int>;

template <class F>
static double nanoseconds(int repeat, F f) {
    auto start = Clock::now();
    for (int i = 0; i < repeat; i++) f(i);
    return std::chrono::duration<double, std::nano>(Clock::now() - start).count() / repeat;
}

int main() {
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> uniform(0, 1);
    const int n = 1000000;
    std::vector<float> keys(n);
    for (float& k : keys) k = uniform(rng);

    std::printf("order  ns per insert (%d random keys)\n", n);
    for (int order : {4, 8, 16, 32, 64, 128, 256, 512, 1024}) {
        Tree tree(order);
        std::printf("%5d  %.0f\n", order, nanoseconds(n, [&](int i) { tree.insert(keys[i], i); }));
    }

    Tree tree(64);
    for (int i = 0; i < n; i++) tree.insert(keys[i], i);
    std::printf("\nmatching rows  count from sizes (ns)  walk the leaves (ns)\n");
    for (float width : {0.0001f, 0.001f, 0.01f, 0.1f, 1.0f}) {
        std::vector<float> lo(1000);
        for (float& x : lo) x = uniform(rng) * (1 - width);
        long long counted = 0, walked = 0;
        double fast = nanoseconds(100000, [&](int i) { counted += tree.countInRange(lo[i % 1000], lo[i % 1000] + width); });
        int repeat = width > 0.05f ? 100 : 1000;
        double slow = nanoseconds(repeat, [&](int i) {
            tree.forEachInRange(lo[i], lo[i] + width, [&](int) { walked++; });
        });
        std::printf("%13lld  %21.0f  %20.0f\n", walked / repeat, fast, slow);
        if (counted == 0) return 1;
    }
}
