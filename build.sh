#!/usr/bin/env bash
# @file build.sh
# @brief RK3588 交叉构建脚本
#
# 配置交叉编译和可选测试，并生成可独立验收的板端发布目录。

set -euo pipefail
shopt -s nullglob

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${BUILD_DIR:-${PROJECT_DIR}/build-jammy}"
BUILD_TESTS=OFF
BUILD_FLAGS=()

for option in "$@"; do
    case "${option}" in
        --tests) BUILD_TESTS=ON ;;
        --clean) BUILD_FLAGS+=(--clean-first) ;;
        -h|--help)
            printf 'Usage: %s [--tests] [--clean]\nBuild for RK3588 Ubuntu 22.04 from x86_64 Linux or WSL.\nTOOLCHAIN_DIR can point to the Arm GNU toolchain root or its bin directory.\n' "$0"
            exit 0
            ;;
        *) printf 'Unknown option: %s\n' "${option}" >&2; exit 1 ;;
    esac
done

if [[ "$(uname -sm)" != "Linux x86_64" ]]; then
    echo 'Run this build on x86_64 Linux or WSL.' >&2
    exit 1
fi

extract_archive() {
    local archive="$1" destination="$2" temporary
    if [[ -d "${destination}" ]]; then return; fi
    temporary=$(mktemp -d "${destination}.XXXXXX")
    if ! tar -xf "${archive}" -C "${temporary}" ||
       ! mv -T -- "${temporary}" "${destination}"; then
        rm -rf -- "${temporary}"
        return 1
    fi
}

# Use the target sysroot shipped with Arm GNU 11.3 for the board's glibc 2.35.
TOOLCHAIN_DIR="${TOOLCHAIN_DIR:-/opt/toolchains/arm-gnu-toolchain-11.3.rel1-x86_64-aarch64-none-linux-gnu}"
if [[ -x "${TOOLCHAIN_DIR}/bin/aarch64-none-linux-gnu-g++" ]]; then
    TOOLCHAIN_DIR="${TOOLCHAIN_DIR}/bin"
fi
if [[ ! -x "${TOOLCHAIN_DIR}/aarch64-none-linux-gnu-g++" ||
      ! -x "${TOOLCHAIN_DIR}/aarch64-none-linux-gnu-readelf" ]]; then
    printf 'Arm GNU toolchain not found in %s. Set TOOLCHAIN_DIR to its root or bin directory.\n' "${TOOLCHAIN_DIR}" >&2
    exit 1
fi
CROSS="$(realpath -- "${TOOLCHAIN_DIR}")/aarch64-none-linux-gnu-"

mkdir -p -- "${BUILD_DIR}"
BUILD_DIR=$(realpath -- "${BUILD_DIR}")
SDK_ARCHIVE="${PROJECT_DIR}/thirdparty/rk3588-jammy/dependencies.tar.gz"
sdk_digest=$(sha256sum < "${SDK_ARCHIVE}")
SDK_DIR="${BUILD_DIR}/sdk-${sdk_digest:0:12}"
extract_archive "${SDK_ARCHIVE}" "${SDK_DIR}"
for group in rknn mpp rga ffmpeg-lite; do
    ln -sfnT -- "${PROJECT_DIR}/thirdparty/${group}/include" "${SDK_DIR}/${group}/include"
done

CONFIGURE_FLAGS=()
if [[ -f "${BUILD_DIR}/CMakeCache.txt" ]]; then
    previous_compiler=$(sed -n 's/^CMAKE_CXX_COMPILER:[^=]*=//p' "${BUILD_DIR}/CMakeCache.txt")
    if [[ -n "${previous_compiler}" && "${previous_compiler}" != "${CROSS}g++" ]]; then
        echo 'Compiler path changed. Refreshing the CMake cache.'
        CONFIGURE_FLAGS+=(--fresh)
    fi
fi

cmake -S "${PROJECT_DIR}" -B "${BUILD_DIR}" "${CONFIGURE_FLAGS[@]}" \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_CXX_COMPILER="${CROSS}g++" -DCMAKE_BUILD_TYPE=Release -DCMAKE_SKIP_RPATH=ON \
    -DRKNN_PATH="${SDK_DIR}/rknn" -DMPP_PATH="${SDK_DIR}/mpp" -DRGA_PATH="${SDK_DIR}/rga" \
    -DFFMPEG_PATH="${SDK_DIR}/ffmpeg-lite" -DOPENCV_PATH="${SDK_DIR}/opencv4-1" \
    -DBUILD_TESTS="${BUILD_TESTS}"
