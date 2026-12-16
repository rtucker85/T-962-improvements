#!/bin/sh
# .github/ci/pin-host.sh: rewrite toolchain.txt with this (Arch) host's
# package versions.  The snapshot is the day of the host's last full
# upgrade; CI fails if the archive does not have those versions on that
# day (then try the day before or after).
#
# AUR packages keep their commit; a warning says if the host's version is
# not the one that commit builds (update the commit, or the host).
#
# .github/ci/ is shared with other repositories' CIs: copy it across
# after running this.

set -eu

pins=$(dirname "$0")/toolchain.txt
last=$(grep 'starting full system upgrade' /var/log/pacman.log | tail -1 |
       sed 's/^\[\([0-9-]*\)T.*/\1/' | tr - /)

while IFS= read -r line; do
  set -- $line
  case "${1:-}" in
    ''|'#'*) echo "$line" ;;
    snapshot) echo "snapshot $last" ;;
    aur)
      have=$(pacman -Q "$2" 2>/dev/null | awk '{ print $2 }')
      [ "$have" = "$4" ] ||
        echo "warning: host $2 is ${have:-not installed}, CI builds $4" >&2
      echo "$line" ;;
    *) pacman -Q "$1" ;;
  esac
done < "$pins" > "$pins.new"

mv "$pins.new" "$pins"
cat "$pins"
