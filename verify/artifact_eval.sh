#!/usr/bin/env bash
set -euo pipefail

# Octulip Core — Single-Command Reproducible Artifact Evaluation (Linux / WSL2)
# Stages:
#   1. Lean 4 Machine-Checked Core Proofs (verify/lean4/, 0 sorry/axiom/admit)
#   2. TLA+ / TLC2 Model Checking (specs/: 6 positive PASS + 1 ChaseLevBuggy negative control)
#   3. GenMC RC11 Stateless Model Checking (verify/genmc_{seqlock,spsc,chase_lev}.cpp)
#   4. MuJoCo 4.1.0 Headless 3-Stack Benchmark (--steps=2000, scenario 0 & 2, zero Octulip drops/misses)

STRICT=0
for arg in "$@"; do
    case "$arg" in
        --strict)
            STRICT=1
            ;;
        -h|--help)
            echo "Usage: $0 [--strict]"
            echo "  --strict   Fail if any verifier or MuJoCo headless binary is absent."
            exit 0
            ;;
        *)
            echo "ERROR: Unknown argument '$arg' (expected --strict or --help)" >&2
            exit 2
            ;;
    esac
done

export PATH="$HOME/.elan/bin:$HOME/genmc/build/bin:$PATH"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/octulip_artifact_eval.XXXXXX")"
cleanup() {
    rm -rf "${TMP_DIR}"
}
trap cleanup EXIT

S1_STATUS="FAIL"
S2_STATUS="FAIL"
S3_STATUS="FAIL"
S4_STATUS="FAIL"

echo "=== Octulip Artifact Evaluation (Linux/WSL2, strict=${STRICT}) ==="
echo "Repo root: ${REPO_ROOT}"

# ----------------------------------------------------------------------------
# Stage 1: Lean 4 Core Proofs (verify/lean4/)
# ----------------------------------------------------------------------------
echo ""
echo ">>> [Stage 1/4] Lean 4 Core Proofs (verify/lean4/)"
if ! command -v lake >/dev/null 2>&1; then
    echo "ERROR: 'lake' not found in PATH ($PATH)" >&2
    exit 1
fi
(
    cd "${REPO_ROOT}/verify/lean4"
    nice -n 10 lake build
    if grep -rnE '\b(sorry|axiom|admit)\b' OctulipCore/; then
        echo "ERROR: Forbidden sorry/axiom/admit found in OctulipCore/" >&2
        exit 1
    fi
)
S1_STATUS="PASS"
echo ">>> [Stage 1/4] PASS (0 sorry / 0 axiom / 0 admit)"

# ----------------------------------------------------------------------------
# Stage 2: TLA+ / TLC2 Model Checking (specs/)
# ----------------------------------------------------------------------------
echo ""
echo ">>> [Stage 2/4] TLA+ / TLC2 Model Checking (specs/)"
if ! command -v java >/dev/null 2>&1; then
    if [ "${STRICT}" -eq 1 ]; then
        echo "ERROR: 'java' not found in PATH under --strict mode" >&2
        exit 1
    fi
    S2_STATUS="SKIP (java absent)"
    echo ">>> [Stage 2/4] SKIP (java not installed on this Linux host; use --strict to require)"
else
    EXPECTED_SHA256="936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88"
    TLA_JAR=""
    if [ -f "${REPO_ROOT}/specs/tla2tools.jar" ]; then
        TLA_JAR="${REPO_ROOT}/specs/tla2tools.jar"
    else
        TLA_JAR="/tmp/tla2tools.jar"
        if [ ! -f "${TLA_JAR}" ]; then
            echo "Downloading tla2tools.jar v1.7.4 to ${TLA_JAR}..."
            curl -fsSL -o "${TLA_JAR}" \
                "https://github.com/tlaplus/tlaplus/releases/download/v1.7.4/tla2tools.jar"
        fi
    fi

    if ! echo "${EXPECTED_SHA256}  ${TLA_JAR}" | sha256sum -c -; then
        echo "ERROR: SHA-256 verification failed for ${TLA_JAR}" >&2
        exit 1
    fi

    (
        cd "${REPO_ROOT}/specs"
        run_tlc_pass() {
            local name="$1" cfg="$2" tla="$3"
            echo "  [TLC2 PASS expected] ${name}"
            nice -n 10 java -XX:+UseParallelGC -cp "${TLA_JAR}" tlc2.TLC \
                -workers auto -cleanup -metadir "${TMP_DIR}/tlc_${name}" \
                -config "${cfg}" "${tla}"
        }

        run_tlc_pass "OctulipSupervisor" "OctulipSupervisor.cfg" "OctulipSupervisor.tla"
        run_tlc_pass "OctulipProtocol"   "OctulipProtocol.cfg"   "OctulipProtocol.tla"
        run_tlc_pass "FractalPingPong"   "FractalPingPong.cfg"   "FractalPingPong.tla"
        run_tlc_pass "AtomicOrbitModel"  "AtomicOrbitModel.cfg"  "AtomicOrbitModel.tla"
        run_tlc_pass "HannibalBarca"     "HannibalBarca.cfg"     "HannibalBarca.tla"
        run_tlc_pass "ChaseLevDeque"     "ChaseLev.cfg"          "ChaseLevDeque.tla"

        echo "  [TLC2 NEGATIVE CONTROL expected exit 12] ChaseLevBuggy"
        set +e
        buggy_out="$(nice -n 10 java -XX:+UseParallelGC -cp "${TLA_JAR}" tlc2.TLC \
            -workers auto -cleanup -metadir "${TMP_DIR}/tlc_ChaseLevBuggy" \
            -config "ChaseLevBuggy.cfg" "ChaseLevBuggy.tla" 2>&1)"
        rc=$?
        set -e
        echo "${buggy_out}"
        if [ "${rc}" -ne 12 ]; then
            echo "ERROR: ChaseLevBuggy exited with ${rc} (expected 12)" >&2
            exit 1
        fi
        if ! grep -q "Invariant UniqueHandover is violated" <<< "${buggy_out}"; then
            echo "ERROR: ChaseLevBuggy did not report expected UniqueHandover violation" >&2
            exit 1
        fi
    )
    S2_STATUS="PASS (6 pos + 1 neg)"
    echo ">>> [Stage 2/4] PASS (6 positive + 1 ChaseLevBuggy negative control)"
