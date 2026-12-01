#!/usr/bin/env bash
set -euo pipefail

# Run Low Power Detection on RK3588.
# Usage:
#   ./run.sh --mp4              # use config/mp4.yaml
#   ./run.sh --mp4-one          # use config/mp4_one.yaml
#   ./run.sh --mipi [node]      # generate config for one MIPI camera, default /dev/video44
#   ./run.sh --usb [node]       # generate config for one USB camera, default /dev/video81
#   ./run.sh --mixed            # generate config for MP4 + MIPI + USB
#   ./run.sh --gyro             # enable gyro shake detection (use with other modes)
#   ./run.sh --sweep [mp4] [N]  # run hyperparameter sweep test
#   ./run.sh --config board.yaml
#   APP_PATH=/path/to/low_power_detection ./run.sh --mp4 --gyro

SCRIPT_DIR="$(dirname -- "$(readlink -f -- "${BASH_SOURCE[0]}")")"
PROJECT_DIR="$(dirname -- "${SCRIPT_DIR}")"
if [[ -d "${PROJECT_DIR}/bin" && -d "${PROJECT_DIR}/lib" ]]; then
    APP_PATH="${APP_PATH:-${PROJECT_DIR}/bin/low_power_detection}"
    SWEEP_APP_PATH="${SWEEP_APP_PATH:-${PROJECT_DIR}/tests/test_param_sweep}"
    LIBRARY_DIRS="${PROJECT_DIR}/lib"
else
    RELEASE_DIR="${PROJECT_DIR}/release/lowpower_detection"
    APP_PATH="${APP_PATH:-${RELEASE_DIR}/bin/low_power_detection}"
    SWEEP_APP_PATH="${SWEEP_APP_PATH:-${RELEASE_DIR}/tests/test_param_sweep}"
    LIBRARY_DIRS="${RELEASE_DIR}/lib"
fi
CONFIG_PATH="${LPD_CONFIG:-${PROJECT_DIR}/config/default.yaml}"
MODE="default"
SWEEP_MP4="${PROJECT_DIR}/video/test1.mp4"
SWEEP_MAX_COMBOS=""
MIPI_NODE="${MIPI_NODE:-/dev/video44}"
USB_NODE="${USB_NODE:-/dev/video81}"
APP_OPTIONS=()

usage() {
    cat <<EOF
Usage:
  $0 --mp4
  $0 --mp4-one
  $0 --mipi [video-node]
  $0 --usb [video-node]
  $0 --mixed [mipi-node] [usb-node]
  $0 --sweep [mp4-file] [max-combinations]
  $0 --config <config-file>
  $0 --check
  $0 --help

Options:
  --mp4                 Use config/mp4.yaml for 4 local MP4 files.
  --mp4-one             Use config/mp4_one.yaml for one local MP4 file.
  --mipi [node]         Generate config for one MIPI camera. Default: ${MIPI_NODE}.
  --usb [node]          Generate config for one USB camera. Default: ${USB_NODE}.
  --mixed [mipi] [usb]  Generate config for MP4 + MIPI + USB.
  --gyro                Enable gyro shake detection (use with other modes).
  --sweep               Run hyperparameter sweep test. Default MP4: video/test1.mp4.
  -c, --config <file>    Use a YAML or legacy .config file.
  --check               Check shared libraries on the board without starting capture.
  -h, --help            Show this help.

Environment:
  APP_PATH=/path/to/low_power_detection    Override executable path.
  SWEEP_APP_PATH=/path/to/test_param_sweep Override sweep executable path.
  LPD_CONFIG=/path/to/board.yaml           Override the default configuration.
  MIPI_NODE=/dev/videoX                    Default node used by --mipi/--mixed.
  USB_NODE=/dev/videoX                     Default node used by --usb/--mixed.
EOF
}

write_camera() {
    local mode="$1" node="$2" rotation="$3"
    if [[ "${node}" == *$'\n'* || "${node}" == *$'\r'* ]]; then
        echo "Invalid ${mode} device path" >&2
        return 1
    fi
    printf "  - mode: %s\n    url: '%s'\n    mirror: true\n    rotation: %s\n" \
        "${mode}" "${node//\'/\'\'}" "${rotation}"
}

generate_config() {
    cat <<'EOF'
detection:
  alert_frame_skip: 5
tracker:
  min_hits: 3
  max_age: 30
streaming:
  rtmp:
    enabled: false
file_sender:
  enabled: true
gyro:
  enabled: true
cameras:
EOF
    case "$1" in
        mipi) write_camera mipi "${MIPI_NODE}" 180 ;;
        usb) write_camera usb "${USB_NODE}" 180 ;;
        mixed)
            printf '  - mode: file\n    url: video/test1.mp4\n'
            write_camera mipi "${MIPI_NODE}" 180 || return 1
            write_camera usb "${USB_NODE}" 270
            ;;
    esac
}

