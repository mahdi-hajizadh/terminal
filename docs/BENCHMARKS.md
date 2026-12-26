# Benchmarks (`v0.6.0`)

All measurements below were captured on Release (`-O2 -DNDEBUG`) binaries built in `build-release/`.

## Environment

- **CPU:** 13th Gen Intel(R) Core(TM) i9-13900H (`x86_64`)
- **Compiler:** GCC 15.2.0 (`Ubuntu 15.2.0-16ubuntu1`), `-O2 -DNDEBUG`
- **Assembler:** NASM 3.01 (`elf64`)
- **Build:** `cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG"`

## End-to-End Engine Throughput (`./build-release/bench_throughput`)

Measured with `CLOCK_MONOTONIC` (warm-up + timed runs in 64 KiB chunks, `volatile` sink to prevent dead-code elimination) on a `120x40` terminal engine (`termcore`).

| Workload | Size | Elapsed | Throughput / Split |
| --- | ---: | ---: | ---: |
| Plain ASCII (`terminal_feed`, 120x40) | 50 MiB | 606.79 ms | 82.4 MiB/s |
| Dense SGR 256 / TrueColor ANSI | 20 MiB | 161.49 ms | 123.8 MiB/s |
| Heavy scroll (`yes`, 10k scrollback) | 20 MiB | 2429.32 ms | 8.2 MiB/s |
| Mixed Persian+EN UTF-8 + `bidi_analyze_line_ex` | 10 MiB | 146.63 ms | 68.2 MiB/s |
| 10k-line reflow (`120->80->120`, avg 5x) | 10,000 lines | 11.79 ms | 5.88 / 5.91 ms |

## SSE2 ASCII Scanner Microbenchmark (`./build-release/bench_scan`)

Compares `terminal_scan_ascii` (`src/assembly/scan.asm`, SSE2) against a `noinline` scalar C `-O2` reference across lengths `8..65536` bytes.

| Case | Scanned (B) | C `-O2` (ns) | ASM (ns) | C (GB/s) | ASM (GB/s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `short-8 (all)` | 8 | 4.75 | 2.51 | 1.68 | 3.19 | 1.89x |
| `short-15 (all)` | 15 | 3.45 | 3.46 | 4.35 | 4.34 | 1.00x |
| `vec-16 (all)` | 16 | 3.55 | 1.05 | 4.51 | 15.29 | **3.39x** |
| `mixed-32 (ESC@24)` | 24 | 5.25 | 1.38 | 4.57 | 17.35 | **3.80x** |
| `line-80 (all)` | 80 | 22.85 | 3.20 | 3.50 | 25.01 | **7.14x** |
| `run-256 (all)` | 256 | 58.28 | 9.49 | 4.39 | 26.97 | **6.14x** |
| `run-1024 (all)` | 1024 | 210.87 | 37.20 | 4.86 | 27.53 | **5.67x** |
| `run-4096 (all)` | 4096 | 839.32 | 124.02 | 4.88 | 33.03 | **6.77x** |
| `run-65536 (all)` | 65536 | 13011.13 | 2033.89 | 5.04 | 32.22 | **6.40x** |
| `esc-at-0 (len=256)` | 0 | 0.49 | 0.94 | 0.00 | 0.00 | 0.53x |

## Reproducing

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG"
cmake --build build-release --target bench_throughput bench_scan
./build-release/bench_throughput
./build-release/bench_scan
```

See [docs/ABI.md](ABI.md) for the `terminal_scan_ascii` algorithm and System V AMD64 / syscall ABI notes.
