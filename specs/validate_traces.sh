#!/usr/bin/env bash
set -euo pipefail

# Octulip Core — TLA+ NDJSON Runtime Trace Validation Gate (Milestone H2)
# 1. Verifies Java >= 11 runtime.
# 2. Ensures pinned tla2tools-v1.8.0.jar (v1.8.0) & CommunityModules-deps.jar (202612160103)
#    are present and SHA-256 verified.
# 3. Builds octulip_tla_trace_emitter with -DOCTULIP_HEADER_ONLY=ON
#    -DOCTULIP_BUILD_TRACE_EMITTER=ON (-j 4) and emits NDJSON traces.
# 4. Validates both positive traces via TLC2 (non-empty Len(Trace) > 0).
# 5. Validates 2 negative-control corrupted NDJSON traces fail with exit != 0.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
SPECS_DIR="${REPO_ROOT}/specs"

TLA_JAR="${SPECS_DIR}/tla2tools-v1.8.0.jar"
TLA_URL="https://github.com/tlaplus/tlaplus/releases/download/v1.8.0/tla2tools.jar"
TLA_SHA256="31fe0a81bb10c68f42b1a3fbfb9b3134122e866bfe6191869291b4d41a55191c"

COMM_JAR="${SPECS_DIR}/CommunityModules-deps.jar"
COMM_URL="https://github.com/tlaplus/CommunityModules/releases/download/202612160103/CommunityModules-deps.jar"
COMM_SHA256="60d010f11a2711cd9848d52add7cee0493e235e6b67f00b078c594626cf48eb8"

if ! command -v java >/dev/null 2>&1; then
    echo "ERROR: 'java' not found in PATH (Java >= 11 required)" >&2
    exit 1
fi