absolute_path() {
    if [[ "$1" == /* ]]; then
        printf '%s\n' "$1"
    else
        printf '%s/%s\n' "${PWD}" "$1"
    fi
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --mp4)
            MODE="mp4"
            CONFIG_PATH="${PROJECT_DIR}/config/mp4.yaml"
            shift
            ;;
        --mp4-one)
            MODE="mp4-one"
            CONFIG_PATH="${PROJECT_DIR}/config/mp4_one.yaml"
            shift
            ;;
        --mipi)
            MODE="mipi"
            shift
            if [[ $# -gt 0 && "$1" == /dev/video* ]]; then
                MIPI_NODE="$1"
                shift
            fi
            ;;
        --usb)
            MODE="usb"
            shift
            if [[ $# -gt 0 && "$1" == /dev/video* ]]; then
                USB_NODE="$1"
                shift
            fi
            ;;
        --mixed)
            MODE="mixed"
            shift
            if [[ $# -gt 0 && "$1" == /dev/video* ]]; then
                MIPI_NODE="$1"
                shift
            fi
            if [[ $# -gt 0 && "$1" == /dev/video* ]]; then
                USB_NODE="$1"
                shift
            fi
            ;;
        --sweep)
            MODE="sweep"
            shift
            if [[ $# -gt 0 && "$1" != -* ]]; then
                SWEEP_MP4="$1"
                shift
            fi
            if [[ $# -gt 0 && "$1" != -* ]]; then
                SWEEP_MAX_COMBOS="$1"
                shift
            fi
            ;;
        --check)
            MODE="check"
            shift
            ;;
        --gyro)
            APP_OPTIONS+=(--gyro)
            shift
            ;;
        -c|--config)
            if [[ $# -lt 2 || "$2" == -* ]]; then
                echo "Missing value for $1" >&2
                usage
                exit 1
            fi
            MODE="custom"
            CONFIG_PATH="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown argument: $1" >&2
            usage
            exit 1
            ;;
    esac
done

export LD_LIBRARY_PATH="${LIBRARY_DIRS}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

if [[ "${MODE}" == "sweep" ]]; then
    SWEEP_APP_PATH=$(absolute_path "${SWEEP_APP_PATH}")
    SWEEP_MP4=$(absolute_path "${SWEEP_MP4}")
    if [[ ! -x "${SWEEP_APP_PATH}" ]]; then
        echo "Sweep executable not found or not executable: ${SWEEP_APP_PATH}" >&2
        echo "Build and package with ./build.sh --tests to include the sweep tool." >&2
        exit 1
    fi

    if [[ ! -f "${SWEEP_MP4}" ]]; then
        echo "Sweep MP4 file not found: ${SWEEP_MP4}" >&2
        exit 1
    fi

    if [[ ! -f "${PROJECT_DIR}/models/person_detect.rknn" ]]; then
        echo "Warning: model file not found: ${PROJECT_DIR}/models/person_detect.rknn" >&2
    fi

    cd "${PROJECT_DIR}"
    echo "Running mode: sweep"
    if [[ -n "${SWEEP_MAX_COMBOS}" ]]; then
        echo "Running: ${SWEEP_APP_PATH} ${SWEEP_MP4} ${SWEEP_MAX_COMBOS}"
        exec "${SWEEP_APP_PATH}" "${SWEEP_MP4}" "${SWEEP_MAX_COMBOS}"
    else
        echo "Running: ${SWEEP_APP_PATH} ${SWEEP_MP4}"
        exec "${SWEEP_APP_PATH}" "${SWEEP_MP4}"
    fi
fi

APP_PATH=$(absolute_path "${APP_PATH}")
if [[ ! -x "${APP_PATH}" ]]; then
    echo "Executable not found or not executable: ${APP_PATH}" >&2
    echo "Please build first: ./build.sh" >&2
    exit 1
fi

if [[ "${MODE}" == "check" ]]; then
    status=0
    dependencies=$(LC_ALL=C ldd "${APP_PATH}" 2>&1) || status=$?
    printf '%s\n' "${dependencies}"
    if [[ "${dependencies}" == *"not found"* ]]; then
        exit 1
    fi
    exit "${status}"
fi

CONFIG_PATH=$(absolute_path "${CONFIG_PATH}")

if [[ ! -f "${PROJECT_DIR}/models/person_detect.rknn" ]]; then
    echo "Warning: model file not found: ${PROJECT_DIR}/models/person_detect.rknn" >&2
    echo "If your config uses another model_path, ignore this warning." >&2
fi

cd "${PROJECT_DIR}"
echo "Running mode: ${MODE}"

case "${MODE}" in
    mipi|usb|mixed)
        config_yaml=$(generate_config "${MODE}")
        echo "Running: ${APP_PATH} with generated YAML"
        exec "${APP_PATH}" -c /dev/fd/3 "${APP_OPTIONS[@]}" 3<<<"${config_yaml}"
        ;;
esac

if [[ ! -f "${CONFIG_PATH}" ]]; then
    echo "Config file not found: ${CONFIG_PATH}" >&2
    exit 1
fi
echo "Running: ${APP_PATH} -c ${CONFIG_PATH}"
exec "${APP_PATH}" -c "${CONFIG_PATH}" "${APP_OPTIONS[@]}"
