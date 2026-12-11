# Kernel test tracks

| Track | Exact base | Series | Last validation |
| --- | --- | --- | --- |
| [CachyOS 7.3 (`sched_ext`)](sched-ext/cachyos-7.3/) | `cachyos-7.3.8-1`, `6cbeb8c5e34e` | `series.all` | 2026-12-06: strict apply; all 12 linked `.o` units (13 touched `.c` files) compile (Clang 23.1.5, LLVM=1, ThinLTO, 0 warnings). 2026-10-22 on 7.3.0-3: also the scalar-bitops BPF object and skeleton |
| [CachyOS 7.3 (`usb-hid-poll`)](usb-hid-poll/cachyos-7.3/) | `cachyos-7.3.8-1`, `6cbeb8c5e34e` | `series` | 2026-12-06: strict apply (all 3 patches); all 3 touched objects compile (Clang 23.1.5, LLVM=1, ThinLTO, 0 warnings); standalone QEMU VM harness included |
| [CachyOS 7.3 (`usb-xhci-imod`)](usb-xhci-imod/cachyos-7.3/) | `cachyos-7.3.8-1`, `6cbeb8c5e34e` | `series` | 2026-12-11: strict apply (2 patches); `xhci.o`, `xhci-mem.o`, `xhci-pci.o`, and `xhci-pci-prom21.o` compile with `-Werror` (Clang 23.1.5, LLVM=1, ThinLTO, 0 warnings) |
| [TJ for 7.4](sched-ext-tj/for-7.4/) | `for-7.4`, `1f5dde349ac2` | `series.all` | 2026-10-22: same checks as CachyOS 7.3.0-3; 12 linked `.o` units checked with proxy execution off and on |
| [TJ integration](sched-ext-tj/for-next/) | `for-next`, `05fb9c3599fa` | `series.all` | 2026-12-03: strict apply; all 13 touched `.c` files compile (12 linked `.o` units, Clang 23.1.5, 0 warnings; proxy execution last explicitly checked on `f7008fb94ee0`) |

There is no published CachyOS 7.4 tag in this pass. The 7.4 track uses TJ's
explicit `for-7.4` development branch. Its source Makefile still says
`7.3.0-rc1`; this is not a released Linux or CachyOS 7.4 kernel.

All `sched_ext` tracks contain the same four experiments, rebased separately
onto their exact source. The CachyOS 7.2 sets are in git history; their
evidence is in the 7.3 set's test history. The standalone
[upstream proposals](sched-ext/upstream/) remain separate (archival 7.2.9-1
snapshot), and [USB HID minimum-interval polling](usb-hid-poll/cachyos-7.3/)
and [xHCI configurable interrupter moderation](usb-xhci-imod/cachyos-7.3/)
are disjoint driver tracks on CachyOS 7.3.8-1.

## Features and series (`sched_ext`)

