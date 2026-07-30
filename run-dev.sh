#!/bin/sh
set -eu

project_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build_dir=${LAC_BUILD_DIR:-"$project_dir/build"}
binary="$build_dir/linuxautoclicker"

if [ ! -x "$binary" ]; then
    echo "linuxautoclicker is not built at $binary" >&2
    echo "Run: cmake -S . -B build && cmake --build build" >&2
    exit 1
fi

exec "$binary" "$@"
