# The version is AIMP_MCP_VERSION in src/Plugin.cpp. The newest CHANGELOG.md entry and,
# when a tag is built, the tag name (vX.Y.Z) must say the same.
# Usage: check-version.ps1 [-Tag v1.0.0]
param([string]$Tag = '')
$root = Split-Path $PSScriptRoot -Parent
if ((Get-Content (Join-Path $root 'src/Plugin.cpp') -Raw) -notmatch '#define AIMP_MCP_VERSION L"(\d+\.\d+\.\d+)"') {
    throw 'src/Plugin.cpp: AIMP_MCP_VERSION not found'
}
$version = $Matches[1]
$entry = (Get-Content (Join-Path $root 'CHANGELOG.md')) -match '^## ' | Select-Object -First 1
if ($entry -notmatch "^## \[?$([regex]::Escape($version))\]?(\s|$)") {
    throw "CHANGELOG.md starts with '$entry', src/Plugin.cpp says $version"
}
if ($Tag -and $Tag -ne "v$version") {
    throw "Tag $Tag, src/Plugin.cpp says $version"
}
"Version ${version}: source, changelog$(if ($Tag) { ' and tag' }) agree."
