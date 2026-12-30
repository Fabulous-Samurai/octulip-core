#!/usr/bin/env bash
set -euo pipefail

# Single-command reproducible Zenodo / Academic Artifact staging script (Linux / WSL2 / macOS).
# Builds:
#   - dist/octulip-v<VERSION>-artifact/
#   - dist/octulip-v<VERSION>-artifact.tar.gz
#   - dist/octulip-v<VERSION>-artifact.tar.gz.sha256
# Strictly allowlists open-core files, asserts ZERO_PRIVATE_LEAKS_OK, generates
# SHA256SUMS.txt, and checks ZENODO_TOKEN without performing any external upload.

VERSION="2.4.2"
OUTPUT_DIR=""
LICENSE_PATH="${OCTULIP_LICENSE_FILE:-}"
SKIP_ARCHIVE=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --version)
            VERSION="$2"
            shift 2
            ;;
        --output-dir)
            OUTPUT_DIR="$2"
            shift 2
            ;;
        --license-path)
            LICENSE_PATH="$2"
            shift 2
            ;;
        --skip-archive)
            SKIP_ARCHIVE=1
            shift
            ;;
        -h|--help)
            echo "Usage: $0 [--version 2.4.2] [--output-dir <dir>] [--license-path <file>] [--skip-archive]"
            exit 0
            ;;
        *)
            echo "ERROR: Unknown argument '$1'" >&2
            exit 2
            ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
if [ -z "${OUTPUT_DIR}" ]; then
    OUTPUT_DIR="${REPO_ROOT}/dist"
fi

ARTIFACT_NAME="octulip-v${VERSION}-artifact"
STAGE_DIR="${OUTPUT_DIR}/${ARTIFACT_NAME}"
TAR_PATH="${OUTPUT_DIR}/${ARTIFACT_NAME}.tar.gz"
TAR_SHA_PATH="${TAR_PATH}.sha256"

echo "=== Staging Octulip Core v${VERSION} Zenodo / Academic Artifact ==="
echo "Repo root : ${REPO_ROOT}"
echo "Stage dir : ${STAGE_DIR}"
if [ -n "${ZENODO_TOKEN:-}" ]; then
    echo "ZENODO_TOKEN: set (staging locally only; external deposit disabled)"
else
    echo "ZENODO_TOKEN: not set (staging locally only)"
fi

mkdir -p "${OUTPUT_DIR}"
rm -rf "${STAGE_DIR}" "${TAR_PATH}" "${TAR_SHA_PATH}"
mkdir -p "${STAGE_DIR}"

ALLOWED_TOP_FILES=(
    "CMakeLists.txt"
    "README.md"
    "CHANGELOG.md"
    "CONTRIBUTING.md"
    "CODE_OF_CONDUCT.md"
    "SECURITY.md"
    "RELEASE_NOTES_v2.4.0.md"
    "RELEASE_NOTES_v2.4.1.md"
    "RELEASE_NOTES_v2.4.2.md"
    ".gitignore"
    "LICENSE"
    "CLA.md"
    "COMMERCIAL_LICENSE.md"
)

for f in "${ALLOWED_TOP_FILES[@]}"; do
    if [ -f "${REPO_ROOT}/${f}" ]; then
        cp -p "${REPO_ROOT}/${f}" "${STAGE_DIR}/${f}"
    fi
done

RESOLVED_LICENSE=""
if [ -n "${LICENSE_PATH}" ]; then
    if [ ! -f "${LICENSE_PATH}" ]; then
        echo "ERROR: Specified --license-path / OCTULIP_LICENSE_FILE not found: ${LICENSE_PATH}" >&2
        exit 1
    fi
    RESOLVED_LICENSE="${LICENSE_PATH}"
else
    for cand in "${REPO_ROOT}/LICENSE" "${REPO_ROOT}/dist/octulip-core-example/LICENSE"; do
        if [ -f "${cand}" ]; then
            RESOLVED_LICENSE="${cand}"
            break
        fi
    done
