#include "hpmm_allocator.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <new>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace hpmm {

namespace {

static std::size_t align_up(std::size_t n, std::size_t a) {
    return (n + (a - 1)) & ~(a - 1);
}

static std::size_t class_index(std::size_t n) {
    // 1..256 -> 0..15 for step=16
    std::size_t rounded = align_up(n, Allocator::kClassStep);
    return (rounded / Allocator::kClassStep) - 1;
}

} // namespace

struct Allocator::Block {
    std::size_t size; // payload bytes in this block
    bool free;
    Block* prev;
    Block* next;
};

static constexpr std::size_t kAlign = alignof(std::max_align_t);
static constexpr std::size_t kBlockOverhead = align_up(sizeof(Allocator::Block), kAlign);

Allocator::Allocator(const AllocatorConfig& cfg) : cfg_(cfg) {
    backing_ = static_cast<std::uint8_t*>(::operator new(cfg_.backing_bytes, std::nothrow));
    if (!backing_) {
        throw std::bad_alloc();
    }

#if defined(_WIN32)
    if (cfg_.thread_safe) {
        auto* cs = new CRITICAL_SECTION();
        InitializeCriticalSection(cs);
        mutex_ = cs;
    }
#else
    if (cfg_.thread_safe) {
        auto* m = new pthread_mutex_t();
        pthread_mutex_init(m, nullptr);
        mutex_ = m;
    }
#endif

    // Initialize one big free block after the allocator header.
    auto* b = reinterpret_cast<Block*>(backing_);
    b->size = cfg_.backing_bytes - kBlockOverhead;
    b->free = true;
    b->prev = nullptr;
    b->next = nullptr;
    free_head_ = b;
}

Allocator::~Allocator() {
#if defined(_WIN32)
    if (mutex_) {
        auto* cs = static_cast<CRITICAL_SECTION*>(mutex_);
        DeleteCriticalSection(cs);
        delete cs;
    }
#else
    if (mutex_) {
        auto* m = static_cast<pthread_mutex_t*>(mutex_);
        pthread_mutex_destroy(m);
        delete m;
    }
#endif
    ::operator delete(backing_);
}

void Allocator::lock() {
    if (!cfg_.thread_safe || !mutex_) return;
#if defined(_WIN32)
    EnterCriticalSection(static_cast<CRITICAL_SECTION*>(mutex_));
#else
    pthread_mutex_lock(static_cast<pthread_mutex_t*>(mutex_));
#endif
}

void Allocator::unlock() {
    if (!cfg_.thread_safe || !mutex_) return;
#if defined(_WIN32)
    LeaveCriticalSection(static_cast<CRITICAL_SECTION*>(mutex_));
#else
    pthread_mutex_unlock(static_cast<pthread_mutex_t*>(mutex_));
#endif
}

void* Allocator::alloc(std::size_t n) {
    if (n == 0) return nullptr;
    n = align_up(n, kAlign);

    lock();
    void* p = (n <= kSmallMax) ? alloc_small(n) : alloc_large(n);
    unlock();
    return p;
}

void Allocator::free(void* p) {
    if (!p) return;
    lock();

    // Small allocations store a tiny header (1 byte) right before returned pointer
    // indicating size class. Large allocations have a Block header.
    auto* tag = static_cast<std::uint8_t*>(p) - 1;
    if (*tag != 0xFF) {
        free_small(p);
    } else {
        free_large(p);
    }

    unlock();
}

void* Allocator::alloc_small(std::size_t n) {
    const std::size_t idx = class_index(n);
    if (idx >= kClasses) {
        return alloc_large(n);
    }

    void* head = small_free_[idx];
    if (head) {
        // pop from freelist
        void* next = *static_cast<void**>(head);
        small_free_[idx] = next;
        in_use_ += (idx + 1) * kClassStep;
        return static_cast<std::uint8_t*>(head) + 1;
    }

    // carve a chunk from the large allocator
    const std::size_t payload = (idx + 1) * kClassStep;
    // small layout: [classTag][payload]
    std::size_t total = 1 + payload;
    auto* raw = static_cast<std::uint8_t*>(alloc_large(total));
    if (!raw) return nullptr;
    raw[0] = static_cast<std::uint8_t>(idx);
    // alloc_large marks raw[0] as 0xFF for large, so overwrite for small
    in_use_ += payload;
    return raw + 1;
}

static Allocator::Block* block_from_payload(void* payload) {
    auto* p = static_cast<std::uint8_t*>(payload);
    return reinterpret_cast<Allocator::Block*>(p - kBlockOverhead);
}

