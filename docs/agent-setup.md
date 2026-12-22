# Connect the AIMP music player: instructions for AI agents

The user sent you here so that you can control their AIMP player. AIMP MCP is an AIMP plugin that is itself
an MCP server, at `http://127.0.0.1:7731/mcp` (Streamable HTTP, no authentication, this computer only).
Follow the steps in order, and tell the user what you are doing in their language.

## 1. Check that the server answers

Run one of these on the user's computer.

PowerShell:

```powershell
(Invoke-RestMethod -Method Post -Uri http://127.0.0.1:7731/mcp -ContentType application/json -Headers @{Accept='application/json, text/event-stream'} -Body '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"setup","version":"1"}}}').result.serverInfo
```

bash (Git Bash, MSYS2):

```bash
curl -s -X POST http://127.0.0.1:7731/mcp -H 'Content-Type: application/json' -H 'Accept: application/json, text/event-stream' -d '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"setup","version":"1"}}}'
```

- **Server info with the name `aimp`:** go on to step 2.
- **Connection refused, or no answer:** AIMP is closed or the plugin is missing. Ask the user to start AIMP. If it
  still fails, they install the plugin: download the `.aimppack` file from
  https://github.com/kmnkv1/AIMP-MCP/releases/latest, open it (double-click), and let AIMP restart. It needs AIMP 6 or AIMP 5.40.
- **You run in WSL or a container:** `127.0.0.1` there is not the Windows host. Give the user the commands for their
  Windows-side client instead. In WSL, mirrored networking (`networkingMode=mirrored` in `.wslconfig`) also works.

## 2. Add the server to your own configuration

Use the entry for the client you are running in. The server name is `aimp`. If an `aimp` entry already exists, keep it.

| Client | What to do |
|---|---|
| Claude Code | `claude mcp add --scope user --transport http aimp http://127.0.0.1:7731/mcp` |
| Codex CLI | `codex mcp add aimp --url http://127.0.0.1:7731/mcp`, or in `~/.codex/config.toml`: `[mcp_servers.aimp]` and `url = "http://127.0.0.1:7731/mcp"` |
| Gemini CLI | `gemini mcp add --transport http --scope user aimp http://127.0.0.1:7731/mcp`, or in `~/.gemini/settings.json`: `{"mcpServers":{"aimp":{"httpUrl":"http://127.0.0.1:7731/mcp"}}}` |
| Cursor | `~/.cursor/mcp.json`: `{"mcpServers":{"aimp":{"url":"http://127.0.0.1:7731/mcp"}}}` |
| VS Code (Copilot) | user `mcp.json` (command "MCP: Open User Configuration"): `{"servers":{"aimp":{"type":"http","url":"http://127.0.0.1:7731/mcp"}}}` |
| Windsurf | `~/.codeium/windsurf/mcp_config.json`: `{"mcpServers":{"aimp":{"serverUrl":"http://127.0.0.1:7731/mcp"}}}` |
| Claude Desktop | Ask the user to download https://github.com/kmnkv1/AIMP-MCP/releases/latest/download/aimp-claude-desktop.mcpb and open it (double-click); Claude Desktop shows an Install button. |
| Other | Any MCP client that speaks Streamable HTTP: URL `http://127.0.0.1:7731/mcp`. Clients that only start local programs can use `npx -y mcp-remote http://127.0.0.1:7731/mcp`. |

Merge the entry into an existing JSON file; do not overwrite the user's other servers.

## 3. Load the tools

Most clients read their MCP configuration only at start. If the `aimp` tools (`get_status`, `play`, ...) are not
available to you yet, tell the user exactly what to do: restart the client, or in Claude Code run `/mcp`, or in
VS Code press Start next to the server in `mcp.json`. Then continue in the new session.

## 4. Tell the user what you can do now

Call `get_status` once to confirm it works. Then write to the user, in their language, briefly:

- that AIMP is connected, and what is playing (from `get_status`);
- what they can ask you, for example:
  - play music: "play something by Radiohead", "put on the album OK Computer", "play this next",
    "twenty random tracks I have not heard for a month";
  - explore the library: "what do I have from the 80s", "which genres are there", "my highest rated albums";
  - control playback: pause, skip, volume, shuffle, repeat, seek, "stop in 30 minutes";
  - playlists and queue: show, create, sort, clean up, queue tracks, "add my folder D:\Music as a playlist";
  - sound: equalizer presets and bands, speed, tempo, pitch, bass, reverb, crossfade;
  - track details: tags, bitrate, lyrics embedded in the file;
- that tracks you add go to a playlist named "AIMP MCP", so their own playlists stay as they are.

Keep it to a short list. Do not change AIMP settings, delete playlists or remove tracks unless the user asks.
