# x86-64 Assembly & ABI Notes

## Overview

`terminal` includes two narrow NASM (`elf64`) modules declared in [asm.h](../include/terminal/asm.h):

- `src/assembly/syscall.asm`: minimal raw Linux x86-64 syscall wrappers (`terminal_write`, `terminal_read`) for learning the syscall ABI and smoke testing. Production PTY I/O uses libc so sanitizers (ASan/UBSan) can inspect memory accesses.
- `src/assembly/scan.asm`: SSE2 scanner (`terminal_scan_ascii`) returning the count of leading printable ASCII bytes in `[0x20, 0x7E]`. Used on the parser `GROUND` hot path.

Both files declare:

```nasm
section .note.GNU-stack noalloc noexec nowrite progbits
```

so the linker marks the stack `RW` (non-executable) rather than `RWE`. Verified via:

```text
$ readelf -lW build/test_asm | grep GNU_STACK
  GNU_STACK      0x000000 0x0000000000000000 0x0000000000000000 0x000000 0x000000 RW  0x10
```

## Calling Conventions

### System V AMD64 (function calls)

| Argument / Return | Register |
|---|---|
| 1st integer/pointer arg | `rdi` |
| 2nd integer/pointer arg | `rsi` |
| 3rd integer/pointer arg | `rdx` |
| Return value | `rax` |
| Caller-saved (clobbered) | `rax`, `rcx`, `rdx`, `rsi`, `rdi`, `r8`–`r11`, `xmm0`–`xmm15` |
| Callee-saved (preserved) | `rbx`, `rbp`, `r12`–`r15` |

Neither module modifies callee-saved registers or touches the stack frame.

### Linux x86-64 Syscall ABI

| Syscall field | Register |
|---|---|
| Syscall number | `rax` (`SYS_read = 0`, `SYS_write = 1`) |
| Arg 1 (`fd`) | `rdi` |
| Arg 2 (`buffer`) | `rsi` |
| Arg 3 (`length`) | `rdx` |
| Clobbered by `syscall` | `rcx`, `r11` |
| Return value | `rax` (`>= 0` bytes transferred, or `-errno`) |

Because the first three arguments already arrive in `rdi`, `rsi`, and `rdx`, the wrappers only load `eax` and invoke `syscall`. They do **not** update `errno` and do **not** retry on `EINTR`.

## `terminal_scan_ascii` Algorithm

1. Inputs with `length < 16` skip vector setup and enter the scalar `.tail` loop immediately (avoids unnecessary `movdqa`/`movdqu` setup and prevents reading past short buffers).
2. For 16-byte chunks:
   - `movdqu xmm0, [rdi + rax]` loads 16 unaligned bytes.
   - `pcmpgtb xmm0, xmm1` (`xmm1 = 0x1F`) performs a **signed** byte compare: bytes in `[0x20, 0x7F]` become `0xFF`; control bytes `[0x00, 0x1F]` and high bytes `[0x80, 0xFF]` (negative in two's complement) become `0x00`.
   - `pcmpeqb xmm3, xmm2` (`xmm2 = 0x7F`) marks `DEL` (`0x7F`) bytes.
   - `pandn xmm3, xmm0` computes `(~is_del) & (signed_gt_0x1F)`, matching exactly `[0x20, 0x7E]`.
   - `pmovmskb edx, xmm3; xor edx, 0xFFFF` yields a bitmask of non-matching lanes; `bsf` finds the first mismatch.
3. Remaining `< 16` bytes are handled by `.tail` using unsigned range check `(uint8_t)(b - 0x20) <= 0x5E`.

Note: ASan and UBSan do not instrument assembly instructions. Correctness is verified by `tests/test_asm.c` across NULL/empty input, all 16 byte alignments, lengths 0–64, boundary bytes `{0x00, 0x1F, 0x20, 0x7E, 0x7F, 0x80, 0xFF}`, multi-hit vectors, and 20,000 randomized buffers.

## Benchmark (`-O2` Release)

Measured with `tests/bench_scan.c` built in `build-bench/`:

- **CPU:** 13th Gen Intel(R) Core(TM) i9-13900H (`x86_64`)
- **Compiler:** GCC 15.2.0 (`-O2 -DNDEBUG`), NASM 3.01
- **Method:** `clock_gettime(CLOCK_MONOTONIC)`, compiler barrier preventing pure-call hoisting, `scan_c_ref` marked `noinline` for a fair call-overhead comparison; both implementations verified to produce identical accumulated counts.

| Case | Scanned (B) | C `-O2` (ns) | SSE2 ASM (ns) | C (GB/s) | ASM (GB/s) | Speedup |
|---|---:|---:|---:|---:|---:|---:|
| `short-8 (all)` | 8 | 2.25 | 2.50 | 3.56 | 3.20 | 0.90x |
| `short-15 (all)` | 15 | 3.59 | 4.08 | 4.17 | 3.67 | 0.88x |
| `vec-16 (all)` | 16 | 4.05 | 1.14 | 3.95 | 14.06 | **3.56x** |
| `mixed-32 (ESC@24)` | 24 | 5.60 | 1.43 | 4.29 | 16.84 | **3.93x** |
| `line-80 (all)` | 80 | 25.67 | 3.21 | 3.12 | 24.93 | **8.00x** |
| `run-256 (all)` | 256 | 65.60 | 9.29 | 3.90 | 27.56 | **7.06x** |
| `run-1024 (all)` | 1024 | 228.57 | 43.29 | 4.48 | 23.65 | **5.28x** |
| `run-4096 (all)` | 4096 | 979.12 | 153.03 | 4.18 | 26.77 | **6.40x** |
| `run-65536 (all)` | 65536 | 15047.85 | 2150.67 | 4.36 | 30.47 | **7.00x** |
| `esc-at-0 (len=256)` | 0 | 0.52 | 0.98 | 0.00 | 0.00 | 0.53x |

### Takeaway

For runs `>= 16` bytes, SSE2 delivers **3.5x–8.0x** higher throughput (~14–30 GB/s vs ~3.1–4.5 GB/s scalar C at `-O2`). Below 16 bytes or when the very first byte is non-printable (`ESC` at offset 0), scalar C is slightly faster (~0.5–1.9x) due to constant SSE2 setup/mask overhead. On realistic terminal streams dominated by text runs (such as `cat`, `ls`, `yes`, or log output), `terminal_scan_ascii` is a clear win.
