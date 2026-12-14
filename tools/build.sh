#!/usr/bin/env bash
set -euo pipefail
project=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
export IDF_PATH="${IDF_PATH:-$project/.deps/esp-idf}"
export IDF_TOOLS_PATH="${IDF_TOOLS_PATH:-$project/.deps/idf-tools}"
export IDF_TARGET=esp32s3
export IDF_COMPONENT_MANAGER=0

rom_path=""
no_package=0
keep_loose=0
release_build=0
idf_args=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --rom)
            if [[ $# -lt 2 ]]; then
                echo "Error: --rom requires a path to a matching Pokéwalker ROM." >&2
                exit 2
            fi
            rom_path="$2"
            shift 2
            ;;
        --rom=*)
            rom_path="${1#--rom=}"
            shift
            ;;
        --release)
            release_build=1
            shift
            ;;
        --no-package)
            no_package=1
            shift
            ;;
        --keep-loose)
            keep_loose=1
            shift
            ;;
        *)
            idf_args+=("$1")
            shift
            ;;
    esac
done

cmake_artwork_args=()
if [[ -n "$rom_path" ]]; then
    artwork_out="$project/assets/local/rom_assets.h"
    python3 "$project/tools/extract_resident.py" "$rom_path" --output "$artwork_out"
    cmake_artwork_args=("-DSW_RESIDENT_ASSETS_HEADER=$artwork_out")
else
    # Reset any cached ROM artwork header so placeholder builds stay clean.
    cmake_artwork_args=("-DSW_RESIDENT_ASSETS_HEADER=")
fi

release=$(head -n 1 "$project/VERSION")
version="$release-dev"
if commit=$(git -C "$project" rev-parse --short=8 HEAD 2>/dev/null); then
    changes=$(git -C "$project" status --porcelain)
    if [[ -n "$changes" ]]; then
        version+="+g$commit.dirty"
    elif [[ $release_build -eq 1 ]] || git -C "$project" tag --points-at HEAD | grep -Fxq "firmware-v$release"; then
        version=$release
    else
        version+="+g$commit"
    fi
fi
if [[ $release_build -eq 1 && $version != "$release" ]]; then
    echo "Use a clean Git checkout for --release or omit it to build a development version." >&2
    exit 2
fi

. "$IDF_PATH/export.sh"
if [[ ${#idf_args[@]} -eq 0 ]]; then
    idf_args=(build)
fi

should_package=0
if [[ $no_package -eq 0 ]]; then
    for arg in "${idf_args[@]}"; do
        if [[ "$arg" == "build" || "$arg" == "all" ]]; then
            should_package=1
            break
        fi
    done
fi

idf.py -C "$project" -B "$project/build/firmware" \
    -DSDKCONFIG="$project/build/firmware/sdkconfig" \
    -DSTICKWALKER_VERSION="$version" \
    "${cmake_artwork_args[@]}" \
    "${idf_args[@]}"

if [[ $should_package -eq 1 ]]; then
    pkg_args=(firmware)
    if [[ $keep_loose -eq 1 ]]; then
        pkg_args+=(--keep-loose)
    fi
    exec python3 "$project/tools/package.py" "${pkg_args[@]}"
fi
