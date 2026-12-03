# scx_cake 1.4.3: Arch / CachyOS release source

Identity patch for scx_cake 1.4.3 in scx-scheds 1.1.5, the current Arch / CachyOS
release checked on 2026-12-03. Source: public
[scx v1.1.5](https://github.com/sched-ext/scx/tree/v1.1.5), commit
`9e28779f65603bbab06b62392089adc96b9bcc65`. License: GPL-2.0-only.

The patch pairs the crate and `Cargo.lock` versions at `1.4.3-exp`. It changes
the build identity only. Upstream `scx_cake 1.4.3` (`scx v1.1.5`) already
includes the kernel Patch 1 (native `bpf_ctz64`/`bpf_popcnt64`;
`--portable-bitops`, `--native-bitops`) and Patch 4 (`SCX_OPS_WAKE_SIGNAL`,
`scx_bpf_task_wake_signal_v1`, `scx_bpf_cpu_irq_ns_v1`; `--kernel-signals
off|observe|on`, `--signal-report <NEW_CSV>`) consumers, probing them at
startup and falling back cleanly on stock kernels. Neither `1.4.3` nor the
separate [nightly](../nightly/) (`1.4.5`) consumes kernel Patch 2
(`scx_cake >= 1.4.1` replaced `SCX_OPS_LEAN_IDLE` with a private BPF idle word
on <=64-CPU hosts); `nightly` tracks post-1.4.3 scheduler work. Pass `-v` /
`--verbose` at startup to print detected kernel features.

From this collection's root, with a disposable checkout of the pinned commit:

```bash
scripts/apply.sh scheduler/scx-cake/v1.4.3 /path/to/scx --check
scripts/apply.sh scheduler/scx-cake/v1.4.3 /path/to/scx
cd /path/to/scx
cargo build --locked --release -p scx_cake
./target/release/scx_cake --version
```

Expected identity: `scx_cake 1.4.3-exp`. Keep the stock package for rollback;
follow [TESTING.md](../../../TESTING.md) before activation.

| Date | Gate | Result |
| --- | --- | --- |
| 2026-12-03 | Source application | Full identity series applies with zero fuzz to `v1.1.5` (`9e28779f6560`); Cargo manifest and lockfile both report `1.4.3-exp` |
| 2026-10-22 | Source application | Full identity series applies with zero fuzz to `v1.1.4`; parsed Cargo manifest and lockfile both report `1.2.2-exp` |

This refreshed series has not been compiled, loaded or benchmarked.