| Patch | Feature | Consumer or comparison |
| --- | --- | --- |
| 1 | Native CTZ, POPCNT, CLZ and MULHI kfuncs, x86 JIT paths and unary return bounds | `scx_cake` release (`1.4.3`, `scx v1.1.5`) and nightly (`1.4.5`) detect native CTZ/POPCNT; `--portable-bitops` compares the portable path |
| 2 | Single-word lean idle claims, paired idle/SMT masks, lazy SMT clearing and test-before-write transitions | Opt-in flags (`SCX_OPS_LEAN_IDLE` / `SCX_OPS_LEAN_IDLE_LAZY_SMT`); no longer used by `scx_cake >= 1.4.1` (replaced by Cake's private BPF idle word) |
| 3 | Direct index for DSQ IDs below 2048, with hash fallback | Kernel-side; `sched_ext.dsq_direct=0` selects hash-only lookup |
| 4 | Input/fence wake tokens (`scx_bpf_task_wake_signal_v1`) and cumulative IRQ-time kfunc (`scx_bpf_cpu_irq_ns_v1`) | Root scheduler opt-in (`SCX_OPS_WAKE_SIGNAL`); `scx_cake` release (`1.4.3`) and nightly (`1.4.5`): `--kernel-signals off` (default), `observe`, or `on` |
| 5 | Experimental kernel identity | `make kernelrelease`, then verify the `-exp` identity after a future boot |

New, unbooted `sched_ext` ports keep feature changes outside the default apply
path (`kernel/usb-hid-poll/cachyos-7.3/` applies all 3 patches in its default
`series`):

| Series | Contents |
| --- | --- |
| `series` | Identity only; no feature patches |
| `series.all` | All four features plus identity; use this for the requested complete-stack tests |
| `series.proven` | Bitops, lean idle and identity; the name refers to features measured on 7.2, not evidence for these new ports |

The [compatibility checker](../compatibility/) records `series.all` for these
targets. It does not mistake an identity-only application for a complete-stack pass.

From the collection's root, with matching pristine source:

```bash
scripts/apply.sh kernel/sched-ext/cachyos-7.3 /path/to/cachyos-7.3.8-1 --series series.all --check
scripts/apply.sh kernel/sched-ext/cachyos-7.3 /path/to/cachyos-7.3.8-1 --series series.all

scripts/apply.sh kernel/sched-ext-tj/for-7.4 /path/to/tj-for-7.4 --series series.all --check
scripts/apply.sh kernel/sched-ext-tj/for-7.4 /path/to/tj-for-7.4 --series series.all
```

Both the [distro-release identity series](../scheduler/scx-cake/v1.4.3/) (Cake
`1.4.3` from `scx v1.1.5`) and the [Cake nightly](../scheduler/scx-cake/nightly/)
(Cake `1.4.5`) already include the Patch 1 (native bitops) and Patch 4 (wake
signals) consumers and resolve flag values from the running BTF by name. Neither
consumes Patch 2 (`scx_cake >= 1.4.1` replaced `SCX_OPS_LEAN_IDLE` with a
private BPF idle word). Successful activation on the refreshed 7.3 / TJ kernels
remains untested.

## Port-specific changes

The bitops port uses `bpf_call_arg_meta` and the current kfunc ID list, and
preserves the newer x86 arena-argument call setup. On TJ `for-next`, it also
adapts to upstream two-register kfunc returns (restoring R2–R5 before the RDX
copy in the JIT and bounding R0 after `mark_kfunc_ret_regs()` in the verifier).
The lean-idle port retains the implicit caller lookup and CPU-membership
validation before making a claim; it does not copy the older kfunc's early
bypass across the sub-scheduler contract. Lean tracking still requires global
masks and at most 64 CPUs.

The direct DSQ index follows current scheduler allocation, DSQ removal and
deferred freeing. TJ already has the upstream typed hash comparison, so its
patch adds only the direct index and lifecycle changes, without duplicating
that upstream backport.

| Flag | CachyOS 7.3 bit | TJ development bit |
| --- | --- | --- |
| `SCX_OPS_LEAN_IDLE` | 9 | 11 |
| `SCX_OPS_LEAN_IDLE_LAZY_SMT` | 10 | 12 |
| `SCX_OPS_WAKE_SIGNAL` | 11 | 13 |

TJ uses bits 9 and 10 for upstream lazy rescheduling and blocked-donor enqueue.
The port preserves both. It clears a wake token after the actual
`scx_start_task_running()` callback, including deferred proxy-donor starts,
rather than clearing it on a provisional pick. On TJ `for-next`
(`05fb9c3599fa`), `scx_wake_signal_enabled` is enabled before
`scx_task_switch_enabled` opens. Wake-signal sub-schedulers require root opt-in
through the current ancestor contract. The historical `default_wake_function()`
warning fix is retained.

Internal wake tags use `0x200` and `0x400`, shifted by 9 when packed into the
token. This preserves token cause bits 0/1 and leaves TJ's upstream
`WF_TTWU_RQ=0x100` intact. Compile-time assertions reject overlap with known
upstream wake flags.

## Build and remaining gates

The 2026-12-06 object checks on `cachyos-7.3.8-1` (and 2026-12-03 on TJ `for-next`) used Clang
23.1.5 (`LLVM=1`, ThinLTO) with the CachyOS `7.3.8-1` config (`SCHED_CLASS_EXT`,
`EXT_GROUP_SCHED`, BPF/JIT, `IRQ_TIME_ACCOUNTING`); earlier 2026-10-22 /
2026-11-02 checks on `for-7.4` and prior tags used Clang 23.1.3–23.1.4 with
sub-schedulers, off-stack cpumasks, and `NR_CPUS=8192`. The BPF selftest
objects compiled with `-Wall -Werror` and generated skeletons with `bpftool`
on 2026-10-22. These are compile checks; the verifier tests were not executed.

Patches 1–4 touch 13 kernel `.c` files (plus 2 selftest `.c` files). In
`kernel/sched/Makefile`, `build_policy.c` includes `ext/ext.c` and `ext/idle.c`,
and `build_utility.c` includes `wait.c`, so the kernel builds 12 linked `.o`
translation units (the 2026-12-03 checks compiled all 13 individual `.o`
targets directly with 0 warnings). After applying the selected series,
configure an out-of-tree build with the required options and build the 12
linked object targets:

```bash
make LLVM=1 O=/path/to/build -j8 \
    arch/x86/net/bpf_jit_comp.o kernel/bpf/helpers.o kernel/bpf/verifier.o \
    kernel/sched/core.o kernel/sched/build_policy.o kernel/sched/build_utility.o \
    drivers/dma-buf/dma-fence.o drivers/dma-buf/sync_file.o \
    drivers/gpu/drm/drm_syncobj.o drivers/input/evdev.o fs/eventfd.o fs/eventpoll.o
```

`kernel/sched/build_policy.o` includes both `sched_ext` core and idle tracking,
and `kernel/sched/build_utility.o` includes `wait.c`. Always run
`make LLVM=1 O=/path/to/build olddefconfig` after config changes, and verify
that the requested options survived dependency resolution. For TJ proxy
coverage, enable `EXPERT` and `SCHED_PROXY_EXEC`, with `PREEMPT_RT` disabled;
an enabled request alone is not proof that Kconfig accepted it.

Remaining gates: full kernel link and BTF-ID resolution; VM boot; execution
of `test_progs -t scalar_bitops` on that patched kernel; scheduler attach/detach,
idle/DSQ lifecycle and wake-path tests; hardware boot and stability; then paired
performance measurements. No install or boot was performed in this pass.
Keep a stock recovery kernel and follow [TESTING.md](../TESTING.md).
