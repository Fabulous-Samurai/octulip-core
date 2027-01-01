#!/usr/bin/env bash
# ==============================================================================
# benchmarks/preempt_rt/run_preempt_rt_suite.sh
#
# Bare-metal Linux PREEMPT_RT + rtla + perf c2c benchmark harness for Octulip.
# Probes kernel RT readiness honestly (emits "kernel_rt": false and
# "status": "NON_PREEMPT_RT" on non-RT / VM / generic kernels), optionally
# builds and executes the four C++26 microbenchmarks, runs rtla timerlat/osnoise
# and perf c2c when available and permitted, and emits summary.json plus
# results_table.tex.
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

DRY_RUN=false
OUT_DIR=""
BUILD_DIR="${REPO_ROOT}/build-micro-rt"
RTLA_DURATION=10
FIFO_PRIO=80

usage() {
    cat <<'EOF'
Usage: run_preempt_rt_suite.sh [OPTIONS]

Options:
  --dry-run               Probe kernel RT status and tool availability only;
                          do not build or execute benchmarks, rtla, or perf.
                          Still emits <out-dir>/summary.json and results_table.tex.
  --out-dir <path>        Output directory for summary.json, results_table.tex,
                          and logs (default: /tmp/octulip_preempt_rt_<UTC>).
  --build-dir <path>      CMake Release build directory for benchmarks/micro
                          (default: <repo>/build-micro-rt).
  --rtla-duration <sec>   Duration in seconds for rtla probes (default: 10).
  --fifo-prio <prio>      SCHED_FIFO priority used with chrt when running as
                          root on a PREEMPT_RT kernel (default: 80; 0 disables).
  -h, --help              Show this help message and exit.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --dry-run)
            DRY_RUN=true
            shift
            ;;
        --out-dir)
            [[ $# -ge 2 ]] || { echo "Error: --out-dir requires a value" >&2; exit 2; }
            OUT_DIR="$2"
            shift 2
            ;;
        --out-dir=*)
            OUT_DIR="${1#*=}"
            shift
            ;;
        --build-dir)
            [[ $# -ge 2 ]] || { echo "Error: --build-dir requires a value" >&2; exit 2; }
            BUILD_DIR="$2"
            shift 2
            ;;
        --build-dir=*)
            BUILD_DIR="${1#*=}"
            shift
            ;;
        --rtla-duration)
            [[ $# -ge 2 ]] || { echo "Error: --rtla-duration requires a value" >&2; exit 2; }
            RTLA_DURATION="$2"
            shift 2
            ;;
        --rtla-duration=*)
            RTLA_DURATION="${1#*=}"
            shift
            ;;
        --fifo-prio)
            [[ $# -ge 2 ]] || { echo "Error: --fifo-prio requires a value" >&2; exit 2; }
            FIFO_PRIO="$2"
            shift 2
            ;;
        --fifo-prio=*)
            FIFO_PRIO="${1#*=}"
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Error: Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ -z "$OUT_DIR" ]]; then
    OUT_DIR="/tmp/octulip_preempt_rt_$(date -u +%Y%m%dT%H%M%SZ)"
fi
mkdir -p "$OUT_DIR/logs"

# ------------------------------------------------------------------------------
# 1. Kernel & RT environment probes
# ------------------------------------------------------------------------------
UNAME_R="$(uname -r 2>/dev/null || echo unknown)"
UNAME_V="$(uname -v 2>/dev/null || echo unknown)"
ARCH="$(uname -m 2>/dev/null || echo unknown)"
HOSTNAME_VAL="$(hostname 2>/dev/null || echo unknown)"
TIMESTAMP_UTC="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
EUID_VAL="$(id -u)"

SYS_REALTIME_PRESENT=false
SYS_REALTIME_VALUE=""
if [[ -r /sys/kernel/realtime ]]; then
    SYS_REALTIME_PRESENT=true
    SYS_REALTIME_VALUE="$(tr -d '[:space:]' < /sys/kernel/realtime || true)"
fi

CONFIG_SOURCE="unavailable"
CONFIG_PREEMPT_RT="unknown"
check_config_stream() {
    if grep -qx 'CONFIG_PREEMPT_RT=y'; then
        CONFIG_PREEMPT_RT="y"
    else
        CONFIG_PREEMPT_RT="n"
    fi
}

if [[ -r "/boot/config-${UNAME_R}" ]]; then
    CONFIG_SOURCE="/boot/config-${UNAME_R}"
    check_config_stream < "/boot/config-${UNAME_R}"
