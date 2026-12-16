#!/bin/sh
# .github/ci/publish-latest.sh <title> <notes.md> <file>...: replace the
# "firmware-latest" prerelease with these files, so only the latest build
# is kept.  Releases do not count against the Actions artifact quota.
# Shared with other repositories' CIs (keep .github/ci/ identical in
# each).  Needs GH_TOKEN (contents: write) and GH_REPO.

set -eu

title=$1 notes=$2
shift 2

{
  echo "Latest build of \`${GITHUB_REF_NAME}\` at ${GITHUB_SHA%"${GITHUB_SHA#???????}"}."
  echo
  echo "Built with $(arm-none-eabi-gcc --version | head -1) and"
  echo "$(gcc --version | head -1), from the Arch Linux Archive snapshot"
  echo "$(awk '$1 == "snapshot" { print $2 }' "$(dirname "$0")/toolchain.txt")."
  echo
  cat "$notes"
} > /tmp/release-notes.md

gh release delete firmware-latest --cleanup-tag --yes || true
gh release create firmware-latest "$@" \
  --prerelease --target "$GITHUB_SHA" \
  --title "$title" --notes-file /tmp/release-notes.md
