#ifndef BPLUSTREE4_H
#define BPLUSTREE4_H

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <vector>

// An in-memory B+ tree with duplicate keys and order statistics: every node
// knows how many values its subtree holds, so counting the values in a key
// range visits two root-to-leaf paths instead of the range itself.
template <typename KeyType, typename ValueType>
class BPlusTree {
public:
    struct Node {
        explicit Node(bool leaf) : isLeaf(leaf) {}
        ~Node() {
            for (Node* child : children) delete child;
        }
        Node(const Node&) = delete;
        Node& operator=(const Node&) = delete;

        bool isLeaf;
        std::vector<KeyType> keys;
        std::vector<Node*> children;                 // internal nodes
        std::vector<std::vector<ValueType>> values;  // leaves
        Node* next = nullptr;                        // leaves
        int subtree_size = 0;                        // values below this node
    };

    // A node holds fewer than `order` keys.
    explicit BPlusTree(int order) : root(nullptr), order(order) {
        if (order < 3) throw std::invalid_argument("Order must be at least 3");
        root = new Node(true);
    }
    ~BPlusTree() { delete root; }
    BPlusTree(const BPlusTree&) = delete;
    BPlusTree& operator=(const BPlusTree&) = delete;

    Node* getRoot() const { return root; }
    int size() const { return root->subtree_size; }

    void insert(const KeyType& key, const ValueType& value) {
        KeyType upKey{};
        if (Node* right = insertInto(root, key, value, upKey)) {
            Node* newRoot = new Node(false);
            newRoot->keys.push_back(upKey);
            newRoot->children = {root, right};
            updateSize(newRoot);
            root = newRoot;
        }
    }

    // Removes all values associated with a key.
    void remove(const KeyType& key) { removeIf(key, nullptr); }

    // Removes one occurrence of a (key, value) pair.
    void remove(const KeyType& key, const ValueType& value) { removeIf(key, &value); }

    // Returns the first value of a key, or a default value if it is absent.
    ValueType search(const KeyType& key) const {
        const std::vector<ValueType>* all = searchAll(key);
        return all ? all->front() : ValueType();
    }

    // Returns the values of a key, or nullptr if it is absent.
    const std::vector<ValueType>* searchAll(const KeyType& key) const {
        const Node* leaf = findLeaf(key);
        size_t i = lowerIndex(leaf, key);
        return i < leaf->keys.size() && leaf->keys[i] == key ? &leaf->values[i] : nullptr;
    }

    // Number of values whose key is <= x.
    int countLessOrEqual(const KeyType& x) const { return countBelow(x, true); }

    // Number of values whose key is < x.
    int countLess(const KeyType& x) const { return countBelow(x, false); }

    // Number of values whose key is in [Smin, Smax].
    int countInRange(const KeyType& Smin, const KeyType& Smax) const {
        return Smax < Smin ? 0 : countLessOrEqual(Smax) - countLess(Smin);
    }

    // Calls fn(value) for every value whose key is in [Smin, Smax], in key order.
    template <typename Fn>
    void forEachInRange(const KeyType& Smin, const KeyType& Smax, Fn fn) const {
        const Node* leaf = findLeaf(Smin);
        size_t i = lowerIndex(leaf, Smin);
        for (; leaf; leaf = leaf->next, i = 0) {
            for (; i < leaf->keys.size(); i++) {
                if (Smax < leaf->keys[i]) return;
                for (const ValueType& v : leaf->values[i]) fn(v);
            }
        }
    }

    std::vector<ValueType> rangeQuery(const KeyType& Smin, const KeyType& Smax) const {
        std::vector<ValueType> results;
        results.reserve(countInRange(Smin, Smax));
        forEachInRange(Smin, Smax, [&](const ValueType& v) { results.push_back(v); });
        return results;
    }

    void traverse() const {
        const Node* leaf = root;
        while (!leaf->isLeaf) leaf = leaf->children.front();
        for (; leaf; leaf = leaf->next) {
            for (size_t i = 0; i < leaf->keys.size(); i++) {
                std::cout << leaf->keys[i] << ":[";
                for (size_t j = 0; j < leaf->values[i].size(); j++) {
                    std::cout << (j ? ", " : "") << leaf->values[i][j];
                }
                std::cout << "] ";
            }
        }
        std::cout << std::endl;
    }

private:
    Node* root;
    int order;

    int minKeys() const { return (order - 1) / 2; }

    // Keys equal to a separator live in the child on its right.
    static size_t childIndex(const Node* node, const KeyType& key) {
        return std::upper_bound(node->keys.begin(), node->keys.end(), key) - node->keys.begin();
    }
    static size_t lowerIndex(const Node* node, const KeyType& key) {
        return std::lower_bound(node->keys.begin(), node->keys.end(), key) - node->keys.begin();
    }
    const Node* findLeaf(const KeyType& key) const {
        const Node* node = root;
        while (!node->isLeaf) node = node->children[childIndex(node, key)];
        return node;
    }

    static void updateSize(Node* node) {
        int n = 0;
        if (node->isLeaf) {
            for (const auto& v : node->values) n += (int)v.size();
        } else {
            for (const Node* c : node->children) n += c->subtree_size;
        }
        node->subtree_size = n;
    }

    int countBelow(const KeyType& x, bool inclusive) const {
        int count = 0;
        const Node* node = root;
        while (!node->isLeaf) {
            size_t i = childIndex(node, x);
            for (size_t c = 0; c < i; c++) count += node->children[c]->subtree_size;
            node = node->children[i];
        }
        size_t end = inclusive ? childIndex(node, x) : lowerIndex(node, x);
        for (size_t i = 0; i < end; i++) count += (int)node->values[i].size();
        return count;
    }

