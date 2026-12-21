# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/).

## [1.0.1] - 2026-12-21

### Fixed

- `add_folder` no longer adds a folder the playlist already follows, which listed its tracks twice.

### Changed

- The 32-bit build is now tested in a running AIMP 5.40 x86 too.

## [1.0.0] - 2026-12-21

The first public release: an MCP server inside AIMP, for AIMP 6 and AIMP 5.40, 64-bit and 32-bit.

### Added

- 17 tools: status, playback control, seek / volume / shuffle / repeat, music library search, play, add tracks,
  playlists (list, read, create, rename, sort, delete), track details with tags and lyrics, the playback queue,
  equalizer and sound effects, crossfade and other playback settings, a sleep timer and read-only access to AIMP's settings.
- `add_folder`: a playlist that mirrors folders on disk and picks up new files when AIMP starts or on `manage_playlist reload`.
- Library search across every library AIMP has: local files, clouds, podcasts, Subsonic / Navidrome and others.
- Tracks an agent adds go to its own "AIMP MCP" playlist, so the user's playlists stay as they are.
- `docs/agent-setup.md`: an agent reads it and connects itself.
- MCP 2026-07-28 (stateless) and the 2025-11-25, 2025-06-18 and 2025-03-26 handshakes over Streamable HTTP at
  `http://127.0.0.1:7731/mcp`. Tool annotations, structured results, errors that say how to recover.
- `.aimppack` package with both builds, built by CI with SHA-256 sums in the release notes.

### Security

- Listens on 127.0.0.1 only and rejects foreign Host and Origin headers (DNS rebinding).
- Passwords and tokens in stream URLs and settings are hidden from agents.

[1.0.1]: https://github.com/kmnkv1/AIMP-MCP/releases/tag/v1.0.1
[1.0.0]: https://github.com/kmnkv1/AIMP-MCP/releases/tag/v1.0.0
