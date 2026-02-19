#pragma once

#include <cstddef>
#include <cstdlib>
#include <vector>
#include <new>

namespace ordbook {

// A simple block-based object pool with an intrusive free list.
// Zero-allocation steady-state: allocate() and deallocate() are O(1).
template <typename T, size_t BlockSize = 4096>
class ObjectPool {
    struct FreeNode {
        FreeNode* next;
    };

    static_assert(sizeof(T) >= sizeof(FreeNode),
        "Object must be at least pointer-sized for intrusive free list");
    static_assert(alignof(T) >= alignof(FreeNode),
        "Object alignment must accommodate free list node");

    std::vector<void*> blocks_;
    FreeNode* free_list_ = nullptr;

    void allocateBlock() {
        size_t alloc_size = BlockSize * sizeof(T);
        void* block = std::aligned_alloc(alignof(T), alloc_size);
        if (!block) throw std::bad_alloc();
        blocks_.push_back(block);

        char* raw = static_cast<char*>(block);
        for (size_t i = 0; i < BlockSize; ++i) {
            auto* node = reinterpret_cast<FreeNode*>(raw + i * sizeof(T));
            node->next = free_list_;
            free_list_ = node;
        }
    }

public:
    explicit ObjectPool(size_t initial_capacity = BlockSize) {
        size_t num_blocks = (initial_capacity + BlockSize - 1) / BlockSize;
        if (num_blocks == 0) num_blocks = 1;
        for (size_t i = 0; i < num_blocks; ++i) {
            allocateBlock();
        }
    }

    ~ObjectPool() {
        for (void* b : blocks_) {
            std::free(b);
        }
    }

    ObjectPool(const ObjectPool&) = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;

    T* allocate() {
        if (!free_list_) {
            allocateBlock();
        }
        FreeNode* node = free_list_;
        free_list_ = node->next;
        return reinterpret_cast<T*>(node);
    }

    void deallocate(T* ptr) {
        auto* node = reinterpret_cast<FreeNode*>(ptr);
        node->next = free_list_;
        free_list_ = node;
    }
};

} // namespace ordbook