JAVA_VER_LINE="$(java -version 2>&1 | head -n 1)"
JAVA_VER_STR="$(printf '%s\n' "${JAVA_VER_LINE}" | sed -n 's/.*version "\([^"]*\)".*/\1/p')"
JAVA_MAJOR="${JAVA_VER_STR%%.*}"
if [ -z "${JAVA_MAJOR}" ] || ! [[ "${JAVA_MAJOR}" =~ ^[0-9]+$ ]] || [ "${JAVA_MAJOR}" -lt 11 ]; then
    echo "ERROR: Java >= 11 required, found '${JAVA_VER_LINE}'" >&2
    exit 1
fi
echo "Using Java ${JAVA_VER_STR} (${JAVA_VER_LINE})"

ensure_jar() {
    local jar_path="$1" url="$2" expected_sha="$3" label="$4"
    if [ ! -f "${jar_path}" ]; then
        echo "Downloading ${label} to ${jar_path}..."
        curl -fsSL -o "${jar_path}.tmp" "${url}"
        mv "${jar_path}.tmp" "${jar_path}"
    fi
    if ! printf '%s  %s\n' "${expected_sha}" "${jar_path}" | sha256sum -c -; then
        echo "ERROR: SHA-256 verification failed for ${jar_path}" >&2
        exit 1
    fi
}

ensure_jar "${TLA_JAR}" "${TLA_URL}" "${TLA_SHA256}" "tla2tools.jar v1.8.0"
ensure_jar "${COMM_JAR}" "${COMM_URL}" "${COMM_SHA256}" "CommunityModules-deps.jar 202612160103"

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/octulip_tla_trace.XXXXXX")"
cleanup() {
    rm -rf "${TMP_DIR}"
}
trap cleanup EXIT

BUILD_DIR="${TMP_DIR}/build"
TRACE_DIR="${TMP_DIR}/traces"
mkdir -p "${TRACE_DIR}"

CMAKE_ARGS=(
    -S "${REPO_ROOT}"
    -B "${BUILD_DIR}"
    -DCMAKE_BUILD_TYPE=RelWithDebInfo
    -DOCTULIP_HEADER_ONLY=ON
    -DOCTULIP_BUILD_TRACE_EMITTER=ON
)
if command -v ninja >/dev/null 2>&1; then
    CMAKE_ARGS+=(-G Ninja)
fi
if command -v clang >/dev/null 2>&1 && command -v clang++ >/dev/null 2>&1; then
    CMAKE_ARGS+=(-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++)
fi

echo "=== Configuring & building octulip_tla_trace_emitter ==="
cmake "${CMAKE_ARGS[@]}"
cmake --build "${BUILD_DIR}" --target octulip_tla_trace_emitter -j 4

EMITTER_BIN="${BUILD_DIR}/octulip_tla_trace_emitter"
if [ ! -x "${EMITTER_BIN}" ] && [ -x "${BUILD_DIR}/octulip_tla_trace_emitter.exe" ]; then
    EMITTER_BIN="${BUILD_DIR}/octulip_tla_trace_emitter.exe"
fi
if [ ! -x "${EMITTER_BIN}" ]; then
    echo "ERROR: Built octulip_tla_trace_emitter binary not found in ${BUILD_DIR}" >&2
    exit 1
fi

echo "=== Emitting NDJSON runtime traces ==="
"${EMITTER_BIN}" --out-dir "${TRACE_DIR}"

CHASE_LEV_TRACE="${TRACE_DIR}/chase_lev_trace.ndjson"
SUPERVISOR_TRACE="${TRACE_DIR}/supervisor_trace.ndjson"

if [ ! -s "${CHASE_LEV_TRACE}" ] || [ ! -s "${SUPERVISOR_TRACE}" ]; then
    echo "ERROR: Emitted NDJSON trace(s) missing or empty in ${TRACE_DIR}" >&2
    exit 1
fi
echo "Chase-Lev trace lines : $(wc -l < "${CHASE_LEV_TRACE}")"
echo "Supervisor trace lines: $(wc -l < "${SUPERVISOR_TRACE}")"

CP_SEP=":"
TLA_JAR_CP="${TLA_JAR}"
COMM_JAR_CP="${COMM_JAR}"
to_host_path() { printf '%s' "$1"; }
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        CP_SEP=";"
        if command -v cygpath >/dev/null 2>&1; then
            to_host_path() { cygpath -m "$1"; }
            TLA_JAR_CP="$(to_host_path "${TLA_JAR}")"
            COMM_JAR_CP="$(to_host_path "${COMM_JAR}")"
        fi
        ;;
esac
CLASSPATH="${TLA_JAR_CP}${CP_SEP}${COMM_JAR_CP}"

run_tlc_positive() {
    local name="$1" cfg="$2" tla="$3" trace_file="$4"
    local host_trace host_metadir
    host_trace="$(to_host_path "${trace_file}")"
    host_metadir="$(to_host_path "${TMP_DIR}/tlc_${name}")"
    echo "=== TLC2 Trace [PASS expected]: ${name} ==="
    (
        cd "${SPECS_DIR}"
        TRACE_PATH="${host_trace}" java -XX:+UseParallelGC -cp "${CLASSPATH}" tlc2.TLC \
            -workers 1 -cleanup -metadir "${host_metadir}" \
            -config "${cfg}" "${tla}"
    )
}

run_tlc_negative() {
    local name="$1" cfg="$2" tla="$3" trace_file="$4"
    local host_trace host_metadir out rc
    host_trace="$(to_host_path "${trace_file}")"
    host_metadir="$(to_host_path "${TMP_DIR}/tlc_neg_${name}")"
    echo "=== TLC2 Trace [NEGATIVE CONTROL expected FAIL]: ${name} ==="
    set +e
    out="$(
        cd "${SPECS_DIR}" && \
        TRACE_PATH="${host_trace}" java -XX:+UseParallelGC -cp "${CLASSPATH}" tlc2.TLC \
            -workers 1 -cleanup -metadir "${host_metadir}" \
            -config "${cfg}" "${tla}" 2>&1
    )"
    rc=$?
    set -e
    if [ "${rc}" -eq 0 ]; then
        echo "${out}"
        echo "ERROR: Negative control ${name} unexpectedly exited 0!" >&2
        exit 1
    fi
    echo "Negative control ${name} properly rejected by TLC2 (exit=${rc})."
}

run_tlc_positive "ChaseLevTrace" "ChaseLevTrace.cfg" "ChaseLevTrace.tla" "${CHASE_LEV_TRACE}"
run_tlc_positive "OctulipSupervisorTrace" "OctulipSupervisorTrace.cfg" "OctulipSupervisorTrace.tla" "${SUPERVISOR_TRACE}"

# Negative Control 1: Duplicate handover in ChaseLev (thief steals task 1 after owner popped task 1)
CHASE_LEV_BAD="${TRACE_DIR}/chase_lev_bad.ndjson"
cat << 'EOF' > "${CHASE_LEV_BAD}"
{"event":"Push","actor":"owner","task":1,"b":0,"t":0,"won":true,"top":0,"bottom":1}
{"event":"StealReadTop","actor":"thief1","task":0,"b":0,"t":0,"won":false,"top":0,"bottom":1}
{"event":"StealReadBottom","actor":"thief1","task":1,"b":1,"t":0,"won":true,"top":0,"bottom":1}
{"event":"OwnerPopDecBottom","actor":"owner","task":0,"b":0,"t":0,"won":false,"top":0,"bottom":0}
{"event":"OwnerPopReadTop","actor":"owner","task":0,"b":0,"t":0,"won":false,"top":0,"bottom":0}
{"event":"OwnerPopResolve","actor":"owner","task":1,"b":0,"t":0,"won":true,"top":1,"bottom":1}
{"event":"StealCommit","actor":"thief1","task":1,"b":0,"t":0,"won":true,"top":2,"bottom":1}
EOF
run_tlc_negative "ChaseLevDuplicateHandover" "ChaseLevTrace.cfg" "ChaseLevTrace.tla" "${CHASE_LEV_BAD}"

# Negative Control 2: Premature harvest swap on a bridge-leased petal in OctulipSupervisor
SUPERVISOR_BAD="${TRACE_DIR}/supervisor_bad.ndjson"
cat << 'EOF' > "${SUPERVISOR_BAD}"
{"event":"BeginFeed","pool":0,"petal":0,"edge":0,"swap_pool":-1,"swap_petal":-1,"state":1,"bridge_leases":0}
{"event":"CommitFeedBegin","pool":0,"petal":0,"edge":0,"swap_pool":-1,"swap_petal":-1,"state":10,"bridge_leases":0}
{"event":"CommitFeedEnd","pool":0,"petal":0,"edge":0,"swap_pool":-1,"swap_petal":-1,"state":2,"bridge_leases":0}
{"event":"BeginGrain","pool":0,"petal":0,"edge":0,"swap_pool":-1,"swap_petal":-1,"state":3,"bridge_leases":0}
{"event":"CommitGrainBegin","pool":0,"petal":0,"edge":0,"swap_pool":-1,"swap_petal":-1,"state":30,"bridge_leases":0}
{"event":"CommitGrainEnd","pool":0,"petal":0,"edge":0,"swap_pool":-1,"swap_petal":-1,"state":4,"bridge_leases":0}
{"event":"BridgeAcquirePreInc","pool":0,"petal":-1,"edge":1,"swap_pool":-1,"swap_petal":-1,"state":0,"bridge_leases":1}
{"event":"BridgeAcquireHit","pool":0,"petal":0,"edge":1,"swap_pool":-1,"swap_petal":-1,"state":7,"bridge_leases":1}
{"event":"BeginHarvestSwap","pool":0,"petal":0,"edge":0,"swap_pool":-1,"swap_petal":-1,"state":6,"bridge_leases":1}
EOF
run_tlc_negative "SupervisorPrematureHarvestOnLeased" "OctulipSupervisorTrace.cfg" "OctulipSupervisorTrace.tla" "${SUPERVISOR_BAD}"

echo "=== TLA+ TRACE VALIDATION GATE PASSED (2 positive PASS + 2 negative controls rejected) ==="
