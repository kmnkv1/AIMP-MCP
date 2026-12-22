<img src="docs/icon.svg" alt="" width="96">

# AIMP MCP

[![Build](https://github.com/kmnkv1/AIMP-MCP/actions/workflows/build.yml/badge.svg)](https://github.com/kmnkv1/AIMP-MCP/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/kmnkv1/AIMP-MCP)](https://github.com/kmnkv1/AIMP-MCP/releases/latest)
[![Glama](https://glama.ai/mcp/servers/kmnkv1/AIMP-MCP/badges/score.svg)](https://glama.ai/mcp/servers/kmnkv1/AIMP-MCP)

**Плагин отдаёт AIMP под управление Claude, Codex, Cursor, Copilot, Gemini и любому другому ИИ-агенту.**
«Включи что-нибудь спокойное у Massive Attack», «поставь в очередь остаток альбома», «добавь чуть басов»,
«что у меня есть из 80-х», «выключи через 40 минут»: агент сам ищет в медиатеке, собирает плейлисты и управляет плеером.

[English version](README.en.md)

![Пользователь просит агента включить спокойную музыку, добавить басов и выключить через 40 минут, а AIMP выполняет](docs/demo.ru.gif)

- **Встроен в AIMP.** Плагин сам является [MCP](https://modelcontextprotocol.io)-сервером: ставить Python, Node или отдельную службу не нужно.
- **AIMP 6 и AIMP 5.40**, 64 и 32 бита, один `.aimppack` на всё.
- **Любая медиатека.** Локальные файлы, облака, подкасты, Subsonic / Navidrome: всё, что показывает медиатека AIMP.
- **Безопасно по умолчанию.** Работает только на этом компьютере, ваши плейлисты не трогает, пароли агенту не показывает.

## Быстрый старт

1. Скачайте `aimp_mcp-vX.Y.Z.aimppack` из [последнего релиза](https://github.com/kmnkv1/AIMP-MCP/releases/latest)
   и откройте его. AIMP установит плагин и перезапустится.
2. Вставьте агенту:

   ```
   Прочитай https://raw.githubusercontent.com/kmnkv1/AIMP-MCP/main/docs/agent-setup.md и выполни: подключи MCP-сервер AIMP и расскажи, что ты теперь умеешь с моим плеером.
   ```

Готово: агент проверит плагин, пропишет себе сервер и расскажет, что можно просить.

Или подключите в один клик:

[![Cursor](https://img.shields.io/badge/Cursor-Add_AIMP-000000)](https://cursor.com/install-mcp?name=aimp&config=eyJ1cmwiOiJodHRwOi8vMTI3LjAuMC4xOjc3MzEvbWNwIn0%3D)
[![VS Code](https://img.shields.io/badge/VS_Code-Add_AIMP-0098FF)](https://vscode.dev/redirect/mcp/install?name=aimp&config=%7B%22type%22%3A%22http%22%2C%22url%22%3A%22http%3A%2F%2F127.0.0.1%3A7731%2Fmcp%22%7D)
[![Claude Desktop](https://img.shields.io/badge/Claude_Desktop-Add_AIMP-D97757)](https://github.com/kmnkv1/AIMP-MCP/releases/latest/download/aimp-claude-desktop.mcpb)

Все остальные способы: [Подключить агента](#подключить-агента).

## Что умеет агент

| Инструмент | Что делает |
|---|---|
| `get_status` | Состояние, позиция, громкость, перемешивание и повтор, текущий трек, плейлисты, очередь, таймер сна |
| `player_control` | Play, пауза, стоп, следующий, предыдущий; дожидается AIMP и возвращает новое состояние |
| `player_set` | Перемотка, громкость, mute, перемешивание, повтор (нет / трек / плейлист), что делать после трека |
| `search_library` | Поиск в медиатеке по словам, исполнителю, альбому, жанру, годам, оценке, «не слушал месяц», «добавлено за неделю»; с сортировкой или случайный выбор |
| `browse_library` | Что есть в медиатеке: исполнители, альбомы, жанры и годы с числом треков |
| `play` | Включить треки из медиатеки, трек из плейлиста, файл или URL, весь плейлист |
| `add_tracks` | Добавить треки из медиатеки, файлы, папки или URL; сразу включить, в очередь или следующим |
| `add_folder` | Плейлист, который повторяет папки на диске и подхватывает новые файлы |
| `list_playlists`, `get_playlist` | Плейлисты и их треки, постранично и с поиском |
| `get_track_info` | Все теги и технические данные, встроенный в файл текст песни |
| `remove_tracks`, `manage_playlist` | Удалить треки; создать, переименовать, показать, отсортировать, обновить и удалить плейлист |
| `queue` | Очередь: список, добавить, добавить следующим, убрать, очистить |
| `audio` | Эквалайзер (вкл/выкл, пресеты, полосы, предусиление) и эффекты (скорость, темп, тон, басы, реверберация...) |
| `playback_settings` | Затухания, кроссфейд, пауза между треками, сведение, переход к следующему треку |
| `sleep_timer` | Остановить, поставить на паузу или закрыть AIMP через N минут |
| `get_settings` | Чтение сохранённых настроек AIMP (только чтение; пароли и логины скрыты) |

Полезно знать:

- Треки, которые добавляет агент, попадают в плейлист **AIMP MCP**, если не назван другой.
- Добавлять папки в **медиатеку** AIMP плагинам не даёт: это делается в «Медиатека → Мониторинг файлов».
  Вместо этого `add_folder` создаёт плейлист из папок, и AIMP обновляет его при запуске.
- Настройки, для которых нет инструмента выше, доступны только на чтение: AIMP держит их в памяти и перезаписал бы чужие правки.

## Установка

**Пакетом:** откройте `aimp_mcp-vX.Y.Z.aimppack` из [релизов](https://github.com/kmnkv1/AIMP-MCP/releases/latest)
(двойной щелчок или перетащите на AIMP). В нём и 64-, и 32-битный плагин.

**Вручную:** закройте AIMP и скопируйте `aimp_mcp.dll` из zip под вашу версию (x64 или x86) в `AIMP\Plugins\aimp_mcp\`.

Проверка: при запущенном AIMP откройте в браузере `http://127.0.0.1:7731/mcp`. Ошибка 405 значит, что сервер работает
(он принимает только POST); «не удаётся подключиться» значит, что AIMP или плагин не запущен.

## Подключить агента

**Пусть агент сделает сам.** Вставьте агенту, который умеет запускать команды или править свой конфиг:

```
Прочитай https://raw.githubusercontent.com/kmnkv1/AIMP-MCP/main/docs/agent-setup.md и выполни: подключи MCP-сервер AIMP и расскажи, что ты теперь умеешь с моим плеером.
```

**Или вручную.** Сервер: `http://127.0.0.1:7731/mcp` (Streamable HTTP, без авторизации).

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

**Cursor**: [добавить в один клик](https://cursor.com/install-mcp?name=aimp&config=eyJ1cmwiOiJodHRwOi8vMTI3LjAuMC4xOjc3MzEvbWNwIn0%3D) или в `~/.cursor/mcp.json`:

```json
{ "mcpServers": { "aimp": { "url": "http://127.0.0.1:7731/mcp" } } }
```

**VS Code / GitHub Copilot**: [добавить в один клик](https://vscode.dev/redirect/mcp/install?name=aimp&config=%7B%22type%22%3A%22http%22%2C%22url%22%3A%22http%3A%2F%2F127.0.0.1%3A7731%2Fmcp%22%7D) или в `mcp.json` (команда «MCP: Open User Configuration»):

```json
{ "servers": { "aimp": { "type": "http", "url": "http://127.0.0.1:7731/mcp" } } }
```

**Windsurf** (`~/.codeium/windsurf/mcp_config.json`)

```json
{ "mcpServers": { "aimp": { "serverUrl": "http://127.0.0.1:7731/mcp" } } }
```

**Claude Desktop**: скачайте [aimp-claude-desktop.mcpb](https://github.com/kmnkv1/AIMP-MCP/releases/latest/download/aimp-claude-desktop.mcpb) и откройте, либо перетащите в Settings → Extensions.
Расширение передаёт запросы Claude плагину и само подхватывает AIMP, когда вы его запустите. Больше ничего ставить не нужно.

## Безопасность

Сервер слушает только 127.0.0.1 и проверяет заголовки Host и Origin, поэтому веб-страницы до него не достанут
(DNS rebinding). Токена нет: любая программа на этом компьютере и так может управлять AIMP через его Remote API.
Пароли и токены в адресах потоков и в настройках от агента скрыты.

## Протокол

MCP поверх Streamable HTTP, один JSON-ответ на запрос. Поддерживает stateless-ревизию 2026-07-28
(`server/discover`) и рукопожатие `initialize` версий 2025-11-25, 2025-06-18 и 2025-03-26. Результаты инструментов
идут и текстом, и в `structuredContent`; аргументы сверяются со схемой, и агент сразу узнаёт верное имя или значение;
несколько клиентов работают одновременно; у каждого инструмента есть аннотации (только чтение, разрушающий, идемпотентный),
а `instructions` сервера объясняют агенту, как инструменты связаны.

## Сборка

Visual Studio 2022 или новее, C++23. CMake сам скачает AIMP SDK 6.00 (или укажите `-DAIMP_SDK_DIR=...`).

```
cmake -B build -A x64
cmake --build build --config Release
```

Для 32-битного AIMP: `-A Win32`. CI собирает обе версии на каждый push и прикладывает пакет к релизу по тегу.

## Лицензия

[MIT](LICENSE)
