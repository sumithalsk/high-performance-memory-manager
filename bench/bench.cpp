#include "hpmm_allocator.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

struct Args {
    int seconds = 3;
    int threads = 4;
    int allocs = 200000;
    int max_size = 2048;
    bool use_custom = true;
};

static Args parse(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; i++) {
        std::string s = argv[i];
        if (s == "--help") {
            std::printf("Usage: hpmm_bench [--seconds N] [--threads N] [--allocs N] [--max-size N] [--stdlib]\n");
            std::exit(0);
        }
        if (s == "--seconds" && i + 1 < argc) a.seconds = std::atoi(argv[++i]);
        else if (s == "--threads" && i + 1 < argc) a.threads = std::atoi(argv[++i]);
        else if (s == "--allocs" && i + 1 < argc) a.allocs = std::atoi(argv[++i]);
        else if (s == "--max-size" && i + 1 < argc) a.max_size = std::atoi(argv[++i]);
        else if (s == "--stdlib") a.use_custom = false;
    }
    return a;
}

int main(int argc, char** argv) {
    Args args = parse(argc, argv);

    hpmm::Allocator alloc({.backing_bytes = 128ull * 1024 * 1024, .thread_safe = true});

    std::atomic<bool> stop{false};
    std::atomic<unsigned long long> ops{0};

    auto worker = [&](int tid) {
        std::mt19937 rng(1234u + (unsigned)tid);
        std::uniform_int_distribution<int> size_dist(1, args.max_size);

        std::vector<void*> ptrs;
        ptrs.reserve(1024);

        while (!stop.load(std::memory_order_relaxed)) {
            ptrs.clear();
            int n = args.allocs / args.threads;
            for (int i = 0; i < n; i++) {
                int sz = size_dist(rng);
                void* p = nullptr;
                if (args.use_custom) {
                    p = alloc.alloc((std::size_t)sz);
                } else {
                    // 1-byte tag to match custom allocator contract (not required for stdlib)
                    p = std::malloc((std::size_t)sz);
                }
                if (!p) break;
                std::memset(p, 0xA5, (std::size_t)std::min(sz, 64));
                ptrs.push_back(p);
            }

            for (void* p : ptrs) {
                if (args.use_custom) alloc.free(p);
                else std::free(p);
            }

            ops.fetch_add((unsigned long long)ptrs.size(), std::memory_order_relaxed);
        }
    };

    std::vector<std::thread> threads;
    threads.reserve((std::size_t)args.threads);

    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < args.threads; i++) threads.emplace_back(worker, i);

    std::this_thread::sleep_for(std::chrono::seconds(args.seconds));
    stop.store(true);
    for (auto& t : threads) t.join();

    auto t1 = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(t1 - t0).count();

    std::printf("allocator=%s\n", args.use_custom ? "custom" : "stdlib");
    std::printf("threads=%d seconds=%d max_size=%d\n", args.threads, args.seconds, args.max_size);
    std::printf("ops=%llu ops/s=%.0f\n", (unsigned long long)ops.load(), ops.load() / secs);
    if (args.use_custom) {
        std::printf("in_use=%zu free=%zu free_blocks=%zu\n", alloc.bytes_in_use(), alloc.bytes_free(), alloc.free_blocks());
    }

    return 0;
}
