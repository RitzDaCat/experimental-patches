# scx_cake nightly: experimental build identity

This folder adds only the identity patch for the public `scx_cake-nightly`
branch (`1.4.6`), so a build names itself experimental.

Base: branch `RitzDaCat/scx_cake-nightly` of
[RitzDaCat/scx](https://github.com/RitzDaCat/scx), pinned at commit
`2b867d9ceeb90590da58a615c2f7824d7108a25a` in `base.json`. That was the branch
head on 2026-12-07. The helper checks the pinned Cargo manifest and lockfile
hashes; refresh the pin and the hashes when the branch moves.

License: GPL-2.0-only, the same as `scx_cake`.

This nightly reports Cake `1.4.6` (tracking post-1.4.3 scheduler work). The
Arch / CachyOS release source, Cake `1.4.3` in `scx-scheds 1.1.5`, has its own
[identity series](../v1.4.3/). Both `1.4.3` and `nightly` (`1.4.6`) carry the
same kernel Patch 1 and Patch 4 consumers; neither consumes kernel Patch 2.

## One build, any kernel

`scx_cake` looks up each kernel feature by name once at start and falls back
when it is missing. The answer is a read-only constant, so the BPF verifier
drops the unused path: no runtime check and no cost on a stock kernel.

| Kernel patch | Cake detects | Without it / flags |
| --- | --- | --- |
| 1 native bitops | `bpf_ctz64` and `bpf_popcnt64` kfuncs, CPU `BMI1` and `POPCNT` | falls back to portable builtins; `--portable-bitops` / `--native-bitops` override |
| 2 lean idle | Not used by `scx_cake >= 1.4.1` (replaced by Cake's private BPF idle word, clearing `SCX_OPS_KEEP_BUILTIN_IDLE` on <=64-CPU hosts; `--lean-idle` was removed in 1.4.1) | n/a |
| 3 direct DSQ index | nothing; the change is inside the kernel | hash lookup (`sched_ext.dsq_direct=0` compares) |
| 4 wake signals | `SCX_OPS_WAKE_SIGNAL` in BTF, `scx_bpf_task_wake_signal_v1`, and `scx_bpf_cpu_irq_ns_v1` | `--kernel-signals` defaults to `off`; pass `observe` or `on` (with optional `--signal-report <NEW_CSV>`) |

The kernel patches live per CachyOS minor release in
`kernel/sched-ext/cachyos-<minor>/` and for TJ development in
`kernel/sched-ext-tj/`. This scheduler patch is the same for all of them.

## Build and test

From a fresh checkout of the base, at the root of this collection:

```bash
scripts/apply.sh scheduler/scx-cake/nightly /path/to/scx --check
scripts/apply.sh scheduler/scx-cake/nightly /path/to/scx
cd /path/to/scx
cargo build --locked --release -p scx_cake
./target/release/scx_cake --version   # scx_cake 1.4.6-exp ...
```

Default startup does not print `Native bitops` or `Kernel signals` in Cake
>= 1.4.1; pass `-v` / `--verbose` to log detected kernel features. On a patched
kernel, native bitops are enabled by default (`--portable-bitops` gives the
comparison arm), while wake signals default to `off` (`--kernel-signals observe`
or `on` enables them).

## Test history

| Date | Check | Result |
| --- | --- | --- |
| 2026-12-07 | apply | applies with no fuzz to 2b867d9ceeb9; Cargo manifest and lockfile both report `1.4.6-exp`; not rebuilt or loaded |
| 2026-12-03 | apply | applies with no fuzz to 173f6b3d22fc; Cargo manifest and lockfile both report `1.4.5-exp`; not rebuilt or loaded |
| 2026-11-02 | apply, build | applies with no fuzz to ff4212ae14a3; the locked release build works and --version prints scx_cake 1.3.0-exp; not loaded |
| 2026-10-22 | apply | applies with no fuzz to 4b6d2c4240a5; pristine hashes unchanged; not rebuilt or loaded |
| 2026-10-13 | apply, build | applies to fe076988f; the locked release build works and --version prints scx_cake 1.2.1-exp; not loaded |