elif [[ -r /proc/config.gz ]] && command -v gzip >/dev/null 2>&1; then
    CONFIG_SOURCE="/proc/config.gz"
    if gzip -dc /proc/config.gz 2>/dev/null | grep -qx 'CONFIG_PREEMPT_RT=y'; then
        CONFIG_PREEMPT_RT="y"
    else
        CONFIG_PREEMPT_RT="n"
    fi
elif [[ -r "/lib/modules/${UNAME_R}/build/.config" ]]; then
    CONFIG_SOURCE="/lib/modules/${UNAME_R}/build/.config"
    check_config_stream < "/lib/modules/${UNAME_R}/build/.config"
fi

# Honest RT status: require /sys/kernel/realtime == 1, or CONFIG_PREEMPT_RT=y
# when /sys/kernel/realtime does not exist.
KERNEL_RT=false
RT_STATUS="NON_PREEMPT_RT"
if [[ "$SYS_REALTIME_VALUE" == "1" ]]; then
    KERNEL_RT=true
    RT_STATUS="PREEMPT_RT"
elif [[ "$SYS_REALTIME_PRESENT" == false && "$CONFIG_PREEMPT_RT" == "y" ]]; then
    KERNEL_RT=true
    RT_STATUS="PREEMPT_RT"
fi

CMDLINE_RAW=""
ISOLCPUS_VAL=""
NOHZ_FULL_VAL=""
RCU_NOCBS_VAL=""
if [[ -r /proc/cmdline ]]; then
    CMDLINE_RAW="$(cat /proc/cmdline || true)"
    for tok in $CMDLINE_RAW; do
        case "$tok" in
            isolcpus=*) ISOLCPUS_VAL="${tok#isolcpus=}" ;;
            nohz_full=*) NOHZ_FULL_VAL="${tok#nohz_full=}" ;;
            rcu_nocbs=*) RCU_NOCBS_VAL="${tok#rcu_nocbs=}" ;;
        esac
    done
fi

CPU_GOVERNOR="unavailable"
if [[ -r /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor ]]; then
    CPU_GOVERNOR="$(tr -d '[:space:]' < /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor || echo unavailable)"
fi

PERF_PARANOID="unknown"
if [[ -r /proc/sys/kernel/perf_event_paranoid ]]; then
    PERF_PARANOID="$(tr -d '[:space:]' < /proc/sys/kernel/perf_event_paranoid || echo unknown)"
fi

# Effective capability check for CAP_SYS_ADMIN (bit 21) and CAP_PERFMON (bit 38)
HAS_CAP_TRACE=false
HAS_CAP_PERFMON=false
if [[ "$EUID_VAL" -eq 0 ]]; then
    HAS_CAP_TRACE=true
    HAS_CAP_PERFMON=true
