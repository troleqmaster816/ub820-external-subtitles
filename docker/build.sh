#!/bin/sh
set -eu

if [ "${1:-}" != "--run" ]; then
  if [ "$(id -u)" = 0 ]; then
    owner=$(stat -c '%u:%g' /workspace)
    chown -R "$owner" "$HOME/.cache/ub820-flac"
    exec gosu "$owner" /bin/sh "$0" --run
  fi
fi

cd /workspace/source
python build.py
cd /workspace

for dir in release release/sub release/sub/helper-fonts release/licenses; do
  if [ -L "$dir" ] || { [ -e "$dir" ] && [ ! -d "$dir" ]; }; then
    echo "Cannot use release path: $dir" >&2
    exit 1
  fi
done
mkdir -p release/sub/helper-fonts release/licenses

copy_release() {
  if [ ! -f "$1" ]; then
    echo "Missing release input: $1" >&2
    exit 1
  fi
  if [ -L "$2" ] || { [ -e "$2" ] && [ ! -f "$2" ]; }; then
    echo "Cannot overwrite release path: $2" >&2
    exit 1
  fi
  cp --remove-destination "$1" "$2"
}

copy_release USB-CONTENTS/LOADER.MKV release/LOADER.MKV
copy_release USB-CONTENTS/sub/modules.cfg release/sub/modules.cfg
copy_release source/build/engage release/sub/engage

for file in \
  AtkinsonHyperlegible-Regular.ttf \
  LiberationSans-Regular.ttf \
  NotoSans-Regular.ttf \
  OFL-AtkinsonHyperlegible.txt \
  OFL-LiberationSans.txt \
  OFL-NotoSans.txt; do
  copy_release "USB-CONTENTS/sub/helper-fonts/$file" "release/sub/helper-fonts/$file"
done

copy_release LICENSE release/licenses/UB820-Helper-MIT.txt
for file in THIRD-PARTY-NOTICES.txt glibc-LGPL-2.1.txt FTL.TXT Sonic-Apache-2.0.txt; do
  copy_release "source/licenses/$file" "release/licenses/$file"
done
copy_release source/features/cpu/kernel/licenses/GPL-2.0-only.txt release/licenses/cpu-module-GPL-2.0-only.txt
copy_release source/features/cpu/kernel/licenses/MIT.txt release/licenses/cpu-module-MIT.txt
for file in busybox-LICENSE.txt dropbear-LICENSE.txt musl-COPYRIGHT.txt scp-LICENSE.txt sftp-LICENSE.txt; do
  copy_release "source/tools/ssh/licenses/$file" "release/licenses/$file"
done
copy_release source/lib/jsmn/LICENSE release/licenses/jsmn-LICENSE.txt
if [ -L release/licenses/README.txt ] ||
   { [ -e release/licenses/README.txt ] && [ ! -f release/licenses/README.txt ]; }; then
  echo "Cannot overwrite release path: release/licenses/README.txt" >&2
  exit 1
fi
readme=$(mktemp release/licenses/.README.XXXXXX)
trap 'rm -f "$readme"' EXIT
printf '%s\n' \
  'License information for this build; see source/licenses/README.md in the corresponding source tree.' \
  > "$readme"
mv -f "$readme" release/licenses/README.txt
echo "USB files are ready in release/."
