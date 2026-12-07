# sched_ext experiments: TJ for-next

Complete feature series for TJ's integration branch `for-next`, pinned at
`31f4eeaf9b7bc78f210475a551e7d61840514c03`. Branch names do not establish a
released kernel version.

Source: [TJ sched_ext](https://git.kernel.org/pub/scm/linux/kernel/git/tj/sched_ext.git/).
This directory has its own exact base hashes and regenerated patch contexts;
it is separate from [the for-7.4 track](../for-7.4/).

```bash
# From this collection's root, with the pinned pristine checkout:
scripts/apply.sh kernel/sched-ext-tj/for-next /path/to/tj-for-next --series series.all --check
scripts/apply.sh kernel/sched-ext-tj/for-next /path/to/tj-for-next --series series.all
```

`series.all` includes bitops, lean idle, DSQ direct indexing, wake signals and
identity. Default `series` is identity only. `series.proven` is the bitops/idle
subset whose measurements come from older CachyOS builds, not this port.

Port behavior and ABI details match the [kernel track guide](../../README.md):
preserve upstream flags 9/10, use experimental bits 11/12/13, retain caller
validation, preserve proxy-donor callback semantics and keep upstream DSQ
comparison code.

| Date | Gate | Result |
| --- | --- | --- |
| 2026-12-07 | Rebase to `31f4eeaf9b7b` | Refreshed all 5 patches onto latest `for-next`; complete `series.all` applies with zero fuzz (`check_compatibility.py`: compatible) |
| 2026-12-03 | Rebase to `05fb9c3599fa` | Resolved one context conflict in `ext.c` around `scx_task_switch_enabled` (enabling `scx_wake_signal_enabled` before task switching opens); all 5 patches apply with zero fuzz |
| 2026-12-03 | Affected kernel objects | All 13 touched `.c` files compile individually (12 linked `.o` units in `kernel/sched/Makefile`) with Clang 23.1.5 (`LLVM=1`, ThinLTO), `SCHED_CLASS_EXT` + `EXT_GROUP_SCHED` + `IRQ_TIME_ACCOUNTING` enabled, 0 warnings (proxy execution last explicitly checked on `f7008fb94ee0`) |
| 2026-11-02 | Rebase to `f7008fb94ee0` | Bitops merged with upstream's two-register kfunc returns (JIT restores R2-R5 before the RDX copy; verifier bounds R0 after `mark_kfunc_ret_regs()`); patches 2-5 unchanged; complete series applies |
| 2026-11-02 | Affected kernel objects | All 12 targets compile with Clang 23.1.4, proxy execution enabled, 0 warnings |
| 2026-10-22 | Complete series | Applies with zero fuzz to exact source hashes |
| 2026-10-22 | Affected kernel objects | All 12 targets compile with Clang 23.1.3; proxy execution, sub-schedulers and IRQ accounting enabled |

No full kernel link, verifier test execution, boot, install or performance
measurement was performed. Follow the [TJ test section](../README.md) and
[remaining gates](../../README.md#build-and-remaining-gates).
