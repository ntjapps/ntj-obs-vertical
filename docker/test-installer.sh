#!/bin/bash
# Runs inside the Wine container.
#   /src   the project (read only)
#   /out   result of build-windows.sh (read only)
# Installs, updates and removes the plugin silently and checks the files and the registry.
set -euo pipefail

setup=$(ls /out/ntj-obs-vertical-*-installer.exe)
export WINEPREFIX=/tmp/wine WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml="
plugin="$WINEPREFIX/drive_c/ProgramData/obs-studio/plugins/ntj-obs-vertical"
ours='HKLM\Software\Microsoft\Windows\CurrentVersion\Uninstall\ntj-obs-vertical'
obs='HKLM\Software\Microsoft\Windows\CurrentVersion\Uninstall\OBS Studio'

fail() { echo "FAIL: $1"; exit 1; }
run() { timeout 60 wine "$@"; }
installed_version() { (run reg query "$ours" /reg:64 /v DisplayVersion 2>/dev/null || true) | tr -d '\r' | awk '/DisplayVersion/ {print $3}'; }
pretend_obs() { run reg add "$obs" /reg:32 /v DisplayVersion /d "$1" /f >/dev/null; }
files() { (cd "$plugin" && find . -type f | LC_ALL=C sort | tr '\n' ' '); }
built=/out/windows/ntj-obs-vertical
panel=
[ ! -f "$built/ntj-obs-vertical-panel.dll" ] || panel='./ntj-obs-vertical-panel.dll '
all="./LICENSE ./THIRD_PARTY_NOTICES.md ./data/locale/en-US.ini $panel./ntj-obs-vertical.dll ./uninstall.exe "

timeout 120 wineboot -i >/tmp/wineboot.log 2>&1 || { code=$?; cat /tmp/wineboot.log; fail "Wine does not start (exit code $code, 124 is the time limit)"; }

echo "== the DLL loads with its imports, next to the DLLs of OBS"
if [ -d /out/windows-loadtest ]; then
  rm -rf /tmp/lt && cp -r /out/windows-loadtest /tmp/lt && cd /tmp/lt
  code=0; timeout 120 wine loadtest.exe obs.dll obs-frontend-api.dll ntj-obs-vertical.dll || code=$?
  cd /
  if [ "$code" -eq 10 ]; then
    echo "SKIPPED: Wine cannot load obs.dll itself, so the plugin was not tried"
  elif [ "$code" -ne 0 ]; then
    fail "the plugin DLL does not load (exit code $code)"
  fi
  if [ -n "$panel" ]; then
    echo "== the side panel loads with OBS's Qt"
    cd /tmp/lt
    code=0; timeout 120 wine loadtest.exe --panel Qt6Core.dll Qt6Gui.dll Qt6Widgets.dll ntj-obs-vertical-panel.dll || code=$?
    cd /
    if [ "$code" -eq 10 ]; then
      echo "SKIPPED: Wine cannot load Qt itself, so the panel was not tried (the Windows machine does that)"
    elif [ "$code" -ne 0 ]; then
      fail "the panel DLL does not load (exit code $code)"
    fi
  fi
else
  echo "SKIPPED: no files for the load test"
fi

echo "== an OBS that is too old is refused"
pretend_obs 32.1.2
code=0; run "$setup" /S || code=$?
[ "$code" -eq 3 ] || fail "exit code $code instead of 3"
[ ! -e "$plugin" ] || fail "files were installed"

echo "== installs"
pretend_obs 33.0.3
run "$setup" /S || fail "exit code $?"
[ "$(files)" = "$all" ] || fail "files are $(files)"
cmp "$plugin/ntj-obs-vertical.dll" "$built/ntj-obs-vertical.dll"
[ -z "$panel" ] || cmp "$plugin/ntj-obs-vertical-panel.dll" "$built/ntj-obs-vertical-panel.dll"
[ "ntj-obs-vertical-$(installed_version)-windows-x64-installer.exe" = "$(basename "$setup")" ] || fail "version is '$(installed_version)'"

echo "== installs again over itself"
run "$setup" /S || fail "exit code $?"
[ "$(files)" = "$all" ] || fail "files are $(files)"

if [ -n "$panel" ]; then
  echo "== updates an install that has no side panel yet"
  rm "$plugin/ntj-obs-vertical-panel.dll"
  run "$setup" /S || fail "exit code $?"
  [ "$(files)" = "$all" ] || fail "files are $(files)"
  cmp "$plugin/ntj-obs-vertical-panel.dll" "$built/ntj-obs-vertical-panel.dll"
fi

echo "== stops while OBS uses the plugin"
# Windows does not delete a program file that is running, just like a loaded DLL. So a program takes its place.
cp "$WINEPREFIX/drive_c/windows/system32/ping.exe" "$plugin/ntj-obs-vertical.dll"
wine 'C:\ProgramData\obs-studio\plugins\ntj-obs-vertical\ntj-obs-vertical.dll' -n 20 127.0.0.1 >/dev/null 2>&1 &
holder=$!
# until the program runs from that file: on a slow PC Wine needs more than a moment, and then nothing would be in use yet
for _ in $(seq 1 100); do
  grep -qsF "/ntj-obs-vertical.dll" /proc/[0-9]*/maps && break
  sleep 0.1
done
code=0; run "$setup" /S || code=$?
[ "$code" -eq 2 ] || fail "exit code $code instead of 2"
cmp "$plugin/ntj-obs-vertical.dll" "$WINEPREFIX/drive_c/windows/system32/ping.exe" || fail "the file in use was changed"
wait "$holder" || true
run "$setup" /S || fail "exit code $?"
cmp "$plugin/ntj-obs-vertical.dll" "$built/ntj-obs-vertical.dll"

echo "== removes its own files only"
echo mine > "$plugin/notes.txt"
run "$plugin/uninstall.exe" /S || fail "exit code $?"
# The uninstaller goes on in a copy of itself.
for _ in $(seq 1 50); do
  [ "$(files)" = "./notes.txt " ] && [ -z "$(installed_version)" ] && break
  sleep 0.2
done
[ "$(files)" = "./notes.txt " ] || fail "files left: $(files)"
[ -z "$(installed_version)" ] || fail "still in the list of installed programs"

echo "== installs without OBS, then removes the empty folder"
run reg delete "$obs" /reg:32 /f >/dev/null
rm "$plugin/notes.txt"
run "$setup" /S || fail "exit code $?"
[ "$(files)" = "$all" ] || fail "files are $(files)"
run "$plugin/uninstall.exe" /S || fail "exit code $?"
for _ in $(seq 1 50); do [ -e "$plugin" ] || break; sleep 0.2; done
[ ! -e "$plugin" ] || fail "the folder is still there"

echo "installer ok"
