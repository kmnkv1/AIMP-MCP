# Список изменений · Changelog

Каждая версия описана сначала по-русски, затем по-английски (each version: Russian first, then English).
Формат: [Keep a Changelog](https://keepachangelog.com/ru/1.1.0/), версии: [Semantic Versioning](https://semver.org/lang/ru/).

## [1.1.0] - 2026-12-22

### Добавлено

- `browse_library`: исполнители, альбомы, жанры и годы медиатеки с числом треков.
- `search_library`: отбор по годам, оценке, «не слушал N дней» и «добавлено за N дней»; сортировка по оценке, числу прослушиваний,
  последнему прослушиванию, дате добавления или году, случайный выбор; общее число найденного; оценки и прослушивания в ответе.
- Поиск без оглядки на диакритику: «bjork» находит «Björk», «елка» находит «Ёлка». `get_playlist` тоже ищет по отдельным словам.
- `play` с путём к файлу или адресом в AIMP 6 и 5.40, плейлисты при этом остаются как есть.
- Несколько агентов работают одновременно.
- Аргументы сверяются со схемой инструмента: ответ подсказывает верное имя или допустимые значения.
- `add_folder` понимает любую запись пути (`C:/Music`, `C:\Music\`) и называет плейлист именем папки.
- Подключение Cursor и VS Code в один клик и расширение для Claude Desktop, которое подхватывает AIMP при каждом запуске.
- Полная поддержка редакции 2026-07-28: подсказки кэширования для списка инструментов и стандартные заголовки запросов.
- Поиск работает рядом с закладками AIMP и с любой медиатекой, где есть лишь часть обычных полей.

### Изменено

- `stop` и `pause` отвечают сразу, когда останавливать нечего.
- Имена и пароли внутри адресов (`user:password@host`) и ещё несколько видов настроек скрыты от агентов.
- Исходный код разложен по темам: сервер, плеер, медиатека, плагин.

### English

- Added `browse_library`: the artists, albums, genres and years of the library with track counts.
- Added to `search_library`: filters by years, rating, "not played for N days" and "added within N days"; sorting by rating, play count,
  last played, date added or year, and a random choice; the total number of matches; ratings and play counts in the results.
- Search regardless of accents: "bjork" finds "Björk", "елка" finds "Ёлка". `get_playlist` searches by separate words too.
- `play` with a file path or URL in AIMP 6 and 5.40, without touching the playlists.
- Several agents work at the same time.
- Arguments are checked against each tool's schema: the answer names the right argument or the allowed values.
- `add_folder` takes any spelling of a path (`C:/Music`, `C:\Music\`) and names the playlist after the folder.
- One-click setup for Cursor and VS Code, and an extension for Claude Desktop that picks AIMP up whenever it starts.
- Full support of the 2026-07-28 revision: caching hints for the tool list and the standard request headers.
- Search works alongside AIMP's bookmarks and any library that offers only part of the usual fields.
- `stop` and `pause` answer at once when there is nothing to stop or pause.
- User names and passwords inside addresses (`user:password@host`) and more kinds of settings are hidden from agents.
- The source is split by topic: server, player, library, plugin.

## [1.0.1] - 2026-12-21

### Изменено

- `add_folder` держит каждую папку в плейлисте один раз, сколько бы её ни добавляли.
- 32-битная сборка теперь тоже проверяется в работающем AIMP 5.40 x86.

### English

- `add_folder` keeps each folder in the playlist once, however many times it is added.
- The 32-bit build is now tested in a running AIMP 5.40 x86 too.

## [1.0.0] - 2026-12-21

Первый публичный выпуск: MCP-сервер внутри AIMP, для AIMP 6 и AIMP 5.40, 64 и 32 бита.

### Добавлено

- 17 инструментов: состояние, управление воспроизведением, перемотка, громкость, перемешивание и повтор, поиск в медиатеке,
  запуск и добавление треков, плейлисты (список, чтение, создание, переименование, сортировка, удаление), сведения о треке с тегами
  и текстом песни, очередь, эквалайзер и эффекты, плавные переходы и другие настройки воспроизведения, таймер сна
  и чтение настроек AIMP.
- `add_folder`: плейлист, который повторяет папки на диске и подхватывает новые файлы при запуске AIMP или по `manage_playlist reload`.
- Поиск по всем медиатекам AIMP: локальные файлы, облака, подкасты, Subsonic / Navidrome и другие.
- Треки от агента идут в отдельный плейлист «AIMP MCP», плейлисты пользователя остаются как есть.
- `docs/agent-setup.md`: агент читает его и подключается сам.
- MCP 2026-07-28 (без сессий) и рукопожатия 2025-11-25, 2025-06-18 и 2025-03-26 по Streamable HTTP на
  `http://127.0.0.1:7731/mcp`. Аннотации инструментов, структурированные ответы, ошибки с подсказкой, что делать дальше.
- Пакет `.aimppack` с обеими сборками, собирается в CI, суммы SHA-256 в описании релиза.

### Безопасность

- Слушает только 127.0.0.1 и отклоняет чужие заголовки Host и Origin (DNS rebinding).
- Пароли и токены в адресах потоков и в настройках скрыты от агентов.

### English

The first public release: an MCP server inside AIMP, for AIMP 6 and AIMP 5.40, 64-bit and 32-bit.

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
- Listens on 127.0.0.1 only and rejects foreign Host and Origin headers (DNS rebinding).
- Passwords and tokens in stream URLs and settings are hidden from agents.

[1.1.0]: https://github.com/kmnkv1/AIMP-MCP/releases/tag/v1.1.0
[1.0.1]: https://github.com/kmnkv1/AIMP-MCP/releases/tag/v1.0.1
[1.0.0]: https://github.com/kmnkv1/AIMP-MCP/releases/tag/v1.0.0
