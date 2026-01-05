# High-Performance Memory Manager (C++)

A custom memory allocator that manages memory blocks instead of relying on the default `malloc/free` path.

## What it demonstrates

- Manual memory management on a fixed backing store
- Fixed-size allocations (size classes) + variable-size allocations
- Free lists and block splitting/coalescing
- Fragmentation handling (best-fit free list + coalescing)
- Performance comparison vs standard allocator (`new/delete`)
- Optional thread-safety via a single allocator mutex

## Build & Run

```bash
cmake -S . -B build
cmake --build build -j
./build/hpmm_bench --help

# Example benchmark
./build/hpmm_bench --seconds 3 --threads 4 --allocs 200000
```

## Design (short)

- Backing memory is a single contiguous buffer.
- Variable-size allocations are served from a doubly-linked free list of blocks.
  - Blocks are split on allocation and coalesced on free.
- Small allocations (<= 256 bytes) can be routed through size-class pools (free lists per class).

This is a learning allocator (not production hardened), but it’s interview-friendly and easy to reason about.
