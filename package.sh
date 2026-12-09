#!/usr/bin/env bash
# @file package.sh
# @brief RK3588 发布包打包脚本
#
# 将构建生成的板端发布目录归档为可部署的压缩包。

set -euo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
RELEASE_ROOT="${RELEASE_ROOT:-${PROJECT_DIR}/release}"
ARCHIVE="${RELEASE_ROOT}/lowpower_detection-rk3588.tar.gz"

case "${1:-}" in
    -h|--help)
        printf 'Usage: %s\nCreates %s from the board release.\n' "$0" "${ARCHIVE}"
        exit 0
        ;;
esac
if (( $# )); then
    printf 'Usage: %s\n' "$0" >&2
    exit 1
fi

if [[ ! -d "${RELEASE_ROOT}" ]]; then
    echo 'Board release not found. Run ./build.sh first.' >&2
    exit 1
fi

# Wait for an in-progress publication and serialize writes to the archive.
exec 9>"${RELEASE_ROOT}/.release.lock"
flock -x 9
if [[ ! -x "${RELEASE_ROOT}/lowpower_detection/bin/low_power_detection" ||
      ! -x "${RELEASE_ROOT}/lowpower_detection/run.sh" ]]; then
    echo 'Board release not found. Run ./build.sh first.' >&2
    exit 1
fi

TEMP_ARCHIVE=$(mktemp "${RELEASE_ROOT}/.package.XXXXXX")
trap 'rm -f -- "${TEMP_ARCHIVE}"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
tar -czf "${TEMP_ARCHIVE}" -C "${RELEASE_ROOT}" lowpower_detection
chmod 0644 "${TEMP_ARCHIVE}"
mv -fT -- "${TEMP_ARCHIVE}" "${ARCHIVE}"
printf 'Package: %s\n' "${ARCHIVE}"
