#!/bin/bash
# Double-click to browse the running demo without transferring the password by hand.
set -euo pipefail
cd "$(dirname "$0")/.."
umask 077
dir=$(mktemp -d "$PWD/.vm/finder.XXXXXXXX")
here="$dir/ScopeFS"
mkdir "$here"
cleanup() {
  if mount | grep -Fq " on $here ("; then
    /sbin/umount "$here" || { echo "Bitte ScopeFS im Finder auswerfen."; return 1; }
  fi
  rmdir "$here" "$dir"
}
trap cleanup EXIT
if ! scripts/vm-mount-overview "$here"; then
  echo "Ist die Mac-Demo gestartet und mindestens ein Volume freigegeben?"
  exit 1
fi
open "$here"
echo "ScopeFS ist schreibgeschützt im Finder geöffnet."
read -r -p "Zum Trennen hier die Eingabetaste drücken. "
