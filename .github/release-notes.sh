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

## Установка · Install

> [!IMPORTANT]
> AIMP 6 или AIMP 5.40, 64 или 32 бита.

- **Пакетом:** скачайте \`aimp_mcp-$tag.aimppack\` ниже и откройте (двойным щелчком или перетащите на AIMP). AIMP установит плагин и предложит перезапуск.
- **Вручную:** закройте AIMP, возьмите zip под свой AIMP (x64 или x86) и скопируйте \`aimp_mcp.dll\` в \`AIMP\\Plugins\\aimp_mcp\\\`.

Затем подключите агента. Для Claude Desktop откройте \`aimp-claude-desktop.mcpb\`, для остальных есть [README]($repo/blob/$tag/README.md#подключить-агента).

**In English:** download \`aimp_mcp-$tag.aimppack\` and open it, or close AIMP and copy \`aimp_mcp.dll\` from the zip for your AIMP (x64 or x86) to \`AIMP\\Plugins\\aimp_mcp\\\`. Then connect your agent: open \`aimp-claude-desktop.mcpb\` for Claude Desktop, or follow the [README]($repo/blob/$tag/README.en.md#connect-an-agent).

## SHA-256

| Файл · File | SHA-256 |
| --- | --- |
NOTES
for f in "$@"; do
    echo "| \`$(basename "$f")\` | \`$(sha256sum "$f" | cut -d' ' -f1)\` |"
done
echo
echo "**Все изменения · Full changelog:** [CHANGELOG.md]($repo/blob/$tag/CHANGELOG.md)"
