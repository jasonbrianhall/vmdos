#!/usr/bin/env bash
# vmdos-upgrade.sh - download the newest vmdos build (prereleases included)
# from GitHub releases, verify its SHA256 and unzip it into a target directory.
#
# Usage: ./vmdos-upgrade.sh [-4] [-s] [-k] [-d DEST]
#   -4        use the 486 build (vmdos-update-486.zip)
#   -s        stable only: use GitHub's "latest" (non-prerelease) release
#   -k        keep the downloaded zip
#   -d DEST   directory to extract into (default: current directory)
set -euo pipefail

REPO="jasonbrianhall/vmdos"
ASSET="vmdos-update.zip"
DEST="."
KEEP=0
STABLE=0

while getopts "4skd:h" opt; do
  case "$opt" in
    4) ASSET="vmdos-update-486.zip" ;;
    s) STABLE=1 ;;
    k) KEEP=1 ;;
    d) DEST="$OPTARG" ;;
    *) sed -n '2,9p' "$0"; exit 0 ;;
  esac
done

for cmd in curl unzip sha256sum; do
  command -v "$cmd" >/dev/null || { echo "Missing required tool: $cmd" >&2; exit 1; }
done

echo "Checking releases of $REPO..."
if [ "$STABLE" -eq 1 ]; then
  URL="https://api.github.com/repos/$REPO/releases/latest"
else
  # Includes prereleases. GitHub's ordering isn't reliable, so sort by tag:
  # vYYYYMMDD < vYYYYMMDDa < vYYYYMMDDb ... (byte order, C locale)
  URL="https://api.github.com/repos/$REPO/releases?per_page=100"
fi
API_JSON=$(curl -fsSL -H "Accept: application/vnd.github+json" "$URL")

TAGS=$(printf '%s' "$API_JSON" | grep '"tag_name"' \
  | sed -E 's/.*"tag_name": *"([^"]+)".*/\1/' | LC_ALL=C sort -r)
[ -n "$TAGS" ] || { echo "Could not find any releases." >&2; exit 1; }

# Pick the newest tag that actually has the asset uploaded
TAG=""
for t in $TAGS; do
  if curl -fsIL -o /dev/null "https://github.com/$REPO/releases/download/$t/$ASSET"; then
    TAG="$t"; break
  fi
  echo "Skipping $t ($ASSET not available)"
done
[ -n "$TAG" ] || { echo "No release has $ASSET." >&2; exit 1; }
echo "Latest build: $TAG"

# Skip if this version is already installed
VERSION_FILE="$DEST/.vmdos-version"
if [ -f "$VERSION_FILE" ] && [ "$(cat "$VERSION_FILE")" = "$TAG" ]; then
  echo "Already up to date ($TAG)."
  exit 0
fi

BASE="https://github.com/$REPO/releases/download/$TAG"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

echo "Downloading $ASSET..."
curl -fL --progress-bar -o "$TMP/$ASSET" "$BASE/$ASSET"

echo "Verifying checksum..."
if curl -fsSL -o "$TMP/SHA256SUMS" "$BASE/SHA256SUMS"; then
  EXPECTED=$(grep -E "[ *]$ASSET\$" "$TMP/SHA256SUMS" | awk '{print $1}')
  if [ -z "$EXPECTED" ]; then
    echo "WARNING: $ASSET not listed in SHA256SUMS; skipping verification." >&2
  else
    ACTUAL=$(sha256sum "$TMP/$ASSET" | awk '{print $1}')
    [ "$EXPECTED" = "$ACTUAL" ] || { echo "Checksum mismatch! Aborting." >&2; exit 1; }
    echo "Checksum OK."
  fi
else
  echo "WARNING: SHA256SUMS not available; skipping verification." >&2
fi

mkdir -p "$DEST"
echo "Extracting to $DEST..."
unzip -o -q "$TMP/$ASSET" -d "$DEST"
echo "$TAG" > "$VERSION_FILE"

if [ "$KEEP" -eq 1 ]; then
  cp "$TMP/$ASSET" "$DEST/"
  echo "Saved $ASSET to $DEST"
fi

echo "Upgrade to $TAG complete."
