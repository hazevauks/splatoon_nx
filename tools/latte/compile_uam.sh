#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Compile every uam-ready GLSL file from latte_translate into DKSH with
# devkitPro's uam, in parallel. vs_* files are vertex shaders, ps_* pixel.
#
# Usage: compile_uam.sh <glsl dir> <dksh out dir> [jobs]
# Failures keep their log next to the output as <name>.log.
set -u
in_dir=$1
out_dir=$2
jobs=${3:-4}
uam=${UAM:-${DEVKITPRO:-/opt/devkitpro}/tools/bin/uam}
[ -x "$uam" ] || uam="$uam.exe"
mkdir -p "$out_dir"

compile_one() {
    local src=$1 out_dir=$2 uam=$3
    local name stage
    name=$(basename "$src" .glsl)
    case $name in vs_*) stage=vert ;; *) stage=frag ;; esac
    if "$uam" -s "$stage" -o "$out_dir/$name.dksh" "$src" > "$out_dir/$name.log" 2>&1; then
        rm -f -- "$out_dir/$name.log"
        echo ok
    else
        echo fail
    fi
}
export -f compile_one

# xargs appends the file name after the fixed arguments: it arrives as $3.
find "$in_dir" -name '*.glsl' -print0 |
    xargs -0 -n 1 -P "$jobs" bash -c 'compile_one "$3" "$1" "$2"' _ "$out_dir" "$uam" |
    sort | uniq -c
