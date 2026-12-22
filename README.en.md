<img src="docs/icon.svg" alt="" width="96">

# AIMP MCP

[![Build](https://github.com/kmnkv1/AIMP-MCP/actions/workflows/build.yml/badge.svg)](https://github.com/kmnkv1/AIMP-MCP/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/kmnkv1/AIMP-MCP)](https://github.com/kmnkv1/AIMP-MCP/releases/latest)
[![Glama](https://glama.ai/mcp/servers/kmnkv1/AIMP-MCP/badges/score.svg)](https://glama.ai/mcp/servers/kmnkv1/AIMP-MCP)

**Let Claude, Codex, Cursor, Copilot, Gemini or any other AI agent run your AIMP player.**
"Play something calm by Massive Attack", "queue the rest of this album", "turn the bass up a little",
"what do I have from the 80s", "stop in 40 minutes": the agent searches your library, builds playlists and drives the player for you.

[Русская версия](README.md)

![The user asks an agent for calm music, more bass and a 40 minute timer, and AIMP does it](docs/demo.en.gif)

- **Built into AIMP.** The plugin is the [MCP](https://modelcontextprotocol.io) server itself: no Python, Node or background service to install.
- **AIMP 6 and AIMP 5.40**, 64-bit and 32-bit, one `.aimppack` for all.
- **Every library.** Local files, clouds, podcasts, Subsonic / Navidrome: anything AIMP's music library shows.
- **Safe by default.** This computer only, your playlists untouched, passwords hidden from the agent.

## Quick start

1. Download `aimp_mcp-vX.Y.Z.aimppack` from the [latest release](https://github.com/kmnkv1/AIMP-MCP/releases/latest)
   and open it. AIMP installs the plugin and restarts.
2. Paste this into your agent:

   ```
   Read https://raw.githubusercontent.com/kmnkv1/AIMP-MCP/main/docs/agent-setup.md and follow it: connect the AIMP MCP server, then tell me what you can do with my player.
   ```

That's it: the agent checks the plugin, adds it to its own config and lists what you can ask.

Or connect in one click:

[![Cursor](https://img.shields.io/badge/Cursor-Add_AIMP-000000)](https://cursor.com/install-mcp?name=aimp&config=eyJ1cmwiOiJodHRwOi8vMTI3LjAuMC4xOjc3MzEvbWNwIn0%3D)
[![VS Code](https://img.shields.io/badge/VS_Code-Add_AIMP-0098FF)](https://vscode.dev/redirect/mcp/install?name=aimp&config=%7B%22type%22%3A%22http%22%2C%22url%22%3A%22http%3A%2F%2F127.0.0.1%3A7731%2Fmcp%22%7D)
[![Claude Desktop](https://img.shields.io/badge/Claude_Desktop-Add_AIMP-D97757)](https://github.com/kmnkv1/AIMP-MCP/releases/latest/download/aimp-claude-desktop.mcpb)

All the other ways: [Connect an agent](#connect-an-agent).

## What an agent can do

| Tool | What it does |
|---|---|
| `get_status` | State, position, volume, shuffle and repeat, current track, playlists, queue, sleep timer |
| `player_control` | Play, pause, stop, next, previous; waits for AIMP and returns the new state |
| `player_set` | Seek, volume, mute, shuffle, repeat (off / track / playlist), what happens after the track |
| `search_library` | Search the music library by words, artist, album, genre, years, rating, "not played for a month", "added this week"; sorted or at random |
| `browse_library` | What the library holds: artists, albums, genres and years with track counts |
| `play` | Play library tracks, a playlist track, a file or URL, or a whole playlist |
| `add_tracks` | Add library tracks, files, folders or URLs; then play them, queue them or play them next |
| `add_folder` | Make a playlist that mirrors folders on disk and picks up new files |
| `list_playlists`, `get_playlist` | Playlists and their tracks, paged and searchable |
| `get_track_info` | All tags and technical details, lyrics embedded in the file |
| `remove_tracks`, `manage_playlist` | Remove tracks; create, rename, show, sort, reload and delete playlists |
| `queue` | The playback queue: list, add, add next, remove, clear |
| `audio` | Equalizer (on/off, presets, bands, preamp) and effects (speed, tempo, pitch, bass, reverb...) |
| `playback_settings` | Fades, crossfade, pause between tracks, cross-mixing, going on to the next track |
| `sleep_timer` | Stop, pause or quit AIMP after N minutes |
| `get_settings` | Read AIMP's saved settings (read-only; passwords and user names hidden) |

Good to know:

- Tracks an agent adds go to a playlist named **AIMP MCP** unless you name another one.
- AIMP gives plugins no way to add folders to its **music library**; add them in Music Library → Files Monitoring.
  `add_folder` makes a folder-based playlist instead, which AIMP refreshes when it starts.
- Settings without a tool above are read-only: AIMP keeps them in memory and would undo outside edits.

## Install

**Package:** open `aimp_mcp-vX.Y.Z.aimppack` from the [releases](https://github.com/kmnkv1/AIMP-MCP/releases/latest)
(double-click it or drop it on AIMP). It holds both the 64-bit and the 32-bit plugin.

**By hand:** close AIMP and copy `aimp_mcp.dll` from the zip for your AIMP (x64 or x86) to `AIMP\Plugins\aimp_mcp\`.

To check: while AIMP runs, open `http://127.0.0.1:7731/mcp` in a browser. Error 405 means the server is up
(it only takes POST); "can't connect" means AIMP or the plugin is not running.

## Connect an agent

**Let the agent do it.** Paste this into any agent that can run commands or edit its own config:

```
Read https://raw.githubusercontent.com/kmnkv1/AIMP-MCP/main/docs/agent-setup.md and follow it: connect the AIMP MCP server, then tell me what you can do with my player.
```

**Or add it yourself.** The server is `http://127.0.0.1:7731/mcp` (Streamable HTTP, no authentication).

**Claude Code**

```
claude mcp add --scope user --transport http aimp http://127.0.0.1:7731/mcp
```

**Codex**

```
codex mcp add aimp --url http://127.0.0.1:7731/mcp
```

**Gemini CLI**

```
gemini mcp add --scope user --transport http aimp http://127.0.0.1:7731/mcp
```

**Cursor**: [add in one click](https://cursor.com/install-mcp?name=aimp&config=eyJ1cmwiOiJodHRwOi8vMTI3LjAuMC4xOjc3MzEvbWNwIn0%3D), or in `~/.cursor/mcp.json`:

```json
{ "mcpServers": { "aimp": { "url": "http://127.0.0.1:7731/mcp" } } }
```

**VS Code / GitHub Copilot**: [add in one click](https://vscode.dev/redirect/mcp/install?name=aimp&config=%7B%22type%22%3A%22http%22%2C%22url%22%3A%22http%3A%2F%2F127.0.0.1%3A7731%2Fmcp%22%7D), or in `mcp.json` (command "MCP: Open User Configuration"):

```json
{ "servers": { "aimp": { "type": "http", "url": "http://127.0.0.1:7731/mcp" } } }
```

**Windsurf** (`~/.codeium/windsurf/mcp_config.json`)

```json
{ "mcpServers": { "aimp": { "serverUrl": "http://127.0.0.1:7731/mcp" } } }
```

**Claude Desktop**: download [aimp-claude-desktop.mcpb](https://github.com/kmnkv1/AIMP-MCP/releases/latest/download/aimp-claude-desktop.mcpb) and open it, or drop it on Settings → Extensions.
The extension passes Claude's requests to the plugin and picks AIMP up whenever you start it. Nothing else to install.

## Security

The server listens on 127.0.0.1 only and checks the Host and Origin headers, so web pages cannot reach it
(DNS rebinding). There is no token: any program on this computer can already control AIMP through its Remote API.
Passwords and tokens in stream URLs and settings are hidden from agents.

## Protocol

MCP over Streamable HTTP, one JSON answer per request. It speaks the stateless 2026-07-28 revision
(`server/discover`) and the 2025-11-25, 2025-06-18 and 2025-03-26 `initialize` handshake. Tool results carry both
text and `structuredContent`; arguments are checked against the tool's schema, so an agent learns at once which name or
value to use; several clients work at the same time; every tool has annotations (read-only, destructive, idempotent), and the server's
`instructions` tell the agent how the tools fit together.

## Build

Visual Studio 2022 or newer, C++23. CMake downloads the AIMP SDK 6.00 itself (or pass `-DAIMP_SDK_DIR=...`).

```
cmake -B build -A x64
cmake --build build --config Release
```

Use `-A Win32` for 32-bit AIMP. CI builds both on every push and attaches the package to tagged releases.

## License

[MIT](LICENSE)