fi

# ----------------------------------------------------------------------------
# Stage 3: GenMC RC11 Stateless Model Checking (verify/)
# ----------------------------------------------------------------------------
echo ""
echo ">>> [Stage 3/4] GenMC RC11 Verification (verify/)"
if ! command -v genmc >/dev/null 2>&1; then
    echo "ERROR: 'genmc' not found in PATH ($PATH)" >&2
    exit 1
fi
genmc --version
(
    cd "${REPO_ROOT}"
    echo "  [GenMC RC11] verify/genmc_seqlock.cpp"
    nice -n 10 genmc -rc11 -- verify/genmc_seqlock.cpp
    echo "  [GenMC RC11] verify/genmc_spsc.cpp"
    nice -n 10 genmc -rc11 -- verify/genmc_spsc.cpp
    echo "  [GenMC RC11] verify/genmc_chase_lev.cpp"
    nice -n 10 genmc -rc11 -- verify/genmc_chase_lev.cpp
)
S3_STATUS="PASS (3 RC11 models)"
echo ">>> [Stage 3/4] PASS"

# ----------------------------------------------------------------------------
# Stage 4: MuJoCo 4.1.0 Headless Benchmark
# ----------------------------------------------------------------------------
echo ""
echo ">>> [Stage 4/4] MuJoCo 4.1.0 Headless Benchmark"
MUJOCO_BIN=""
if [ -x "${REPO_ROOT}/benchmarks/sector_branch/build/octulip_mujoco_race_server" ]; then
    MUJOCO_BIN="${REPO_ROOT}/benchmarks/sector_branch/build/octulip_mujoco_race_server"
elif command -v octulip_mujoco_race_server >/dev/null 2>&1; then
    MUJOCO_BIN="$(command -v octulip_mujoco_race_server)"
fi

if [ -z "${MUJOCO_BIN}" ]; then
    if [ "${STRICT}" -eq 1 ]; then
        echo "ERROR: octulip_mujoco_race_server not found under --strict mode" >&2
        exit 1
    fi
    S4_STATUS="SKIP (binary absent)"
    echo ">>> [Stage 4/4] SKIP (octulip_mujoco_race_server not present on this Linux host; use --strict to require)"
else
    XML_PATH="${REPO_ROOT}/benchmarks/sector_branch/assets/x2_sim.xml"
    check_mujoco_csv() {
        local csv_file="$1"
        if [ ! -s "${csv_file}" ]; then
            echo "ERROR: Empty or missing MuJoCo CSV: ${csv_file}" >&2
            exit 1
        fi
        awk -F',' '
            NR == 1 { next }
            $2 == "Octulip_Core_TMA" {
                found = 1
                if ($3 + 0 != 2000) {
                    printf("ERROR: Expected 2000 steps in %s, got %s\n", FILENAME, $3) > "/dev/stderr"
                    exit 1
                }
                if ($7 + 0 != 0) {
                    printf("ERROR: Octulip missed_deadlines=%s in %s (expected 0)\n", $7, FILENAME) > "/dev/stderr"
                    exit 1
                }
                if ($10 + 0 != 0) {
                    printf("ERROR: Octulip dropped_telemetry=%s in %s (expected 0)\n", $10, FILENAME) > "/dev/stderr"
                    exit 1
                }
            }
            END {
                if (!found) {
                    printf("ERROR: Octulip_Core_TMA row missing in %s\n", FILENAME) > "/dev/stderr"
                    exit 1
                }
            }
        ' "${csv_file}"
    }

    nice -n 10 "${MUJOCO_BIN}" --xml "${XML_PATH}" --headless --steps=2000 --scenario=0 --csv="${TMP_DIR}/slalom.csv"
    check_mujoco_csv "${TMP_DIR}/slalom.csv"

    nice -n 10 "${MUJOCO_BIN}" --xml "${XML_PATH}" --headless --steps=2000 --scenario=2 --csv="${TMP_DIR}/storm.csv"
    check_mujoco_csv "${TMP_DIR}/storm.csv"

    S4_STATUS="PASS (slalom + storm)"
    echo ">>> [Stage 4/4] PASS"
fi

echo ""
echo "============================================================"
echo " Octulip Artifact Evaluation Summary"
echo "============================================================"
printf "  Stage 1 (Lean 4 Proofs)      : %s\n" "${S1_STATUS}"
printf "  Stage 2 (TLA+ / TLC2)        : %s\n" "${S2_STATUS}"
printf "  Stage 3 (GenMC RC11)         : %s\n" "${S3_STATUS}"
printf "  Stage 4 (MuJoCo Headless)    : %s\n" "${S4_STATUS}"
echo "============================================================"
