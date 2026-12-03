# Upstream candidates (archival 7.2.9-1 snapshot)

> **Archival reference:** This directory is a frozen standalone snapshot from
> CachyOS `cachyos-7.2.9-1`
> ([CachyOS/linux 65a94cb5c158](https://github.com/CachyOS/linux/commit/65a94cb5c1587a19242fe5a219f03343671f372e))
> preserved for upstream review context. For current ported series, use
> [CachyOS 7.3](../cachyos-7.3/) or [TJ `for-next`](../../sched-ext-tj/for-next/).

Each patch stands alone on clean CachyOS `cachyos-7.2.9-1`.
Neither needs the other, the direct DSQ index or the wake-signal patches.

| # | Patch | Tree | What it does | Result (Ryzen 7 9800X3D) |
| --- | --- | --- | --- | --- |
| 1 | [bpf: native scalar bit kfuncs](0001-bpf-add-native-scalar-bit-operation-kfuncs.patch) | bpf | `bpf_ctz64`, `bpf_popcnt64`, `bpf_clz64` and `bpf_mulhi64`; the x86 JIT emits `TZCNT` (`BMI1`), `POPCNT`, `LZCNT` (`ABM`) and `MUL` inline; unary bitop return bounds `0..64` (`0..63` when non-zero for CTZ/CLZ), `bpf_mulhi64` unbounded `u64` | ops.running -2.31 ns, select_cpu -0.2 to -4.11 ns; no frame change |
| 2 | [sched_ext: lean idle claim](0002-sched_ext-add-lean-idle-claim-SCX_OPS_LEAN_IDLE.patch) | sched_ext | `SCX_OPS_LEAN_IDLE`: a one-word claim on its own cache line; `SCX_OPS_LEAN_IDLE_LAZY_SMT`: the core stays whole-idle until the claimed CPU runs | KovaaK's (CPU-limited): 1% low +7.5%, p99 -5.1%, average FPS +1.4%; select_cpu 81.9 to 68.2 ns |

## Checks

| Check | 1 bitops | 2 lean idle |
| --- | --- | --- |
| Applies alone to 7.2.9-1 | yes | yes |
| Compiles with the running config, 0 warnings | yes: `helpers.o`, `verifier.o`, `bpf_jit_comp.o` | yes: `build_policy.o` |
| checkpatch.pl | 2 warnings: `MAINTAINERS` for the new selftest files, `volatile` in the selftest | clean |
| Booted and measured | yes, as part of the 1-4 series on 7.2.9 | yes, as part of the 1-4 series on 7.2.9 |
| Ported to 7.3 / TJ development | see [CachyOS 7.3](../cachyos-7.3/) and [TJ tracks](../../sched-ext-tj/) | see [CachyOS 7.3](../cachyos-7.3/) and [TJ tracks](../../sched-ext-tj/) (7.2 early bypass dropped in 7.3) |

These standalone patches were exported from the 7.2.9 series and differ from
current `cachyos-7.3/` ports: in 7.3, Patch 1 was adapted for
`bpf_call_arg_meta` / x86 arena arguments, and Patch 2 dropped the 7.2 early
bypass inside the kfunc to preserve the 7.3 sub-scheduler contract. In
addition, `scx_cake >= 1.4.1` replaced `SCX_OPS_LEAN_IDLE` with a private BPF
idle word, so current `scx_cake` releases no longer consume Patch 2.

## Open before a mailing-list submission

- Signed-off-by: the author adds it; none is written here.
- Port to the current sched_ext for-next and bpf-next.
- Lean idle: a GPU-limited game A/B is still missing, and the
  nr_cpu_ids <= 64 limit needs a multi-word answer upstream.

scx_cake improvements that need no kernel change go upstream as a normal
scx pull request instead: the cached rq clock in ops.running (567715cc8)
and the wide-host idle popcount with the update_idle interlock.