static void* payload_from_block(Allocator::Block* b) {
    auto* p = reinterpret_cast<std::uint8_t*>(b);
    return p + kBlockOverhead;
}

static Allocator::Block* next_block(Allocator::Block* b) {
    auto* p = reinterpret_cast<std::uint8_t*>(b);
    return reinterpret_cast<Allocator::Block*>(p + kBlockOverhead + b->size);
}

void* Allocator::alloc_large(std::size_t n) {
    n = align_up(n, kAlign);

    // Best-fit search
    Block* best = nullptr;
    for (Block* b = free_head_; b; b = b->next) {
        if (!b->free) continue;
        if (b->size < n) continue;
        if (!best || b->size < best->size) {
            best = b;
            if (best->size == n) break;
        }
    }

    if (!best) {
        return nullptr;
    }

    // Split if enough room for another block
    const std::size_t remaining = (best->size > n) ? (best->size - n) : 0;
    if (remaining > (kBlockOverhead + kAlign)) {
        // create new free block after allocated payload
        auto* newb = reinterpret_cast<Block*>(
            reinterpret_cast<std::uint8_t*>(payload_from_block(best)) + n);
        newb = reinterpret_cast<Block*>(reinterpret_cast<std::uint8_t*>(newb));

        newb->size = remaining - kBlockOverhead;
        newb->free = true;

        // wire list: replace best with newb in free list, and keep best as allocated
        newb->prev = best->prev;
        newb->next = best->next;
        if (newb->prev) newb->prev->next = newb;
        if (newb->next) newb->next->prev = newb;
        if (free_head_ == best) free_head_ = newb;

        best->size = n;
        best->prev = nullptr;
        best->next = nullptr;
    } else {
        // remove best from free list
        if (best->prev) best->prev->next = best->next;
        if (best->next) best->next->prev = best->prev;
        if (free_head_ == best) free_head_ = best->next;
        best->prev = nullptr;
        best->next = nullptr;
    }

    best->free = false;

    // Mark large allocation with tag 0xFF just before returned pointer.
    auto* payload = static_cast<std::uint8_t*>(payload_from_block(best));
    payload[0] = 0xFF;
    in_use_ += best->size;
    return payload + 1;
}

void Allocator::free_small(void* p) {
    auto* payload = static_cast<std::uint8_t*>(p);
    std::uint8_t idx = *(payload - 1);
    if (idx >= kClasses) {
        return;
    }

    // push onto freelist
    void* node = payload - 1;
    *static_cast<void**>(node) = small_free_[idx];
    small_free_[idx] = node;

    in_use_ -= (idx + 1) * kClassStep;
}

static Allocator::Block* coalesce_with_next(Allocator::Block* b, std::uint8_t* backing, std::size_t backing_bytes) {
    auto* nb = next_block(b);
    auto* nb_ptr = reinterpret_cast<std::uint8_t*>(nb);
    auto* end = backing + backing_bytes;
    if (nb_ptr + sizeof(Allocator::Block) >= end) {
        return b;
    }

    // Validate that nb is within buffer
    if (nb_ptr < backing || nb_ptr >= end) {
        return b;
    }

    if (!nb->free) {
        return b;
    }

    // remove nb from free list wiring will be handled outside; just merge sizes
    b->size = b->size + kBlockOverhead + nb->size;
    return b;
}

void Allocator::free_large(void* p) {
    auto* payload = static_cast<std::uint8_t*>(p);
    // p points to payload+1 (because we stored tag). Recover block from (payload-1).
    auto* b = block_from_payload(payload - 1);
    if (b->free) {
        return;
    }

    b->free = true;
    in_use_ -= b->size;

    // Coalesce with immediate next block if possible.
    (void)coalesce_with_next(b, backing_, cfg_.backing_bytes);

    // Insert back into free list head (unordered free list)
    b->prev = nullptr;
    b->next = free_head_;
    if (free_head_) {
        free_head_->prev = b;
    }
    free_head_ = b;
}

std::size_t Allocator::backing_bytes() const { return cfg_.backing_bytes; }
std::size_t Allocator::bytes_in_use() const { return in_use_; }

std::size_t Allocator::bytes_free() const {
    std::size_t free_bytes = 0;
    for (Block* b = free_head_; b; b = b->next) {
        if (b->free) free_bytes += b->size;
    }
    return free_bytes;
}

std::size_t Allocator::free_blocks() const {
    std::size_t n = 0;
    for (Block* b = free_head_; b; b = b->next) {
        if (b->free) n++;
    }
    return n;
}

} // namespace hpmm