elif [[ -r /proc/self/status ]]; then
    CAP_EFF_HEX="$(awk '/^CapEff:/ {print $2}' /proc/self/status 2>/dev/null || echo 0)"
    if [[ -n "$CAP_EFF_HEX" ]]; then
        CAP_EFF_DEC=$((16#$CAP_EFF_HEX))
        if (( (CAP_EFF_DEC & (1 << 21)) != 0 )); then
            HAS_CAP_TRACE=true
            HAS_CAP_PERFMON=true
        fi
        if (( (CAP_EFF_DEC & (1 << 38)) != 0 )); then
            HAS_CAP_PERFMON=true
        fi
    fi
fi

RTLA_PATH="$(command -v rtla 2>/dev/null || true)"
RTLA_AVAILABLE=false
[[ -n "$RTLA_PATH" ]] && RTLA_AVAILABLE=true

PERF_PATH="$(command -v perf 2>/dev/null || true)"
PERF_AVAILABLE=false
[[ -n "$PERF_PATH" ]] && PERF_AVAILABLE=true

CHRT_PATH="$(command -v chrt 2>/dev/null || true)"

# ------------------------------------------------------------------------------
# 2. Execution state defaults
# ------------------------------------------------------------------------------
MICRO_TARGETS=(
    "bench_spsc_vs_rigtorp"
    "bench_single_hop_vs_rigtorp"
    "bench_seqlock"
    "bench_tulip_mpmc_vs_rmw_free"
)

BUILD_STATUS="skipped"
BUILD_REASON="dry-run"
SCHEDULING_POLICY="SCHED_OTHER"

RTLA_TIMERLAT_STATUS="skipped"
RTLA_TIMERLAT_REASON=""
RTLA_OSNOISE_STATUS="skipped"
RTLA_OSNOISE_REASON=""
PERF_C2C_STATUS="skipped"
PERF_C2C_REASON=""

declare -A BENCH_STATUS
for tgt in "${MICRO_TARGETS[@]}"; do
    BENCH_STATUS["$tgt"]="skipped"
done

# ------------------------------------------------------------------------------
# 3. Build & execute unless --dry-run
# ------------------------------------------------------------------------------
if [[ "$DRY_RUN" == true ]]; then
    RTLA_TIMERLAT_REASON="dry-run"
    RTLA_OSNOISE_REASON="dry-run"
    PERF_C2C_REASON="dry-run"
else
    CMAKE_EXTRA_ARGS=()
    if command -v ninja >/dev/null 2>&1; then
        CMAKE_EXTRA_ARGS+=(-G Ninja)
    fi
    if command -v clang++ >/dev/null 2>&1; then
        CMAKE_EXTRA_ARGS+=(-DCMAKE_CXX_COMPILER=clang++)
    fi
    if command -v clang >/dev/null 2>&1; then
        CMAKE_EXTRA_ARGS+=(-DCMAKE_C_COMPILER=clang)
    fi

    echo "[preempt_rt] Configuring benchmarks/micro (Release) -> ${BUILD_DIR}"
    if cmake -S "${REPO_ROOT}/benchmarks/micro" -B "${BUILD_DIR}" \
        -DCMAKE_BUILD_TYPE=Release "${CMAKE_EXTRA_ARGS[@]}" > "${OUT_DIR}/logs/cmake_configure.log" 2>&1; then
        echo "[preempt_rt] Building 4 microbenchmarks (-j 4, nice -n 10)..."
        if nice -n 10 cmake --build "${BUILD_DIR}" -j 4 --target "${MICRO_TARGETS[@]}" \
            > "${OUT_DIR}/logs/cmake_build.log" 2>&1; then
            BUILD_STATUS="ok"
            BUILD_REASON=""
        else
            BUILD_STATUS="failed"
            BUILD_REASON="cmake build failed (see logs/cmake_build.log)"
        fi
    else
        BUILD_STATUS="failed"
        BUILD_REASON="cmake configure failed (see logs/cmake_configure.log)"
    fi

    RUN_PREFIX=()
    if [[ "$KERNEL_RT" == true && "$EUID_VAL" -eq 0 && -n "$CHRT_PATH" && "$FIFO_PRIO" -gt 0 ]]; then
        RUN_PREFIX=("$CHRT_PATH" -f "$FIFO_PRIO")
        SCHEDULING_POLICY="SCHED_FIFO(${FIFO_PRIO})"
    fi

    if [[ "$BUILD_STATUS" == "ok" ]]; then
        for tgt in "${MICRO_TARGETS[@]}"; do
            bin_path="${BUILD_DIR}/${tgt}"
            log_path="${OUT_DIR}/logs/${tgt}.log"
            echo "[preempt_rt] Running ${tgt} (${SCHEDULING_POLICY})..."
            if "${RUN_PREFIX[@]}" "${bin_path}" > "${log_path}" 2>&1; then
                BENCH_STATUS["$tgt"]="ok"
            else
                BENCH_STATUS["$tgt"]="failed"
            fi
        done
    else
        for tgt in "${MICRO_TARGETS[@]}"; do
            BENCH_STATUS["$tgt"]="skipped"
        done
    fi

    # Probe rtla timerlat hist and rtla osnoise top
    if [[ "$RTLA_AVAILABLE" == false ]]; then
        RTLA_TIMERLAT_STATUS="skipped"
        RTLA_TIMERLAT_REASON="rtla binary not found"
        RTLA_OSNOISE_STATUS="skipped"
        RTLA_OSNOISE_REASON="rtla binary not found"
    elif [[ "$HAS_CAP_TRACE" == false && ! -w /sys/kernel/tracing && ! -w /sys/kernel/debug/tracing ]]; then
        RTLA_TIMERLAT_STATUS="skipped"
        RTLA_TIMERLAT_REASON="insufficient privileges (requires root or CAP_SYS_ADMIN with writable tracefs)"
        RTLA_OSNOISE_STATUS="skipped"
        RTLA_OSNOISE_REASON="insufficient privileges (requires root or CAP_SYS_ADMIN with writable tracefs)"
    else
        echo "[preempt_rt] Running rtla timerlat hist (${RTLA_DURATION}s)..."
        if "${RTLA_PATH}" timerlat hist -d "${RTLA_DURATION}s" > "${OUT_DIR}/logs/rtla_timerlat.log" 2>&1; then
            RTLA_TIMERLAT_STATUS="ok"
            RTLA_TIMERLAT_REASON=""
        else
            RTLA_TIMERLAT_STATUS="skipped"
            RTLA_TIMERLAT_REASON="rtla timerlat failed or unsupported on this kernel (see logs/rtla_timerlat.log)"
        fi

        echo "[preempt_rt] Running rtla osnoise top (${RTLA_DURATION}s)..."
        if "${RTLA_PATH}" osnoise top -d "${RTLA_DURATION}s" -q > "${OUT_DIR}/logs/rtla_osnoise.log" 2>&1; then
            RTLA_OSNOISE_STATUS="ok"
            RTLA_OSNOISE_REASON=""
        else
            RTLA_OSNOISE_STATUS="skipped"
            RTLA_OSNOISE_REASON="rtla osnoise failed or unsupported on this kernel (see logs/rtla_osnoise.log)"
        fi
    fi

    # Probe perf c2c
    PERF_PERM_OK=false
    if [[ "$HAS_CAP_PERFMON" == true ]]; then
        PERF_PERM_OK=true
    elif [[ "$PERF_PARANOID" =~ ^-?[0-9]+$ ]] && (( PERF_PARANOID <= 0 )); then
        PERF_PERM_OK=true
    fi

    if [[ "$PERF_AVAILABLE" == false ]]; then
        PERF_C2C_STATUS="skipped"
        PERF_C2C_REASON="perf binary not found"
    elif [[ "$PERF_PERM_OK" == false ]]; then
        PERF_C2C_STATUS="skipped"
        PERF_C2C_REASON="insufficient privileges (requires root, CAP_PERFMON, or perf_event_paranoid <= 0; current=${PERF_PARANOID})"
    elif [[ "$BUILD_STATUS" != "ok" ]]; then
        PERF_C2C_STATUS="skipped"
        PERF_C2C_REASON="microbenchmarks not built"
    else
        echo "[preempt_rt] Running perf c2c record -F 2000 on bench_tulip_mpmc_vs_rmw_free..."
        if "${PERF_PATH}" c2c record -F 2000 -o "${OUT_DIR}/perf_c2c.data" -- \
            "${BUILD_DIR}/bench_tulip_mpmc_vs_rmw_free" > "${OUT_DIR}/logs/perf_c2c_record.log" 2>&1; then
            if "${PERF_PATH}" c2c report -i "${OUT_DIR}/perf_c2c.data" --double-cl --stdio \
                > "${OUT_DIR}/logs/perf_c2c_report.log" 2>&1 || \
               "${PERF_PATH}" c2c report -i "${OUT_DIR}/perf_c2c.data" --stdio \
                > "${OUT_DIR}/logs/perf_c2c_report.log" 2>&1; then
                PERF_C2C_STATUS="ok"
                PERF_C2C_REASON=""
            else
                PERF_C2C_STATUS="skipped"
                PERF_C2C_REASON="perf c2c report failed (see logs/perf_c2c_report.log)"
            fi
        else
            PERF_C2C_STATUS="skipped"
            PERF_C2C_REASON="perf c2c record failed or PMU unsupported (see logs/perf_c2c_record.log)"
        fi
    fi
fi

# ------------------------------------------------------------------------------
# 4. Emit <out_dir>/summary.json and <out_dir>/results_table.tex
# ------------------------------------------------------------------------------
SUMMARY_JSON="${OUT_DIR}/summary.json"
RESULTS_TEX="${OUT_DIR}/results_table.tex"

export OUT_DIR SUMMARY_JSON RESULTS_TEX DRY_RUN TIMESTAMP_UTC HOSTNAME_VAL ARCH
export UNAME_R UNAME_V SYS_REALTIME_PRESENT SYS_REALTIME_VALUE CONFIG_SOURCE CONFIG_PREEMPT_RT
export KERNEL_RT RT_STATUS ISOLCPUS_VAL NOHZ_FULL_VAL RCU_NOCBS_VAL CPU_GOVERNOR PERF_PARANOID
export RTLA_AVAILABLE RTLA_PATH PERF_AVAILABLE PERF_PATH
export BUILD_STATUS BUILD_REASON SCHEDULING_POLICY
export RTLA_TIMERLAT_STATUS RTLA_TIMERLAT_REASON RTLA_OSNOISE_STATUS RTLA_OSNOISE_REASON
export PERF_C2C_STATUS PERF_C2C_REASON
export BENCH_STATUS_SPSC="${BENCH_STATUS[bench_spsc_vs_rigtorp]}"
export BENCH_STATUS_SINGLE_HOP="${BENCH_STATUS[bench_single_hop_vs_rigtorp]}"
export BENCH_STATUS_SEQLOCK="${BENCH_STATUS[bench_seqlock]}"
export BENCH_STATUS_TULIP="${BENCH_STATUS[bench_tulip_mpmc_vs_rmw_free]}"

if command -v python3 >/dev/null 2>&1; then
python3 - <<'PYEOF'
import json
import os
import re

out_dir = os.environ["OUT_DIR"]
summary_path = os.environ["SUMMARY_JSON"]
tex_path = os.environ["RESULTS_TEX"]

def b(val: str) -> bool:
    return val.strip().lower() == "true"

def read_log(name: str) -> str:
    p = os.path.join(out_dir, "logs", name)
    if os.path.isfile(p):
        with open(p, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    return ""

def parse_spsc_log(text: str):
    rows = []
    pat = re.compile(
        r"^(?P<name>[^|]+?)\s*\|\s*p50=\s*(?P<p50>\d+)\s*ns\s*\|\s*p99=\s*(?P<p99>\d+)\s*ns\s*\|\s*"
        r"p99\.9=\s*(?P<p999>\d+)\s*ns\s*\|\s*p99\.99=\s*(?P<p9999>\d+)\s*ns\s*\|\s*max=\s*(?P<max>\d+)\s*ns\s*\|\s*"
        r"pp=\s*(?P<pp>[0-9.]+)\s*Mops/s\s*\|\s*stream=\s*(?P<stream>[0-9.]+)\s*Mops/s"
    )
    for line in text.splitlines():
        m = pat.match(line.strip())
        if m:
            rows.append({
                "name": m.group("name").strip(),
                "p50_ns": int(m.group("p50")),
                "p99_ns": int(m.group("p99")),
                "p99_9_ns": int(m.group("p999")),
                "p99_99_ns": int(m.group("p9999")),
                "max_ns": int(m.group("max")),
                "pingpong_mops": float(m.group("pp")),
                "stream_mops": float(m.group("stream")),
            })
    return rows

def parse_seqlock_log(text: str):
    rows = []
    w_pat = re.compile(
        r"^(?P<name>\S+(?:\s+\S+)?)\s*\|\s*(?P<bytes>\d+B)\s*\|\s*(?P<topo>1W-[12]R)\s*\|\s*"
        r"W:\s*p50=\s*(?P<p50>\d+)\s+p99=\s*(?P<p99>\d+)\s+p99\.9=\s*(?P<p999>\d+)\s+"
        r"p99\.99=\s*(?P<p9999>\d+)\s+max=\s*(?P<max>\d+)\s+ns\s+\(\s*(?P<mops>[0-9.]+)\s+Mops/s"
    )
    r_pat = re.compile(
        r"^\|\s*\|\s*\|\s*"
        r"R:\s*p50=\s*(?P<p50>\d+)\s+p99=\s*(?P<p99>\d+)\s+p99\.9=\s*(?P<p999>\d+)\s+"
        r"p99\.99=\s*(?P<p9999>\d+)\s+max=\s*(?P<max>\d+)\s+ns\s+\(\s*(?P<mops>[0-9.]+)\s+Mops/s"
    )
    pending = None
    for line in text.splitlines():
        s = line.strip()
        mw = w_pat.match(s)
        if mw:
            pending = {
                "primitive": mw.group("name").strip(),
                "payload": mw.group("bytes"),
                "topology": mw.group("topo"),
                "writer": {
                    "p50_ns": int(mw.group("p50")),
                    "p99_ns": int(mw.group("p99")),
                    "p99_9_ns": int(mw.group("p999")),
                    "p99_99_ns": int(mw.group("p9999")),
                    "max_ns": int(mw.group("max")),
                    "mops": float(mw.group("mops")),
                },
            }
            continue
        mr = r_pat.match(s)
        if mr and pending is not None:
            pending["reader"] = {
                "p50_ns": int(mr.group("p50")),
                "p99_ns": int(mr.group("p99")),
                "p99_9_ns": int(mr.group("p999")),
                "p99_99_ns": int(mr.group("p9999")),
                "max_ns": int(mr.group("max")),
                "mops": float(mr.group("mops")),
            }
            rows.append(pending)
            pending = None
    return rows

def parse_tulip_log(text: str):
    rows = []
    pat = re.compile(
        r"^(?P<name>[^|]+?)\s*\|\s*p50=\s*(?P<p50>\d+)\s*ns\s*\|\s*p99=\s*(?P<p99>\d+)\s*ns\s*\|\s*"
        r"p99\.9=\s*(?P<p999>\d+)\s*ns\s*\|\s*p99\.99=\s*(?P<p9999>\d+)\s*ns\s*\|\s*max=\s*(?P<max>\d+)\s*ns\s*\|\s*"
        r"1T=\s*(?P<mops1t>[0-9.]+)\s*Mcyc/s\s*\|\s*3T=\s*(?P<mops3t>[0-9.]+)\s*Mcyc/s"
    )
    for line in text.splitlines():
        m = pat.match(line.strip())
        if m:
            rows.append({
                "name": m.group("name").strip(),
                "p50_ns": int(m.group("p50")),
                "p99_ns": int(m.group("p99")),
                "p99_9_ns": int(m.group("p999")),
                "p99_99_ns": int(m.group("p9999")),
                "max_ns": int(m.group("max")),
                "single_thread_mcyc_s": float(m.group("mops1t")),
                "three_thread_mcyc_s": float(m.group("mops3t")),
            })
    return rows

def parse_rtla_timerlat(text: str):
    out = {}
    for key, pat in [("min_us", r"min:\s+([0-9\s]+)"), ("avg_us", r"avg:\s+([0-9\s]+)"), ("max_us", r"max:\s+([0-9\s]+)")]:
        m = re.search(pat, text)
        if m:
            nums = [int(x) for x in m.group(1).split() if x.isdigit()]
            if nums:
                out[key] = nums
    return out

def parse_perf_c2c(text: str):
    out = {}
    for line in text.splitlines():
        if "Load Remote HITM" in line or "Total" in line:
            out.setdefault("highlights", []).append(line.strip())
            if len(out["highlights"]) >= 12:
                break
    return out

kernel_rt = b(os.environ["KERNEL_RT"])
rt_status = os.environ["RT_STATUS"]
dry_run = b(os.environ["DRY_RUN"])

spsc_rows = parse_spsc_log(read_log("bench_spsc_vs_rigtorp.log"))
single_hop_rows = parse_spsc_log(read_log("bench_single_hop_vs_rigtorp.log"))
seqlock_rows = parse_seqlock_log(read_log("bench_seqlock.log"))
tulip_rows = parse_tulip_log(read_log("bench_tulip_mpmc_vs_rmw_free.log"))

summary = {
    "schema_version": "1.0",
    "timestamp_utc": os.environ["TIMESTAMP_UTC"],
    "dry_run": dry_run,
    "kernel_rt": kernel_rt,
    "status": rt_status,
    "host": {
        "hostname": os.environ["HOSTNAME_VAL"],
        "arch": os.environ["ARCH"],
        "uname_r": os.environ["UNAME_R"],
        "uname_v": os.environ["UNAME_V"],
        "sys_kernel_realtime_present": b(os.environ["SYS_REALTIME_PRESENT"]),
        "sys_kernel_realtime_value": os.environ["SYS_REALTIME_VALUE"] or None,
        "config_source": os.environ["CONFIG_SOURCE"],
        "config_preempt_rt": os.environ["CONFIG_PREEMPT_RT"],
        "isolation": {
            "isolcpus": os.environ["ISOLCPUS_VAL"] or None,
            "nohz_full": os.environ["NOHZ_FULL_VAL"] or None,
            "rcu_nocbs": os.environ["RCU_NOCBS_VAL"] or None,
            "cpu_governor": os.environ["CPU_GOVERNOR"],
        },
        "perf_event_paranoid": os.environ["PERF_PARANOID"],
    },
    "tools": {
        "rtla": {
            "available": b(os.environ["RTLA_AVAILABLE"]),
            "path": os.environ["RTLA_PATH"] or None,
        },
        "perf": {
            "available": b(os.environ["PERF_AVAILABLE"]),
            "path": os.environ["PERF_PATH"] or None,
        },
    },
    "build": {
        "status": os.environ["BUILD_STATUS"],
        "reason": os.environ["BUILD_REASON"] or None,
        "scheduling_policy": os.environ["SCHEDULING_POLICY"],
    },
    "benchmarks": {
        "bench_spsc_vs_rigtorp": {
            "status": os.environ["BENCH_STATUS_SPSC"],
            "results": spsc_rows,
        },
        "bench_single_hop_vs_rigtorp": {
            "status": os.environ["BENCH_STATUS_SINGLE_HOP"],
            "results": single_hop_rows,
        },
        "bench_seqlock": {
            "status": os.environ["BENCH_STATUS_SEQLOCK"],
            "results": seqlock_rows,
        },
        "bench_tulip_mpmc_vs_rmw_free": {
            "status": os.environ["BENCH_STATUS_TULIP"],
            "results": tulip_rows,
        },
    },
    "probes": {
        "rtla_timerlat": {
            "status": os.environ["RTLA_TIMERLAT_STATUS"],
            "reason": os.environ["RTLA_TIMERLAT_REASON"] or None,
            "parsed": parse_rtla_timerlat(read_log("rtla_timerlat.log")) if os.environ["RTLA_TIMERLAT_STATUS"] == "ok" else None,
        },
        "rtla_osnoise": {
            "status": os.environ["RTLA_OSNOISE_STATUS"],
            "reason": os.environ["RTLA_OSNOISE_REASON"] or None,
        },
        "perf_c2c": {
            "status": os.environ["PERF_C2C_STATUS"],
            "reason": os.environ["PERF_C2C_REASON"] or None,
            "parsed": parse_perf_c2c(read_log("perf_c2c_report.log")) if os.environ["PERF_C2C_STATUS"] == "ok" else None,
        },
    },
}

with open(summary_path, "w", encoding="utf-8", newline="\n") as f:
    json.dump(summary, f, indent=2)
    f.write("\n")

def tex_escape(s: str) -> str:
    return (
        s.replace("\\", "\\textbackslash{}")
        .replace("_", "\\_")
        .replace("%", "\\%")
        .replace("&", "\\&")
        .replace("#", "\\#")
    )

lines = [
    "% Auto-generated by benchmarks/preempt_rt/run_preempt_rt_suite.sh",
    f"% Timestamp: {os.environ['TIMESTAMP_UTC']} | Kernel: {os.environ['UNAME_R']} | Status: {rt_status}",
    "\\begin{table}[t]",
    "  \\centering",
    "  \\small",
]
if not kernel_rt:
    lines.append(
        "  % WARNING: NON_PREEMPT_RT environment — do NOT cite these numbers as hard-RT bare-metal bounds."
    )
lines.extend([
    "  \\begin{tabular}{lrrrrr}",
    "    \\toprule",
])
if not kernel_rt:
    lines.append(
        "    \\multicolumn{6}{l}{\\textbf{STATUS: NON\\_PREEMPT\\_RT} ("
        + tex_escape(os.environ["UNAME_R"])
        + ", non-hard-RT environment)} \\\\"
    )
    lines.append("    \\midrule")
lines.extend([
    "    Primitive & $p_{50}$ (ns) & $p_{99}$ (ns) & $p_{99.9}$ (ns) & $p_{99.99}$ (ns) & max (ns) \\\\",
    "    \\midrule",
])

any_row = False
for row in spsc_rows:
    any_row = True
    lines.append(
        f"    {tex_escape(row['name'])} (64B) & {row['p50_ns']} & {row['p99_ns']} & {row['p99_9_ns']} & {row['p99_99_ns']} & {row['max_ns']} \\\\"
    )
for row in single_hop_rows:
    any_row = True
    lines.append(
        f"    {tex_escape(row['name'])} (56B) & {row['p50_ns']} & {row['p99_ns']} & {row['p99_9_ns']} & {row['p99_99_ns']} & {row['max_ns']} \\\\"
    )
for row in seqlock_rows:
    any_row = True
    r = row["reader"]
    lines.append(
        f"    {tex_escape(row['primitive'])} ({row['payload']}, {row['topology']} R) & {r['p50_ns']} & {r['p99_ns']} & {r['p99_9_ns']} & {r['p99_99_ns']} & {r['max_ns']} \\\\"
    )
for row in tulip_rows:
    any_row = True
    lines.append(
        f"    {tex_escape(row['name'])} & {row['p50_ns']} & {row['p99_ns']} & {row['p99_9_ns']} & {row['p99_99_ns']} & {row['max_ns']} \\\\"
    )

if not any_row:
    reason = "dry-run (no benchmarks executed)" if dry_run else "no benchmark rows parsed"
    lines.append(f"    \\multicolumn{{6}}{{c}}{{\\textit{{{tex_escape(reason)}}}}} \\\\")

lines.extend([
    "    \\bottomrule",
    "  \\end{tabular}",
    f"  \\caption{{Microbenchmark latency percentiles ({tex_escape(rt_status)}, kernel \\texttt{{{tex_escape(os.environ['UNAME_R'])}}}).}}",
    "  \\label{tab:preempt_rt_results}",
    "\\end{table}",
])

with open(tex_path, "w", encoding="utf-8", newline="\n") as f:
    f.write("\n".join(lines) + "\n")
PYEOF
else
    json_escape() {
        local s="$1"
        s="${s//\\/\\\\}"
        s="${s//\"/\\\"}"
        s="${s//$'\t'/\\t}"
        s="${s//$'\n'/\\n}"
        s="${s//$'\r'/\\r}"
        printf '%s' "$s"
    }
    json_str_or_null() {
        if [[ -z "$1" ]]; then
            printf 'null'
        else
            printf '"%s"' "$(json_escape "$1")"
        fi
    }
    cat > "$SUMMARY_JSON" <<EOF
{
  "schema_version": "1.0",
  "timestamp_utc": "$(json_escape "$TIMESTAMP_UTC")",
  "dry_run": ${DRY_RUN},
  "kernel_rt": ${KERNEL_RT},
  "status": "$(json_escape "$RT_STATUS")",
  "host": {
    "hostname": "$(json_escape "$HOSTNAME_VAL")",
    "arch": "$(json_escape "$ARCH")",
    "uname_r": "$(json_escape "$UNAME_R")",
    "uname_v": "$(json_escape "$UNAME_V")",
    "sys_kernel_realtime_present": ${SYS_REALTIME_PRESENT},
    "sys_kernel_realtime_value": $(json_str_or_null "$SYS_REALTIME_VALUE"),
    "config_source": "$(json_escape "$CONFIG_SOURCE")",
    "config_preempt_rt": "$(json_escape "$CONFIG_PREEMPT_RT")",
    "isolation": {
      "isolcpus": $(json_str_or_null "$ISOLCPUS_VAL"),
      "nohz_full": $(json_str_or_null "$NOHZ_FULL_VAL"),
      "rcu_nocbs": $(json_str_or_null "$RCU_NOCBS_VAL"),
      "cpu_governor": "$(json_escape "$CPU_GOVERNOR")"
    },
    "perf_event_paranoid": "$(json_escape "$PERF_PARANOID")"
  },
  "tools": {
    "rtla": { "available": ${RTLA_AVAILABLE}, "path": $(json_str_or_null "$RTLA_PATH") },
    "perf": { "available": ${PERF_AVAILABLE}, "path": $(json_str_or_null "$PERF_PATH") }
  },
  "build": {
    "status": "$(json_escape "$BUILD_STATUS")",
    "reason": $(json_str_or_null "$BUILD_REASON"),
    "scheduling_policy": "$(json_escape "$SCHEDULING_POLICY")"
  },
  "benchmarks": {
    "bench_spsc_vs_rigtorp": { "status": "$(json_escape "${BENCH_STATUS[bench_spsc_vs_rigtorp]}")", "results": [] },
    "bench_single_hop_vs_rigtorp": { "status": "$(json_escape "${BENCH_STATUS[bench_single_hop_vs_rigtorp]}")", "results": [] },
    "bench_seqlock": { "status": "$(json_escape "${BENCH_STATUS[bench_seqlock]}")", "results": [] },
    "bench_tulip_mpmc_vs_rmw_free": { "status": "$(json_escape "${BENCH_STATUS[bench_tulip_mpmc_vs_rmw_free]}")", "results": [] }
  },
  "probes": {
    "rtla_timerlat": { "status": "$(json_escape "$RTLA_TIMERLAT_STATUS")", "reason": $(json_str_or_null "$RTLA_TIMERLAT_REASON"), "parsed": null },
    "rtla_osnoise": { "status": "$(json_escape "$RTLA_OSNOISE_STATUS")", "reason": $(json_str_or_null "$RTLA_OSNOISE_REASON") },
    "perf_c2c": { "status": "$(json_escape "$PERF_C2C_STATUS")", "reason": $(json_str_or_null "$PERF_C2C_REASON"), "parsed": null }
  }
}
EOF
    cat > "$RESULTS_TEX" <<EOF
% Auto-generated by benchmarks/preempt_rt/run_preempt_rt_suite.sh (fallback emitter)
% Timestamp: ${TIMESTAMP_UTC} | Kernel: ${UNAME_R} | Status: ${RT_STATUS}
\begin{table}[t]
  \centering
  \small
  \begin{tabular}{lrrrrr}
    \toprule
    \multicolumn{6}{l}{\textbf{STATUS: ${RT_STATUS//_/\\_}}} \\\\
    \midrule
    Primitive & \$p_{50}\$ (ns) & \$p_{99}\$ (ns) & \$p_{99.9}\$ (ns) & \$p_{99.99}\$ (ns) & max (ns) \\\\
    \midrule
    \multicolumn{6}{c}{\textit{python3 unavailable for log parsing; see logs/ directory}} \\\\
    \bottomrule
  \end{tabular}
  \caption{Microbenchmark latency percentiles (${RT_STATUS//_/\\_}).}
  \label{tab:preempt_rt_results}
\end{table}
EOF
fi

EXIT_CODE=0
if [[ "$BUILD_STATUS" == "failed" ]]; then
    EXIT_CODE=1
fi
for tgt in "${MICRO_TARGETS[@]}"; do
    if [[ "${BENCH_STATUS[$tgt]}" == "failed" ]]; then
        EXIT_CODE=1
    fi
done

echo "[preempt_rt] status=${RT_STATUS} kernel_rt=${KERNEL_RT} out_dir=${OUT_DIR}"
echo "[preempt_rt] summary=${SUMMARY_JSON}"
echo "[preempt_rt] latex=${RESULTS_TEX}"
exit "$EXIT_CODE"
