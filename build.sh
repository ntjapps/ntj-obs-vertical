#!/bin/bash
# Linux tests and Windows build, both in capped Docker containers.
# Nothing is installed on this machine. Result: dist/
#
#   ./build.sh            everything (not the cost table)
#   ./build.sh linux      Linux build, unit tests, integration test, the .deb and the .tar.gz
#   ./build.sh windows    Windows x64 DLL and installer; the installer is tried in Wine. The side panel is built on a
#                         Windows machine (src/dock/panel/build-panel.ps1) and taken from dist/panel/;
#                         NTJ_WITHOUT_PANEL=1 makes an installer without it
#   ./build.sh cost       the table of processor cost: needs a PC that can draw 1920 x 1080 at 60 fps in
#                         software, so it is never part of the normal build
#
# Needs Docker and network access (Ubuntu packages, OBS release files from GitHub).
set -euo pipefail

root=$(cd "$(dirname "$0")" && pwd)
what=${1:-all}
base_image=ubuntu:26.04
linux_image=ntj-obs-linux:2
windows_image=ntj-obs-windows:1
wine_image=ntj-obs-wine:1
caps=(--memory=1500m --memory-swap=1500m --cpus=2)

need_room() {
  local avail
  avail=$(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo)
  if [ "$avail" -lt 2500 ]; then
    echo "Only ${avail} MB of memory is free, 2500 MB are needed. Try again later." >&2
    exit 1
  fi
  if docker ps --format '{{.Image}}' | grep -q 'flutter-cli'; then
    echo "A flutter-cli container is running. Wait until it has finished." >&2
    exit 1
  fi
}

prepare() { # image script
  local image=$1 script=$2
  if docker image inspect "$image" >/dev/null 2>&1; then
    return
  fi
  need_room
  echo "== preparing image $image"
  local name=ntj-obs-prepare-$$
  docker run --name "$name" "${caps[@]}" -v "$root/docker:/prep:ro" "$base_image" bash "/prep/$script"
  docker commit "$name" "$image" >/dev/null
  docker rm "$name" >/dev/null
}

mkdir -p "$root/dist" "$root/.cache"

if [ "$what" = all ] || [ "$what" = linux ] || [ "$what" = cost ]; then
  prepare "$linux_image" prepare-linux.sh
  need_room
  rm -rf "$root/dist/linux" "$root"/dist/*-linux-x86_64.*
  step=all
  [ "$what" = cost ] && step=cost
  # NTJ_CPU_ROWS=threads ./build.sh cost: only x264 with 1 and 2 threads (NTJ_CPU_MAIN=WxHxFPS changes the program)
  docker run --rm "${caps[@]}" -e NTJ_CPU_ROWS -e NTJ_CPU_MAIN -e NTJ_CPU_REPEAT \
    -v "$root:/src:ro" -v "$root/dist:/out" \
    "$linux_image" bash /src/docker/build-linux.sh "$step"
fi

if [ "$what" = all ] || [ "$what" = windows ]; then
  prepare "$windows_image" prepare-windows.sh
  need_room
  rm -rf "$root/dist/windows" "$root/dist/windows-loadtest" "$root"/dist/*-installer.exe
  docker run --rm "${caps[@]}" -e NTJ_WITHOUT_PANEL \
    -v "$root:/src:ro" -v "$root/.cache:/cache" -v "$root/dist:/out" \
    "$windows_image" bash /src/docker/build-windows.sh
  prepare "$wine_image" prepare-wine.sh
  need_room
  docker run --rm --network=none "${caps[@]}" \
    -v "$root:/src:ro" -v "$root/dist:/out:ro" \
    "$wine_image" bash /src/docker/test-installer.sh
  (cd "$root/dist/windows" && python3 -I -m zipfile -c ../ntj-obs-vertical-windows-x64.zip ntj-obs-vertical)
fi

echo "== done, see $root/dist"
