#!/bin/bash
# Runs inside the Linux container.
#   /src   the project (read only)
#   /out   result
# Builds with -Wall -Wextra -Werror, runs the unit tests and the tests of the side panel, then runs the plugin in a
# real libobs, also with a stand-in for the side panel.
#   (no argument)   build, unit tests, composer test, headless test, then the packages (packaging/linux/package.sh)
#   cost            the cost table only: it needs a PC that can draw 1920 x 1080 at 60 frames per second in software,
#                   so it is not part of the normal build (./build.sh cost)
set -euo pipefail

what=${1:-all}

work=$(mktemp -d /tmp/ntj-linux.XXXXXX)
obs_version=$(pkg-config --modversion libobs 2>/dev/null || dpkg-query -W -f='${Version}' libobs-dev)
echo "== libobs headers: $obs_version"

cmake -S /src -B "$work/build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS="-Werror" \
  -DNTJ_BUILD_HEADLESS_TEST=ON \
  -DCMAKE_INSTALL_PREFIX=/out/linux
cmake --build "$work/build" -j2
cmake --install "$work/build" --strip

if [ "$what" = all ]; then
  echo "== the side panel, built from the same sources with the Qt of this system, without a screen"
  cmake -S /src/src/dock/panel -B "$work/panel" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS="-Werror" \
    -DNTJ_PANEL_NAME=ntj-obs-vertical-panel \
    -DNTJ_PANEL_TESTS=ON
  cmake --build "$work/panel" -j2
  timeout 120 "$work/panel/panel_text_test"
  rm -rf /out/panel-pictures-linux
  QT_QPA_PLATFORM=offscreen timeout 180 "$work/panel/panel_test" /out/panel-pictures-linux

  echo "== unit tests"
  timeout 120 "$work/build/unit_tests"

  echo "== unit tests of what each system does in its own way"
  timeout 120 "$work/build/platform_test"

  echo "== unit tests of the NTJ Doctor's section"
  timeout 120 "$work/build/doctor_unit_tests"

  if [ -x "$work/build/compose_test" ]; then
    echo "== composer test"
    timeout 300 xvfb-run -a -s "-screen 0 1280x720x24" "$work/build/compose_test" "$work/scratch-compose"
  fi

  echo "== headless test: the plugin in a real libobs, local RTMP receivers, ffprobe"
  mkdir -p "$work/scratch"
  timeout 900 xvfb-run -a -s "-screen 0 1280x720x24" \
    "$work/build/headless_test" \
    /out/linux/ntj-obs-vertical/bin/64bit/ntj-obs-vertical.so \
    /out/linux/ntj-obs-vertical/data \
    "$work/scratch"

  echo "== headless test: the plugin with a stand-in for the side panel"
  for mode in panel panel-bad panel-used; do
    NTJ_STUB_PANEL="$work/build/stub_panel.so" timeout 300 xvfb-run -a -s "-screen 0 1280x720x24" \
      "$work/build/headless_test" \
      /out/linux/ntj-obs-vertical/bin/64bit/ntj-obs-vertical.so \
      /out/linux/ntj-obs-vertical/data \
      "$work/scratch-$mode" "$mode"
  done

  echo "== packages"
  bash /src/packaging/linux/package.sh /out/linux "$work/panel/ntj-obs-vertical-panel.so" /out
fi

if [ "$what" = cost ]; then
  # What it costs, with a 1920 x 1080 program at 60 frames per second (the numbers go into the README)
  echo "== headless test: the cost table"
  rm -rf "$work/scratch"; mkdir -p "$work/scratch"
  timeout 1500 xvfb-run -a -s "-screen 0 1920x1080x24" \
    "$work/build/headless_test" \
    /out/linux/ntj-obs-vertical/bin/64bit/ntj-obs-vertical.so \
    /out/linux/ntj-obs-vertical/data \
    "$work/scratch" cpu
fi
rm -rf "$work"