fi
if [ -z "${RESOLVED_LICENSE}" ]; then
    echo "ERROR: Required LICENSE file not found (checked --license-path, OCTULIP_LICENSE_FILE, ${REPO_ROOT}/LICENSE, and ${REPO_ROOT}/dist/octulip-core-example/LICENSE)." >&2
    exit 1
fi
cp -p "${RESOLVED_LICENSE}" "${STAGE_DIR}/LICENSE"
echo "LICENSE   : ${RESOLVED_LICENSE}"

ALLOWED_DIRS=(
    "include"
    "c_api"
    "core"
    "protocol"
    "runtime"
    "storage"
    "supervisor"
    "backend"
    "ecs"
    "simd"
    "security"
    "specs"
    "verify"
    "tests"
    "examples"
    "docs"
    "cmake"
    "packaging"
    "benchmarks"
)

for d in "${ALLOWED_DIRS[@]}"; do
    if [ ! -d "${REPO_ROOT}/${d}" ]; then
        echo "WARNING: Missing allowlisted directory: ${d}" >&2
        continue
    fi
    (
        cd "${REPO_ROOT}"
        find "${d}" \
            \( -type d \( \
                -name ".git" -o \
                -name "__pycache__" -o \
                -name "build" -o \
                -name "build-*" -o \
                -name "build_*" -o \
                -name ".lake" -o \
                -name "mujoco" -o \
                -name "states" -o \
                -name "dist" -o \
                -name "Testing" \
            \) -prune \) -o \
            -type f \
            ! -name "status_report_*.typ" \
            ! -name "status_report_*.pdf" \
            ! -name "*_TTrace_*.bin" \
            ! -name "*_TTrace_*.tla" \
            ! -name "*.tla.bak" \
            ! -name "tla2tools.jar" \
            ! -name "license_manager.hpp" \
            ! -name "ed25519*" \
            ! -name "octulip_ai.cpp" \
            ! -name "octulip_ai.h" \
            ! -name "bach_cli.cpp" \
            ! -name "mamba_cpp_cli.cpp" \
            ! -name "rwkv7_ide_server.cpp" \
            ! -name "octulip_full_showcase.cpp" \
            ! -name "test_bach_engine.cpp" \
            ! -name "test_bandit.cpp" \
            ! -name "test_maestro_petri.cpp" \
            ! -name "test_mamba_hf_engine.cpp" \
            ! -name "test_rwkv7_engine.cpp" \
            ! -name "test_atomic_supervisor.cpp" \
            ! -name "test_sentinel_tcell.cpp" \
            ! -name "test_gpu_dispatch.cpp" \
            ! -name "test_sprint10_ai.cpp" \
            ! -name "test_octulip_industrial_suite.cpp" \
            ! -name "test_model_file_security.cpp" \
            ! -name "test_http_server_security.cpp" \
            ! -name "test_ws_bridge_security.cpp" \
            ! -name "test_cli_capi_security.cpp" \
            ! -name "test_license_lifecycle.cpp" \
            ! -name "fuzz_model_loaders.cpp" \
            ! -name "test_python_tools_security.py" \
            ! -name "private-extensions.yml" \
            ! -name "ros2-stackc-bench.yml" \
            ! -name "sonar-private.properties" \
            ! -name "octulip_keygen.cpp" \
            ! -name "generated-keys-*" \
            ! -name "*.symphony" \
            ! -name "*.hdr" \
            ! -name "*.pyc" \
            ! -name "*.sqlite" \
            ! -name "*.duckdb" \
            ! -name "*.db" \
            -print0 | while IFS= read -r -d '' rel; do
                mkdir -p "${STAGE_DIR}/$(dirname "${rel}")"
                cp -p "${REPO_ROOT}/${rel}" "${STAGE_DIR}/${rel}"
            done
    )
done

for meta in "ARTIFACT_README.md" "CITATION.cff" "zenodo.json"; do
    if [ ! -f "${SCRIPT_DIR}/${meta}" ]; then
        echo "ERROR: Missing artifact metadata file: ${SCRIPT_DIR}/${meta}" >&2
        exit 1
    fi
    cp -p "${SCRIPT_DIR}/${meta}" "${STAGE_DIR}/${meta}"
