# Bare-Metal Linux `PREEMPT_RT` + `rtla` / `perf c2c` Harness

This directory provides a self-contained, single-command benchmark and kernel
verification harness for Octulip's four C++26 lock-free microbenchmarks on
bare-metal Linux 6.12+ `CONFIG_PREEMPT_RT` hosts.

## Honest Kernel & Tool Detection

`run_preempt_rt_suite.sh` inspects the running kernel before executing or
labeling results:

- `/sys/kernel/realtime` (expects `1` on active `PREEMPT_RT` kernels)
- `/boot/config-$(uname -r)` or `/proc/config.gz` (`CONFIG_PREEMPT_RT=y`)
- `/proc/cmdline` (`isolcpus=`, `nohz_full=`, `rcu_nocbs=`)
- `/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor`
- `rtla` and `perf` availability plus tracefs / `CAP_PERFMON` permissions

On non-RT kernels (such as standard Linux, VMs, or WSL2), the harness
explicitly emits `"kernel_rt": false` and `"status": "NON_PREEMPT_RT"` in
`summary.json` and adds a `NON_PREEMPT_RT` warning banner to
`results_table.tex` so non-RT numbers are never mislabeled as hard real-time.

## Target Bare-Metal Setup (Linux 6.12+ `PREEMPT_RT`)

On Debian/Ubuntu or Fedora spare-PC testbeds:

1. Install a `PREEMPT_RT` kernel (Linux 6.12+ includes mainline `PREEMPT_RT`
   support; e.g., Debian `linux-image-rt-amd64` or a custom kernel built with
   `CONFIG_PREEMPT_RT=y`) and confirm after reboot:

   ```bash
   cat /sys/kernel/realtime   # should print 1
   uname -v                   # should contain PREEMPT_RT
   ```

2. Configure kernel boot parameters in `/etc/default/grub` (`GRUB_CMDLINE_LINUX_DEFAULT`)
   for isolated non-Core-0 physical cores (adjust core IDs to match your CPU):

   ```text
   isolcpus=managed_irq,domain,2-7 nohz_full=2-7 rcu_nocbs=2-7 irqaffinity=0-1 skew_tick=1
   ```

   Regenerate GRUB (`sudo update-grub`) and reboot.

3. Set the CPU frequency scaling governor to `performance` and disable deep C-states
   or SMT interference as needed:

   ```bash
   sudo cpupower frequency-set -g performance
   ```

4. Install optional RT and cache-coherency diagnostic tools (`rtla` and `perf c2c`):

   ```bash
   # Debian / Ubuntu
   sudo apt-get update && sudo apt-get install -y rtla linux-perf cmake ninja-build clang
   ```

   Verify `rtla` and `perf c2c` are usable (either run the harness with `sudo` or
   grant `CAP_PERFMON` / `CAP_SYS_ADMIN` and writable `/sys/kernel/tracing`).

## Single-Command Execution

Dry-run probe only (safe on any Linux or WSL2 environment; builds/runs nothing):

```bash
bash benchmarks/preempt_rt/run_preempt_rt_suite.sh --dry-run
```

Full bare-metal run (builds Release binaries with `-j 4`, runs all 4
microbenchmarks, `rtla timerlat hist`, `rtla osnoise top`, and `perf c2c`, and
writes `summary.json` and `results_table.tex`):

```bash
sudo bash benchmarks/preempt_rt/run_preempt_rt_suite.sh --out-dir ./preempt_rt_results
```

## Outputs

- `<out-dir>/summary.json`: machine-readable host metadata, `kernel_rt` flag,
  `status` (`"PREEMPT_RT"` or `"NON_PREEMPT_RT"`), parsed p50/p99/p99.9/p99.99/max
  nanosecond latencies and throughput for:
  - `bench_spsc_vs_rigtorp`
  - `bench_single_hop_vs_rigtorp`
  - `bench_seqlock`
  - `bench_tulip_mpmc_vs_rmw_free`
  plus `rtla` and `perf c2c` probe status (`"ok"` or `"skipped"` with reason).
- `<out-dir>/results_table.tex`: ready-to-include LaTeX `booktabs` table snippet.
- `<out-dir>/logs/*.log`: raw stdout/stderr logs from CMake, each benchmark,
  `rtla`, and `perf c2c`.
