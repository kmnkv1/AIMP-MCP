#!/usr/bin/env bash
# Release notes for a tag: its CHANGELOG.md section, how to install, and the SHA-256 of the release files.
# Usage: release-notes.sh v1.0.0 file... > notes.md
set -euo pipefail
tag=$1; shift
ver=${tag#v}
repo=https://github.com/kmnkv1/AIMP-MCP
section=$(awk -v h="## [$ver]" 'index($0, "## ") == 1 { p = index($0, h) == 1; next } p' "$(dirname "$0")/../CHANGELOG.md")
[ -n "$section" ] || { echo "CHANGELOG.md has no section [$ver]" >&2; exit 1; }

cat <<NOTES
$section

## Install

> [!IMPORTANT]
> AIMP 6 or AIMP 5.40, 64-bit or 32-bit.

- **Package:** download \`aimp_mcp-$tag.aimppack\` below and open it (double-click, or drop it on AIMP). AIMP installs the plugin and offers to restart.
- **By hand:** close AIMP, take the zip for your AIMP (x64 or x86) and copy \`aimp_mcp.dll\` to \`AIMP\\Plugins\\aimp_mcp\\\`.

Then connect your agent: [README]($repo/blob/$tag/README.md#connect-an-agent) · [на русском]($repo/blob/$tag/README.ru.md#подключить-агента)

## SHA-256

| File | SHA-256 |
| --- | --- |
NOTES
for f in "$@"; do
    echo "| \`$(basename "$f")\` | \`$(sha256sum "$f" | cut -d' ' -f1)\` |"
done
echo
echo "**Full changelog:** [CHANGELOG.md]($repo/blob/$tag/CHANGELOG.md)"