cmake --build "${BUILD_DIR}" --parallel "${JOBS:-$(nproc)}" "${BUILD_FLAGS[@]}"

RUNTIME_LIBS=(
    "${SDK_DIR}"/opencv4-1/lib/libopencv_*.so.4.5
    "${SDK_DIR}/rga/lib/librga.so"
)
versions=$("${CROSS}readelf" --version-info "${BUILD_DIR}/low_power_detection" "${RUNTIME_LIBS[@]}")
for limit in GLIBC_2.35 GLIBCXX_3.4.30; do
    pattern="${limit%_*}_[0-9.]+"
    newest=$(printf '%s\n' "${limit}" "${versions}" | grep -oE "${pattern}" | sort -Vu | tail -1)
    if [[ "${newest}" != "${limit}" ]]; then
        printf 'Board ABI limit is %s, but the build requires %s.\n' "${limit}" "${newest}" >&2
        exit 1
    fi
done

# 实验可在独立发布目录验收，保留既有板端发布包。
RELEASE_ROOT="${RELEASE_ROOT:-${PROJECT_DIR}/release}"
RELEASE_DIR="${RELEASE_ROOT}/lowpower_detection"
mkdir -p -- "${RELEASE_ROOT}"
WORK_DIR=$(mktemp -d "${RELEASE_ROOT}/.stage.XXXXXX")
STAGE_DIR="${WORK_DIR}/lowpower_detection"
cleanup() {
    if [[ -e "${WORK_DIR}/previous" && ! -e "${RELEASE_DIR}" ]]; then
        mv -T -- "${WORK_DIR}/previous" "${RELEASE_DIR}" || return
    fi
    rm -rf -- "${WORK_DIR}"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

install -d -- "${STAGE_DIR}"/{bin,lib,script,config,models,video,clips,log,licenses}
install -m 0755 -- "${BUILD_DIR}/low_power_detection" "${STAGE_DIR}/bin/"
install -m 0755 -- "${PROJECT_DIR}"/script/{run.sh,run_mp4.sh} "${STAGE_DIR}/script/"
ln -s -- script/run.sh "${STAGE_DIR}/run.sh"
install -m 0644 -- "${RUNTIME_LIBS[@]}" "${STAGE_DIR}/lib/"
install -m 0644 -- "${PROJECT_DIR}"/config/*.{yaml,yml,config} "${STAGE_DIR}/config/"
install -m 0644 -- "${PROJECT_DIR}"/models/*.rknn "${STAGE_DIR}/models/"
install -m 0644 -- "${PROJECT_DIR}/LICENSE" "${PROJECT_DIR}"/thirdparty/licenses/* "${STAGE_DIR}/licenses/"
install -m 0644 -- "${PROJECT_DIR}/thirdparty/stb_image/LICENSE" "${STAGE_DIR}/licenses/stb-image-LICENSE"

if [[ "${BUILD_TESTS}" == ON ]]; then
    install -d -- "${STAGE_DIR}/tests"
    install -d -- "${STAGE_DIR}/experiments/w05_d"
    install -m 0755 -- "${PROJECT_DIR}"/test/{run_w04_exp04_on_board.sh,run_w05_exp_d_on_board.sh,report_w05_exp_d.py} \
        "${STAGE_DIR}/experiments/w05_d/"
    for test_binary in "${BUILD_DIR}"/test/test_*; do
        if [[ -f "${test_binary}" && -x "${test_binary}" ]]; then
            install -m 0755 -- "${test_binary}" "${STAGE_DIR}/tests/"
        fi
    done
fi

for source in "${PROJECT_DIR}"/video/*.mp4 "${PROJECT_DIR}"/videos/*.mp4; do
    target="${STAGE_DIR}/video/${source##*/}"
    if [[ ! -e "${target}" ]]; then
        install -m 0644 -- "${source}" "${target}"
    fi
done
if [[ ! -f "${STAGE_DIR}/video/test1.mp4" && -f "${STAGE_DIR}/video/people_crossing.mp4" ]]; then
    ln -- "${STAGE_DIR}/video/people_crossing.mp4" "${STAGE_DIR}/video/test1.mp4"
fi

exec 9>"${RELEASE_ROOT}/.release.lock"
flock -x 9
if [[ -e "${RELEASE_DIR}" || -L "${RELEASE_DIR}" ]]; then
    mv -T -- "${RELEASE_DIR}" "${WORK_DIR}/previous"
fi
mv -T -- "${STAGE_DIR}" "${RELEASE_DIR}"
printf 'Board release: %s\n' "${RELEASE_DIR}"
