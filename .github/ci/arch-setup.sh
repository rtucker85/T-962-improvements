#!/bin/sh
# .github/ci/arch-setup.sh: install the pinned toolchain (toolchain.txt) in an
# archlinux:base container and check that every version matches.  Shared
# with other repositories' CIs (keep .github/ci/ identical in each).
#
# Run as root in the container.  Exits 1 if any version differs.

set -eu

here=$(cd "$(dirname "$0")" && pwd)
pins="$here/toolchain.txt"
snapshot=$(awk '$1 == "snapshot" { print $2 }' "$pins")

# The archive snapshot is the only mirror: the versions are those of that day

echo "Server = https://archive.archlinux.org/repos/$snapshot/\$repo/os/\$arch" \
  > /etc/pacman.d/mirrorlist

# Containers (and act) cannot use pacman's download sandbox
grep -q '^DisableSandbox' /etc/pacman.conf ||
  sed -i 's/^\[options\]/[options]\nDisableSandbox/' /etc/pacman.conf

# The archive is slow and sometimes drops a connection
sed -i 's/^#\?ParallelDownloads.*/ParallelDownloads = 8/' /etc/pacman.conf

pkgs=$(awk '!/^#/ && NF == 2 && $1 != "snapshot" { print $1 }' "$pins")
for try in 1 2 3; do
  pacman -Syyuu --noconfirm --needed $pkgs && break
  [ $try = 3 ] && exit 1
  echo "pacman failed, retrying in 20 s"; sleep 20
done

# AUR packages, built by makepkg as an unprivileged user (it refuses root)
# with their build dependencies from the same snapshot

if awk '$1 == "aur" { found = 1 } END { exit !found }' "$pins"; then
  id builder >/dev/null 2>&1 || useradd -m builder
  echo 'builder ALL=(ALL) NOPASSWD: ALL' > /etc/sudoers.d/builder
  awk '$1 == "aur" { print $2, $3 }' "$pins" |
  while read -r name commit; do
    echo "::group::AUR $name"
    su builder -c "set -e
      cd /tmp && rm -rf aur-$name
      git clone -q https://aur.archlinux.org/$name.git aur-$name
      cd aur-$name && git -c advice.detachedHead=false checkout -q $commit
      makepkg --syncdeps --install --noconfirm --needed"
    echo "::endgroup::"
  done
fi

# Check every pin

fail=0
while read -r kind a b c; do
  case "$kind" in
    ''|'#'*|snapshot) continue ;;
    aur) name=$a want=$c ;;
    *)   name=$kind want=$a ;;
  esac
  have=$(pacman -Q "$name" 2>/dev/null | awk '{ print $2 }')

  if [ "$have" = "$want" ]; then
    echo "ok       $name $have"
  else
    echo "MISMATCH $name: have '${have:-none}', want $want"
    fail=1
  fi
done < "$pins"

arm-none-eabi-gcc --version | head -1
gcc --version | head -1
exit $fail