    // Inserts below node. If node splits, returns the new right sibling and
    // sets upKey to the separator between the two.
    Node* insertInto(Node* node, const KeyType& key, const ValueType& value, KeyType& upKey) {
        if (node->isLeaf) {
            size_t i = lowerIndex(node, key);
            if (i < node->keys.size() && node->keys[i] == key) {
                node->values[i].push_back(value);
            } else {
                node->keys.insert(node->keys.begin() + i, key);
                node->values.insert(node->values.begin() + i, std::vector<ValueType>{value});
            }
        } else {
            size_t i = childIndex(node, key);
            KeyType childKey{};
            if (Node* right = insertInto(node->children[i], key, value, childKey)) {
                node->keys.insert(node->keys.begin() + i, childKey);
                node->children.insert(node->children.begin() + i + 1, right);
            }
        }
        node->subtree_size++;
        return (int)node->keys.size() >= order ? split(node, upKey) : nullptr;
    }

    Node* split(Node* node, KeyType& upKey) {
        Node* right = new Node(node->isLeaf);
        if (node->isLeaf) {
            int mid = (order + 1) / 2;
            right->keys.assign(node->keys.begin() + mid, node->keys.end());
            right->values.assign(std::make_move_iterator(node->values.begin() + mid),
                                 std::make_move_iterator(node->values.end()));
            node->keys.resize(mid);
            node->values.resize(mid);
            right->next = node->next;
            node->next = right;
            upKey = right->keys.front();
        } else {
            int mid = order / 2;
            upKey = node->keys[mid];
            right->keys.assign(node->keys.begin() + mid + 1, node->keys.end());
            right->children.assign(node->children.begin() + mid + 1, node->children.end());
            node->keys.resize(mid);
            node->children.resize(mid + 1);
        }
        updateSize(right);
        node->subtree_size -= right->subtree_size;
        return right;
    }

    void removeIf(const KeyType& key, const ValueType* value) {
        removeFrom(root, key, value);
        if (!root->isLeaf && root->keys.empty()) {
            Node* child = root->children.front();
            root->children.clear();
            delete root;
            root = child;
        }
    }

    // Removes from below node and returns the number of values removed.
    int removeFrom(Node* node, const KeyType& key, const ValueType* value) {
        int removed = 0;
        if (node->isLeaf) {
            size_t i = lowerIndex(node, key);
            if (i == node->keys.size() || !(node->keys[i] == key)) return 0;
            auto& vals = node->values[i];
            if (value) {
                auto it = std::find(vals.begin(), vals.end(), *value);
                if (it == vals.end()) return 0;
                vals.erase(it);
                removed = 1;
            } else {
                removed = (int)vals.size();
                vals.clear();
            }
            if (vals.empty()) {
                node->keys.erase(node->keys.begin() + i);
                node->values.erase(node->values.begin() + i);
            }
        } else {
            size_t i = childIndex(node, key);
            removed = removeFrom(node->children[i], key, value);
            if ((int)node->children[i]->keys.size() < minKeys()) rebalance(node, (int)i);
        }
        node->subtree_size -= removed;
        return removed;
    }

    // Refills children[i] of parent from a sibling, or merges it with one.
    void rebalance(Node* parent, int i) {
        auto canLend = [&](int c) {
            return c >= 0 && c < (int)parent->children.size() && (int)parent->children[c]->keys.size() > minKeys();
        };
        if (canLend(i - 1)) {
            Node *left = parent->children[i - 1], *node = parent->children[i];
            if (node->isLeaf) {
                node->keys.insert(node->keys.begin(), left->keys.back());
                node->values.insert(node->values.begin(), std::move(left->values.back()));
                left->values.pop_back();
                parent->keys[i - 1] = node->keys.front();
            } else {
                node->keys.insert(node->keys.begin(), parent->keys[i - 1]);
                node->children.insert(node->children.begin(), left->children.back());
                left->children.pop_back();
                parent->keys[i - 1] = left->keys.back();
            }
            left->keys.pop_back();
            updateSize(left);
            updateSize(node);
        } else if (canLend(i + 1)) {
            Node *node = parent->children[i], *right = parent->children[i + 1];
            if (node->isLeaf) {
                node->keys.push_back(right->keys.front());
                node->values.push_back(std::move(right->values.front()));
                right->values.erase(right->values.begin());
                right->keys.erase(right->keys.begin());
                parent->keys[i] = right->keys.front();
            } else {
                node->keys.push_back(parent->keys[i]);
                node->children.push_back(right->children.front());
                right->children.erase(right->children.begin());
                parent->keys[i] = right->keys.front();
                right->keys.erase(right->keys.begin());
            }
            updateSize(node);
            updateSize(right);
        } else {
            int l = i > 0 ? i - 1 : i;
            Node *left = parent->children[l], *right = parent->children[l + 1];
            if (left->isLeaf) {
                left->next = right->next;
                std::move(right->values.begin(), right->values.end(), std::back_inserter(left->values));
            } else {
                left->keys.push_back(parent->keys[l]);
                left->children.insert(left->children.end(), right->children.begin(), right->children.end());
                right->children.clear();
            }
            left->keys.insert(left->keys.end(), right->keys.begin(), right->keys.end());
            updateSize(left);
            parent->keys.erase(parent->keys.begin() + l);
            parent->children.erase(parent->children.begin() + l + 1);
            delete right;
        }
    }
};

#endif // BPLUSTREE4_H
