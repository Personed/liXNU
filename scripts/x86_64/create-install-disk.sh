#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -Eeuo pipefail

usage() {
  printf 'Usage: %s OUTPUT.qcow2 SIZE_GIB\n' "${0##*/}" >&2
}

if [[ $# -ne 2 ]]; then
  usage
  exit 2
fi

output_path=$1
size_gib=$2
if [[ -z "$output_path" || ! "$size_gib" =~ ^[1-9][0-9]*$ ]]; then
  usage
  printf 'ERROR: output path must be non-empty and size must be a positive integer GiB value\n' >&2
  exit 2
fi

if ! command -v qemu-img >/dev/null 2>&1; then
  printf 'ERROR: qemu-img is required to create an install disk\n' >&2
  exit 1
fi

output_dir=$(dirname -- "$output_path")
output_name=$(basename -- "$output_path")
if [[ "$output_name" == . || "$output_name" == / || -z "$output_name" ]]; then
  printf 'ERROR: output path must name a file\n' >&2
  exit 2
fi
if [[ ! -d "$output_dir" ]]; then
  printf 'ERROR: output directory does not exist: %s\n' "$output_dir" >&2
  exit 1
fi
output_dir=$(CDPATH= cd -- "$output_dir" && pwd -P)

# Normalize the final component so a trailing slash cannot redirect the
# temporary name or turn a directory into an apparent destination file.
output_path="$output_dir/$output_name"
if [[ -e "$output_path" || -L "$output_path" ]]; then
  printf 'ERROR: refusing to replace existing install disk: %s\n' "$output_path" >&2
  exit 1
fi

# Keep the temporary qcow2 on the same filesystem as the destination. Linking
# it into place is atomic and fails if a file or symlink appeared after the
# initial check, so reruns and concurrent invocations cannot clobber a disk.
temporary_dir=$(mktemp -d -- "$output_dir/.${output_name}.tmp.XXXXXX")
cleanup() {
  rm -rf -- "$temporary_dir"
}
trap cleanup EXIT

temporary_image="$temporary_dir/$output_name"
qemu-img create -q -f qcow2 "$temporary_image" "${size_gib}G"
chmod 600 -- "$temporary_image"
if ! ln -T -- "$temporary_image" "$output_path"; then
  printf 'ERROR: could not publish install disk without replacing a destination: %s\n' "$output_path" >&2
  exit 1
fi

printf 'Created private qcow2 install disk: %s (%s GiB)\n' "$output_path" "$size_gib"