done

# Ensure LF line endings on staged shell scripts
while IFS= read -r -d '' sh_file; do
    sed -i 's/\r$//' "${sh_file}"
done < <(find "${STAGE_DIR}" -type f -name "*.sh" -print0)

REQUIRED_FILES=(
    "CMakeLists.txt"
    "LICENSE"
    "README.md"
    "ARTIFACT_README.md"
    "CITATION.cff"
    "zenodo.json"
    "verify/artifact_eval.sh"
    "verify/artifact_eval.ps1"
    "security/hardened_codec.hpp"
)
for req in "${REQUIRED_FILES[@]}"; do
    if [ ! -f "${STAGE_DIR}/${req}" ]; then
        echo "ERROR: Missing required staged file: ${req}" >&2
        exit 1
    fi
done

FORBIDDEN_REGEX='^(extensions|paper|ue5|tools|ai|colony|gpu)(/|$)|^(AGENTS|TASKS)\.md$|^docs/status_report_|^security/(license_manager|ed25519_v2)\.hpp$|^c_api/octulip_ai\.(cpp|h)$|^examples/(bach_cli|mamba_cpp_cli|rwkv7_ide_server)\.cpp$|^benchmarks/octulip_full_showcase\.cpp$|^tests/(test_bach_engine|test_bandit|test_maestro_petri|test_mamba_hf_engine|test_rwkv7_engine|test_atomic_supervisor|test_sentinel_tcell|test_gpu_dispatch|test_sprint10_ai|test_octulip_industrial_suite|test_model_file_security|test_http_server_security|test_ws_bridge_security|test_cli_capi_security|test_license_lifecycle|fuzz_model_loaders)\.cpp$|^tests/test_python_tools_security\.py$|^\.github/workflows/(private-extensions|ros2-stackc-bench)\.yml$|^sonar-private\.properties$|^specs/tla2tools\.jar$|^specs/.*_TTrace_|^specs/states/|(^|/)(\.lake|__pycache__)/|^benchmarks/sector_branch/mujoco/|(^|/)(build|build-[^/]+|build_[^/]+|dist)/|generated-keys-|\.(symphony|hdr|pyc)$'

LEAKS=0
STAGED_COUNT=0
while IFS= read -r rel; do
    STAGED_COUNT=$((STAGED_COUNT + 1))
    if [[ "${rel}" =~ ${FORBIDDEN_REGEX} ]]; then
        echo "ERROR: Forbidden file leaked into artifact: ${rel}" >&2
        LEAKS=$((LEAKS + 1))
    fi
done < <(cd "${STAGE_DIR}" && find . -type f | sed 's|^\./||' | LC_ALL=C sort)

if [ "${LEAKS}" -gt 0 ]; then
    echo "ERROR: ${LEAKS} private/forbidden file(s) detected." >&2
    exit 1
fi
echo "ZERO_PRIVATE_LEAKS_OK (${STAGED_COUNT} staged files verified)"

(
    cd "${STAGE_DIR}"
    find . -type f ! -name "SHA256SUMS.txt" | sed 's|^\./||' | LC_ALL=C sort | xargs -d '\n' sha256sum > SHA256SUMS.txt
)
echo "Generated ${STAGE_DIR}/SHA256SUMS.txt"

if [ "${SKIP_ARCHIVE}" -eq 0 ]; then
    tar -C "${OUTPUT_DIR}" -czf "${TAR_PATH}" "${ARTIFACT_NAME}"
    (
        cd "${OUTPUT_DIR}"
        sha256sum "$(basename "${TAR_PATH}")" > "$(basename "${TAR_SHA_PATH}")"
    )
    echo "Archive   : ${TAR_PATH}"
    echo "Checksum  : ${TAR_SHA_PATH}"
    cat "${TAR_SHA_PATH}"
fi
