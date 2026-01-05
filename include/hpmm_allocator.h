#pragma once

#include <cstddef>
#include <cstdint>

namespace hpmm {

struct AllocatorConfig {
    std::size_t backing_bytes = 64 * 1024 * 1024; // 64 MiB
    bool thread_safe = true;
};

class Allocator {
public:
    explicit Allocator(const AllocatorConfig& cfg = {});
    ~Allocator();

    Allocator(const Allocator&) = delete;
    Allocator& operator=(const Allocator&) = delete;

    void* alloc(std::size_t n);
    void free(void* p);

    // Stats
    std::size_t backing_bytes() const;
    std::size_t bytes_in_use() const;
    std::size_t bytes_free() const;
    std::size_t free_blocks() const;

private:
    struct Block;

    void* alloc_small(std::size_t n);
    void* alloc_large(std::size_t n);
    void free_small(void* p);
    void free_large(void* p);

    void lock();
    void unlock();

    AllocatorConfig cfg_;
    std::uint8_t* backing_ = nullptr;

    // size-class pools for <= 256 bytes
    static constexpr std::size_t kSmallMax = 256;
    static constexpr std::size_t kClassStep = 16;
    static constexpr std::size_t kClasses = kSmallMax / kClassStep;

    void* small_free_[kClasses] = {nullptr};

    // large allocator free list
    Block* free_head_ = nullptr;

    std::size_t in_use_ = 0;

    // thread-safety (single global lock for allocator)
    void* mutex_ = nullptr;
};

} // namespace hpmm
