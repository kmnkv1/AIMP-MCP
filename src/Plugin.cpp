// AIMP MCP: lets AI agents control AIMP through the Model Context Protocol.
//
// The plugin serves MCP over Streamable HTTP at http://127.0.0.1:<port>/mcp, answering every
// request with a single JSON object (no SSE, no sessions). It speaks both the stateless
// 2026-07-28 revision (server/discover, version in _meta) and the older initialize handshake.
// Requests are parsed on the server thread; every AIMP call runs on AIMP's main thread.
// Works with AIMP 5.40 and AIMP 6: the few 6-only properties are used only there.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <oleauto.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <regex>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <variant>
#include <vector>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include "Aimp.h"
#include "apiFileManager.h"
#include "apiMessages.h"
#include "apiMusicLibrary.h"
#include "apiPlayer.h"
#include "apiPlaylists.h"
#include "apiPlugin.h"
#include "apiThreading.h"

namespace {

using namespace std::chrono_literals;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValueType;

#define AIMP_MCP_VERSION L"1.0.1"
constexpr unsigned short kPort = 7731;
constexpr size_t kMaxBody = 1 << 20;
constexpr const wchar_t* kModernVersion = L"2026-07-28";
constexpr const wchar_t* kLegacyVersions[] = { L"2025-11-25", L"2025-06-18", L"2025-03-26" };
constexpr const wchar_t* kOwnPlaylist = L"AIMP MCP"; // where play and add_tracks put tracks unless told otherwise

// ---- Text and JSON --------------------------------------------------------------------------------

std::wstring Q(std::wstring_view text) {
    std::wstring out = L"\"";
    for (const wchar_t c : text) {
        switch (c) {
        case L'"': out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (c < 0x20) {
                out += std::format(L"\\u{:04x}", static_cast<unsigned>(c));
            } else {
                out += c;
            }
        }
    }
    return out + L"\"";
}

std::wstring B(bool value) { return value ? L"true" : L"false"; }

// Numbers rounded to what a person reads: 0.1 s by default; step is 1, 0.1 or 0.01.
std::wstring N(double value, double step = 0.1) {
    std::wstring text = std::format(L"{:.{}f}", value, step >= 1 ? 0 : step >= 0.1 ? 1 : 2);
    if (text.find(L'.') != std::wstring::npos) {
        text.erase(text.find_last_not_of(L'0') + 1);
        if (text.back() == L'.') {
            text.pop_back();
        }
    }
    return text == L"-0" ? L"0" : text;
}

std::wstring Join(const std::vector<std::wstring>& items) {
    std::wstring out = L"[";
    for (const auto& item : items) {
        out += (out.size() > 1 ? L"," : L"") + item;
    }
    return out + L"]";
}

// A JSON object built field by field; empty strings are left out to keep answers short.
class Obj {
public:
    Obj& Raw(std::wstring_view key, std::wstring_view json) {
        body_ += (body_.empty() ? L"" : L",") + Q(key) + L":" + std::wstring(json);
        return *this;
    }
    Obj& Str(std::wstring_view key, std::wstring_view value) { return value.empty() ? *this : Raw(key, Q(value)); }
    Obj& Num(std::wstring_view key, double value, double step = 0.1) { return Raw(key, N(value, step)); }
    Obj& Bool(std::wstring_view key, bool value) { return Raw(key, B(value)); }
    std::wstring Done() const { return L"{" + body_ + L"}"; }

private:
    std::wstring body_;
};

std::string Utf8(std::wstring_view text) {
    std::string out(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

std::wstring Wide(std::string_view text) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

std::wstring Lower(std::wstring text) {
    if (!text.empty()) {
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), static_cast<int>(text.size()), text.data(),
            static_cast<int>(text.size()), nullptr, nullptr, 0);
    }
    return text;
}

bool Contains(const std::wstring& haystack, const std::wstring& lowerNeedle) {
    return Lower(haystack).find(lowerNeedle) != std::wstring::npos;
}

// File names go to the agent and on to its model provider: hide credentials in stream URLs
// (Subsonic's u, t, s and p, and the usual token and key parameters).
std::wstring HideSecrets(const std::wstring& file) {
    static const std::wregex secret(LR"(([?&](?:t|s|p|u|token|access_token|api_?key|key|password)=)[^&#]*)", std::regex::icase);
    return std::regex_replace(file, secret, L"$1***");
}

// ---- Tool arguments, copied out of the JSON on the server thread --------------------------------

using Arg = std::variant<std::monostate, bool, double, std::wstring, std::vector<std::wstring>, std::vector<double>>;
using Args = std::map<std::wstring, Arg>;

Args ToArgs(const JsonObject& object) {
    Args args;
    for (const auto& pair : object) {
        const auto value = pair.Value();
        switch (value.ValueType()) {
        case JsonValueType::Boolean: args[std::wstring(pair.Key())] = value.GetBoolean(); break;
        case JsonValueType::Number: args[std::wstring(pair.Key())] = value.GetNumber(); break;
        case JsonValueType::String: args[std::wstring(pair.Key())] = std::wstring(value.GetString()); break;
        case JsonValueType::Array: {
            std::vector<std::wstring> strings;
            std::vector<double> numbers;
            for (const auto& item : value.GetArray()) {
                if (item.ValueType() == JsonValueType::String) {
                    strings.emplace_back(item.GetString());
                } else if (item.ValueType() == JsonValueType::Number) {
                    numbers.push_back(item.GetNumber());
                }
            }
            args[std::wstring(pair.Key())] = numbers.empty() ? Arg(std::move(strings)) : Arg(std::move(numbers));
            break;
        }
        default: break;
        }
    }
    return args;
}

template <typename T>
std::optional<T> Get(const Args& args, const wchar_t* name) {
    const auto it = args.find(name);
    if (it != args.end() && std::holds_alternative<T>(it->second)) {
        return std::get<T>(it->second);
    }
    return std::nullopt;
}

std::wstring Text(const Args& args, const wchar_t* name) { return Get<std::wstring>(args, name).value_or(L""); }

int Int(const Args& args, const wchar_t* name, int fallback, int low, int high) {
    return static_cast<int>(std::clamp(Get<double>(args, name).value_or(fallback), double(low), double(high)));
}

std::vector<int> Indexes(const Args& args) {
    std::vector<int> out;
    for (const double value : Get<std::vector<double>>(args, L"indexes").value_or(std::vector<double>{})) {
        out.push_back(static_cast<int>(value));
    }
    return out;
}

struct ToolError : std::runtime_error {
    explicit ToolError(const std::wstring& message) : std::runtime_error(Utf8(message)) {}
};

// ---- Tools as tools/list returns them -------------------------------------------------------------

constexpr const wchar_t* kTools = LR"([
{"name":"get_status","title":"Player status","description":"What AIMP is doing now: state, position and duration (seconds), volume 0-100, mute, shuffle, repeat, what happens after the track, the current track with its index in the playing playlist, the playing and active playlists, queue length and sleep timer.","inputSchema":{"type":"object","properties":{},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"player_control","title":"Transport","description":"Press a transport button. Waits until AIMP reacts and returns the new status.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["play","pause","toggle","stop","next","previous"],"description":"toggle = play/pause"}},"required":["action"],"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":false,"openWorldHint":false}},
{"name":"player_set","title":"Position, volume, modes","description":"Set any of: position (seek), volume, mute, shuffle, repeat, after_track. Returns the new status.","inputSchema":{"type":"object","properties":{"position":{"type":"number","minimum":0,"description":"Seconds from the start of the track"},"volume":{"type":"number","minimum":0,"maximum":100},"mute":{"type":"boolean"},"shuffle":{"type":"boolean"},"repeat":{"type":"string","enum":["off","track","playlist"]},"after_track":{"type":"string","enum":["continue","stop","pause"],"description":"What AIMP does when the current track ends"}},"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"search_library","title":"Search the music library","description":"Find tracks in AIMP's music library (local files and any connected library, e.g. cloud or Subsonic). Every word of query must appear in the title, artist or album; title/artist/album/genre narrow by one field (substring, case-insensitive). Returns tracks with ids for play or add_tracks; ids stay valid until AIMP restarts.","inputSchema":{"type":"object","properties":{"query":{"type":"string","description":"Free text, e.g. \"pink floyd money\""},"title":{"type":"string"},"artist":{"type":"string"},"album":{"type":"string"},"genre":{"type":"string"},"library":{"type":"string","description":"Only this library (name as results show it); default: all"},"offset":{"type":"integer","minimum":0,"default":0},"limit":{"type":"integer","minimum":1,"maximum":500,"default":50}},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"add_folder","title":"Add a music folder","description":"Make a playlist that mirrors one or more folders and follows them (AIMP's folder-based smart playlist). AIMP re-reads the folders when it starts and on manage_playlist reload. Use it when the user wants to add a folder of music. AIMP offers plugins no way to add folders to its local music library; for that the user adds the folder in Music Library > Files Monitoring. Calling it again with the same playlist adds more folders to it.","inputSchema":{"type":"object","properties":{"folders":{"type":"array","items":{"type":"string"},"minItems":1,"description":"Absolute folder paths"},"playlist":{"type":"string","description":"Name of the playlist; default: the name of the first folder"},"recursive":{"type":"boolean","default":true,"description":"Include subfolders"}},"required":["folders"],"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"list_playlists","title":"List playlists","description":"All open playlists: id, name, track count, and which one is active (shown) and which is playing.","inputSchema":{"type":"object","properties":{},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_playlist","title":"Playlist tracks","description":"Tracks of a playlist with their indexes, paged. query keeps only tracks whose title, artist or album contain it.","inputSchema":{"type":"object","properties":{"playlist":{"type":"string","description":"Playlist id or name; default: the active one"},"query":{"type":"string"},"offset":{"type":"integer","minimum":0,"default":0},"limit":{"type":"integer","minimum":1,"maximum":500,"default":50}},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_track_info","title":"Track details","description":"All tags and technical details of a track: the playing one by default, or playlist + index. Includes embedded lyrics when the file has them.","inputSchema":{"type":"object","properties":{"playlist":{"type":"string","description":"Playlist id or name; default: the active one"},"index":{"type":"integer","minimum":0}},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"play","title":"Play","description":"Start playback of: library tracks (library_ids from search_library; added to the end of a playlist, default the \"AIMP MCP\" playlist, and the first one plays), a track by playlist + index, a file path or URL, or a whole playlist. Waits until playback starts and returns the new status.","inputSchema":{"type":"object","properties":{"library_ids":{"type":"array","items":{"type":"string"},"minItems":1,"description":"From search_library"},"playlist":{"type":"string","description":"Playlist id or name; default: the active one"},"index":{"type":"integer","minimum":0,"description":"Track index from get_playlist"},"file":{"type":"string","description":"File path or URL, played without adding it to a playlist"}},"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":false,"openWorldHint":false}},
{"name":"add_tracks","title":"Add tracks","description":"Add library tracks (library_ids from search_library) and/or files, folders or URLs to a playlist, then optionally play them or put them in the queue.","inputSchema":{"type":"object","properties":{"playlist":{"type":"string","description":"Playlist id or name; default: the \"AIMP MCP\" playlist, created when needed, so the user's playlists stay untouched"},"library_ids":{"type":"array","items":{"type":"string"}},"files":{"type":"array","items":{"type":"string"},"description":"Paths of files or folders, or URLs"},"position":{"type":"integer","minimum":0,"description":"Insert before this index; default: at the end"},"then":{"type":"string","enum":["nothing","play","queue","queue_next"],"default":"nothing","description":"queue = after the tracks already queued; queue_next = right after the current track"}},"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":false,"openWorldHint":false}},
{"name":"remove_tracks","title":"Remove tracks","description":"Remove tracks from a playlist by index, or all of them. Files on disk are never touched. Indexes shift after removal: read get_playlist again before removing more.","inputSchema":{"type":"object","properties":{"playlist":{"type":"string","description":"Playlist id or name; default: the active one"},"indexes":{"type":"array","items":{"type":"integer","minimum":0},"minItems":1},"all":{"type":"boolean"}},"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":true,"idempotentHint":false,"openWorldHint":false}},
{"name":"manage_playlist","title":"Manage playlists","description":"create a playlist (name), rename, activate (show it in AIMP), sort, reload (re-read the folders of a playlist made by add_folder), or delete (close) a playlist.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["create","rename","activate","sort","reload","delete"]},"playlist":{"type":"string","description":"Playlist id or name; default: the active one"},"name":{"type":"string","description":"For create and rename"},"sort_by":{"type":"string","enum":["title","artist","file","duration","reverse","random"],"description":"For sort"}},"required":["action"],"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":true,"idempotentHint":false,"openWorldHint":false}},
{"name":"queue","title":"Playback queue","description":"The queue plays before the playlist continues. list it, add playlist tracks (add = at the end, add_next = first), remove by queue position, or clear.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["list","add","add_next","remove","clear"]},"playlist":{"type":"string","description":"For add: playlist id or name; default: the active one"},"indexes":{"type":"array","items":{"type":"integer","minimum":0},"description":"add: playlist indexes; remove: queue positions"}},"required":["action"],"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":false,"openWorldHint":false}},
{"name":"audio","title":"Equalizer and effects","description":"Read or change the equalizer (on/off, preset by name, band gains in dB, preamp) and sound effects. Call without arguments to see current values, band frequencies and preset names. reset_effects puts all effects back to neutral.","inputSchema":{"type":"object","properties":{"equalizer":{"type":"boolean"},"preset":{"type":"string","description":"Equalizer preset name"},"bands":{"type":"array","items":{"type":"number","minimum":-15,"maximum":15},"description":"Gains in dB from the lowest band up; fewer values leave the rest unchanged"},"preamp":{"type":"number","minimum":-15,"maximum":15,"description":"dB"},"balance":{"type":"number","minimum":-1,"maximum":1,"description":"-1 left, 0 center, 1 right"},"speed":{"type":"number","minimum":0.5,"maximum":1.5,"description":"1 = normal; changes tempo and pitch"},"tempo":{"type":"number","minimum":0.8,"maximum":1.5,"description":"1 = normal; keeps pitch"},"pitch":{"type":"number","minimum":-10,"maximum":10,"description":"0 = normal"},"bass":{"type":"number","minimum":0,"maximum":2,"description":"Bass boost, 0 = off"},"reverb":{"type":"number","minimum":0,"maximum":1},"echo":{"type":"number","minimum":0,"maximum":1},"chorus":{"type":"number","minimum":0,"maximum":1},"flanger":{"type":"number","minimum":0,"maximum":1},"enhancer":{"type":"number","minimum":1,"maximum":4,"description":"1 = off"},"reset_effects":{"type":"boolean"}},"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"playback_settings","title":"Playback settings","description":"Read or change how tracks change: fades and crossfade for automatic and manual switching (milliseconds), pause between tracks, cross-mixing, going on to the next track. Call without arguments to see current values and the output device.","inputSchema":{"type":"object","properties":{"auto_fading":{"type":"boolean","description":"Fades when a track ends by itself"},"crossfade_ms":{"type":"integer","minimum":0,"maximum":20000},"fade_in_ms":{"type":"integer","minimum":0,"maximum":20000},"fade_out_ms":{"type":"integer","minimum":0,"maximum":20000},"pause_between_ms":{"type":"integer","minimum":0,"maximum":20000},"manual_fading":{"type":"boolean","description":"Fades on next/previous/stop"},"manual_crossfade_ms":{"type":"integer","minimum":0,"maximum":20000},"manual_fade_in_ms":{"type":"integer","minimum":0,"maximum":20000},"manual_fade_out_ms":{"type":"integer","minimum":0,"maximum":20000},"cross_mixing":{"type":"boolean"},"jump_to_next_track":{"type":"boolean","description":"Go on to the next track when one ends"}},"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"sleep_timer","title":"Sleep timer","description":"After the given minutes, stop or pause playback or quit AIMP. minutes = 0 cancels the timer.","inputSchema":{"type":"object","properties":{"minutes":{"type":"number","minimum":0,"maximum":1440},"action":{"type":"string","enum":["stop","pause","quit"],"default":"stop"}},"required":["minutes"],"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
{"name":"get_settings","title":"Read AIMP settings","description":"Search AIMP's saved settings (AIMP.ini) by section or key name, for questions like which output device or skin is set. Read-only: options without a dedicated tool can only be changed in AIMP's Options window. Passwords and user names are hidden.","inputSchema":{"type":"object","properties":{"query":{"type":"string","description":"Part of a section or key name, e.g. \"SoundOut\" or \"Volume\""},"limit":{"type":"integer","minimum":1,"maximum":300,"default":100}},"required":["query"],"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}}
])";

constexpr const wchar_t* kInstructions =
    L"Controls the AIMP music player on this computer. Start with get_status. "
    L"To play music by name: search_library, then play with library_ids (or add_tracks with then=queue_next to play it next); "
    L"such tracks go to the \"AIMP MCP\" playlist unless you name another. To add a folder of music: add_folder. "
    L"Tracks in playlists are addressed by playlist (id or name) + index from get_playlist; indexes shift after adding or removing. "
    L"Transport tools wait for AIMP and return the new status. Times are in seconds unless a field says _ms; volume is 0-100.";

// ---- AIMP glue ------------------------------------------------------------------------------------

class LambdaTask final : public ComObject<IAIMPTask> {
public:
    explicit LambdaTask(std::function<void()> action) : ComObject(IID_IAIMPTask), action_(std::move(action)) {}
    void WINAPI Execute(IAIMPTaskOwner*) override { action_(); }

private:
    std::function<void()> action_;
};

void Check(HRESULT result, const std::wstring& message) {
    if (FAILED(result)) {
        throw ToolError(message);
    }
}

double FloatProperty(IAIMPPropertyList* list, int id) {
    double value = 0;
    return list && SUCCEEDED(list->GetValueAsFloat(id, &value)) ? value : 0;
}

int IntProperty(IAIMPPropertyList* list, int id) {
    int value = 0;
    return list && SUCCEEDED(list->GetValueAsInt32(id, &value)) ? value : 0;
}

// Tags of a file: the short form for lists and status, or everything AIMP knows.
std::wstring TrackJson(IAIMPFileInfo* info, bool detailed) {
    Obj track;
    track.Str(L"title", PropertyString(info, AIMP_FILEINFO_PROPID_TITLE))
        .Str(L"artist", PropertyString(info, AIMP_FILEINFO_PROPID_ARTIST))
        .Str(L"album", PropertyString(info, AIMP_FILEINFO_PROPID_ALBUM))
        .Num(L"duration", FloatProperty(info, AIMP_FILEINFO_PROPID_DURATION));
    if (!detailed) {
        return track.Done();
    }
    static constexpr std::pair<const wchar_t*, int> strings[] = {
        { L"albumArtist", AIMP_FILEINFO_PROPID_ALBUMARTIST }, { L"date", AIMP_FILEINFO_PROPID_DATE },
        { L"genre", AIMP_FILEINFO_PROPID_GENRE }, { L"trackNumber", AIMP_FILEINFO_PROPID_TRACKNUMBER },
        { L"trackTotal", AIMP_FILEINFO_PROPID_TRACKTOTAL }, { L"discNumber", AIMP_FILEINFO_PROPID_DISKNUMBER },
        { L"composer", AIMP_FILEINFO_PROPID_COMPOSER }, { L"conductor", AIMP_FILEINFO_PROPID_CONDUCTOR },
        { L"lyricist", AIMP_FILEINFO_PROPID_LYRICIST }, { L"mood", AIMP_FILEINFO_PROPID_MOOD },
        { L"key", AIMP_FILEINFO_PROPID_KEY }, { L"comment", AIMP_FILEINFO_PROPID_COMMENT },
        { L"copyright", AIMP_FILEINFO_PROPID_COPYRIGHT }, { L"codec", AIMP_FILEINFO_PROPID_CODEC },
        { L"labels", AIMP_FILEINFO_PROPID_ML_LABELS } };
    for (const auto& [name, id] : strings) {
        track.Str(name, PropertyString(info, id));
    }
    static constexpr std::pair<const wchar_t*, int> numbers[] = {
        { L"bpm", AIMP_FILEINFO_PROPID_BPM }, { L"bitrate", AIMP_FILEINFO_PROPID_BITRATE },
        { L"sampleRate", AIMP_FILEINFO_PROPID_SAMPLERATE }, { L"bitDepth", AIMP_FILEINFO_PROPID_BITDEPTH },
        { L"channels", AIMP_FILEINFO_PROPID_CHANNELS }, { L"playCount", AIMP_FILEINFO_PROPID_ML_PLAYCOUNT } };
    for (const auto& [name, id] : numbers) {
        if (const int value = IntProperty(info, id)) {
            track.Num(name, value, 1);
        }
    }
    if (const double rating = FloatProperty(info, AIMP_FILEINFO_PROPID_ML_RATING)) {
        track.Num(L"rating", rating);
    }
    INT64 size = 0;
    if (SUCCEEDED(info->GetValueAsInt64(AIMP_FILEINFO_PROPID_FILESIZE, &size)) && size > 0) {
        track.Num(L"fileSize", static_cast<double>(size), 1);
    }
    track.Str(L"file", HideSecrets(PropertyString(info, AIMP_FILEINFO_PROPID_FILENAME)));
    std::wstring lyrics = PropertyString(info, AIMP_FILEINFO_PROPID_LYRICS);
    if (lyrics.size() > 6000) {
        lyrics = lyrics.substr(0, 6000) + L"\n[...]";
    }
    return track.Str(L"lyrics", lyrics).Done();
}

ComPtr<IAIMPFileInfo> ItemInfo(IAIMPPlaylistItem* item) {
    ComPtr<IAIMPFileInfo> info;
    if (FAILED(item->GetValueAsObject(AIMP_PLAYLISTITEM_PROPID_FILEINFO, IID_IAIMPFileInfo, &info))) {
        info.Detach();
    }
    return info;
}

std::wstring Id(IAIMPPlaylist* playlist) {
    return playlist ? PropertyString(As<IAIMPPropertyList>(playlist, IID_IAIMPPropertyList).Get(), AIMP_PLAYLIST_PROPID_ID) : L"";
}

std::wstring Name(IAIMPPlaylist* playlist) {
    return playlist ? PropertyString(As<IAIMPPropertyList>(playlist, IID_IAIMPPropertyList).Get(), AIMP_PLAYLIST_PROPID_NAME) : L"";
}

Obj PlaylistObj(IAIMPPlaylist* playlist) {
    Obj result;
    result.Str(L"id", Id(playlist)).Str(L"name", Name(playlist)).Num(L"trackCount", playlist->GetItemCount(), 1);
    return result;
}

// A library track found by search_library. Its file name stays here: for Subsonic it is a URL with credentials.
struct LibraryTrack {
    std::wstring file, title, artist, album;
    double duration = 0;
};

// Effects AIMP exposes as float properties: name, message, neutral value, range (from apiMessages.h).
struct Effect {
    const wchar_t* name;
    int message;
    float neutral, low, high;
};
constexpr Effect kEffects[] = {
    { L"balance", AIMP_MSG_PROPERTY_BALANCE, 0, -1, 1 }, { L"speed", AIMP_MSG_PROPERTY_SPEED, 1, 0.5f, 1.5f },
    { L"tempo", AIMP_MSG_PROPERTY_TEMPO, 1, 0.8f, 1.5f }, { L"pitch", AIMP_MSG_PROPERTY_PITCH, 0, -10, 10 },
    { L"bass", AIMP_MSG_PROPERTY_TRUEBASS, 0, 0, 2 }, { L"reverb", AIMP_MSG_PROPERTY_REVERB, 0, 0, 1 },
    { L"echo", AIMP_MSG_PROPERTY_ECHO, 0, 0, 1 }, { L"chorus", AIMP_MSG_PROPERTY_CHORUS, 0, 0, 1 },
    { L"flanger", AIMP_MSG_PROPERTY_FLANGER, 0, 0, 1 }, { L"enhancer", AIMP_MSG_PROPERTY_ENHANCER, 1, 1, 4 } };

// Player properties for playback_settings: argument name, property id, true for a time in ms.
constexpr std::tuple<const wchar_t*, int, bool> kSwitching[] = {
    { L"auto_fading", AIMP_PLAYER_PROPID_AUTOSWITCHING, false },
    { L"crossfade_ms", AIMP_PLAYER_PROPID_AUTOSWITCHING_CROSSFADE, true },
    { L"fade_in_ms", AIMP_PLAYER_PROPID_AUTOSWITCHING_FADEIN, true },
    { L"fade_out_ms", AIMP_PLAYER_PROPID_AUTOSWITCHING_FADEOUT, true },
    { L"pause_between_ms", AIMP_PLAYER_PROPID_AUTOSWITCHING_PAUSE_BETWEEN_TRACKS, true },
    { L"manual_fading", AIMP_PLAYER_PROPID_MANUALSWITCHING, false },
    { L"manual_crossfade_ms", AIMP_PLAYER_PROPID_MANUALSWITCHING_CROSSFADE, true },
    { L"manual_fade_in_ms", AIMP_PLAYER_PROPID_MANUALSWITCHING_FADEIN, true },
    { L"manual_fade_out_ms", AIMP_PLAYER_PROPID_MANUALSWITCHING_FADEOUT, true },
    { L"jump_to_next_track", AIMP_PLAYER_PROPID_AUTO_JUMP_TO_NEXT_TRACK, false } };

class AimpMcpPlugin;
AimpMcpPlugin* g_plugin = nullptr; // for the sleep timer's callback; set while the plugin is loaded

class AimpMcpPlugin final : public ComObject<IAIMPPlugin> {
public:
    AimpMcpPlugin() : ComObject(IID_IUnknown) {}

    PChar WINAPI InfoGet(int index) override {
        switch (index) {
        case AIMP_PLUGIN_INFO_NAME: return const_cast<PChar>(L"AIMP MCP " AIMP_MCP_VERSION);
        case AIMP_PLUGIN_INFO_AUTHOR: return const_cast<PChar>(L"Astra");
        case AIMP_PLUGIN_INFO_SHORT_DESCRIPTION: return const_cast<PChar>(L"Lets AI agents control AIMP over MCP.");
        case AIMP_PLUGIN_INFO_FULL_DESCRIPTION:
            return const_cast<PChar>(L"MCP server for AI agents at http://127.0.0.1:7731/mcp (this computer only). "
                                     L"Claude Code: claude mcp add --transport http aimp http://127.0.0.1:7731/mcp");
        default: return const_cast<PChar>(L"");
        }
    }
    DWORD WINAPI InfoGetCategories() override { return AIMP_PLUGIN_CATEGORY_ADDONS; }

    HRESULT WINAPI Initialize(IAIMPCore* core) override try {
        core_ = core;
        player_ = As<IAIMPServicePlayer>(core, IID_IAIMPServicePlayer);
        playlists_ = As<IAIMPServicePlaylistManager>(core, IID_IAIMPServicePlaylistManager);
        dispatcher_ = As<IAIMPServiceMessageDispatcher>(core, IID_IAIMPServiceMessageDispatcher);
        threads_ = As<IAIMPServiceThreads>(core, IID_IAIMPServiceThreads);
        queue_ = As<IAIMPPlaylistQueue>(core, IID_IAIMPPlaylistQueue);
        equalizer_ = As<IAIMPServicePlayerEqualizer>(core, IID_IAIMPServicePlayerEqualizer);
        presets_ = As<IAIMPServicePlayerEqualizerPresets>(core, IID_IAIMPServicePlayerEqualizerPresets);
        library_ = As<IAIMPServiceMusicLibrary>(core, IID_IAIMPServiceMusicLibrary);
        if (!player_ || !playlists_ || !dispatcher_ || !threads_) {
            return E_FAIL;
        }
        if (const auto version = As<IAIMPServiceVersionInfo>(core, IID_IAIMPServiceVersionInfo)) {
            ComPtr<IAIMPString> text;
            if (SUCCEEDED(version->FormatInfo(&text))) {
                aimpVersion_ = FromAimpString(text.Get());
            } else {
                text.Detach();
            }
            aimp6_ = version->GetVersionID() >= 6000;
        }
        g_plugin = this;
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{ .sin_family = AF_INET, .sin_port = htons(kPort) };
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (listener_ == INVALID_SOCKET || bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0 ||
            listen(listener_, SOMAXCONN) != 0) {
            // ponytail: port busy -> no server, nothing shown; add a setting and a message once there is an options page
            OutputDebugStringW(L"AIMP MCP: cannot listen on 127.0.0.1:7731\n");
            return S_OK;
        }
        server_ = std::thread([this] { Serve(); });
        return S_OK;
    } catch (...) {
        return E_FAIL;
    }

    HRESULT WINAPI Finalize() override {
        *alive_ = false;
        stopping_ = true;
        CancelSleepTimer();
        g_plugin = nullptr;
        if (listener_ != INVALID_SOCKET) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
        shutdown(client_.load(), SD_BOTH);
        if (server_.joinable()) {
            server_.join();
        }
        WSACleanup();
        library_.Reset();
        presets_.Reset();
        equalizer_.Reset();
        queue_.Reset();
        threads_.Reset();
        dispatcher_.Reset();
        playlists_.Reset();
        player_.Reset();
        core_.Reset();
        return S_OK;
    }

    void WINAPI SystemNotification(int, IUnknown*) override {}

private:
    // ---- HTTP -----------------------------------------------------------------------------------

    void Serve() {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        while (!stopping_) {
            const SOCKET client = accept(listener_, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                continue;
            }
            client_ = client;
            try {
                HandleConnection(client);
            } catch (...) {
            }
            client_ = INVALID_SOCKET;
            closesocket(client);
        }
        winrt::uninit_apartment();
    }

    static void Respond(SOCKET client, int status, std::string_view reason, const std::string& body, std::string_view extra = {}) {
        std::string response = std::format("HTTP/1.1 {} {}\r\nConnection: close\r\nContent-Length: {}\r\n{}", status, reason, body.size(), extra);
        if (!body.empty()) {
            response += "Content-Type: application/json\r\n";
        }
        response += "\r\n" + body;
        send(client, response.data(), static_cast<int>(response.size()), 0);
    }

    void HandleConnection(SOCKET client) {
        const DWORD timeoutMs = 10000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof timeoutMs);
        std::string data;
        char buffer[8192];
        size_t headerEnd;
        while ((headerEnd = data.find("\r\n\r\n")) == std::string::npos) {
            const int read = recv(client, buffer, sizeof buffer, 0);
            if (read <= 0 || data.size() > 64 * 1024) {
                return;
            }
            data.append(buffer, read);
        }
        // Request line and the few headers that matter, names lower-cased.
        std::string requestLine = data.substr(0, data.find("\r\n"));
        std::map<std::string, std::string> headers;
        for (size_t at = requestLine.size() + 2; at < headerEnd;) {
            const size_t end = data.find("\r\n", at);
            const std::string line = data.substr(at, end - at);
            at = end + 2;
            const size_t colon = line.find(':');
            if (colon == std::string::npos) {
                continue;
            }
            std::string name = line.substr(0, colon);
            for (auto& c : name) {
                c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            }
            const size_t valueStart = line.find_first_not_of(' ', colon + 1);
            headers[name] = valueStart == std::string::npos ? "" : line.substr(valueStart);
        }
        const std::string method = requestLine.substr(0, requestLine.find(' '));
        std::string path = requestLine.substr(method.size() + 1);
        path = path.substr(0, path.find_first_of(" ?"));
        if (path != "/mcp") {
            return Respond(client, 404, "Not Found", "");
        }
        // DNS rebinding: a web page may reach 127.0.0.1 only under a foreign host name or origin.
        const std::string self[] = { std::format("127.0.0.1:{}", kPort), std::format("localhost:{}", kPort) };
        const auto isSelf = [&](const std::string& value, std::string_view prefix) {
            return std::ranges::any_of(self, [&](const std::string& host) { return value == std::string(prefix) + host; });
        };
        if (!isSelf(headers["host"], "") || (headers.contains("origin") && !isSelf(headers["origin"], "http://"))) {
            return Respond(client, 403, "Forbidden", "");
        }
        if (method != "POST") {
            return Respond(client, 405, "Method Not Allowed", "", "Allow: POST\r\n");
        }
        std::string body = data.substr(headerEnd + 4);
        const unsigned long long length = std::strtoull(headers["content-length"].c_str(), nullptr, 10); // 64-bit on x86 too
        if (length > kMaxBody) {
            return Respond(client, 413, "Payload Too Large", "");
        }
        while (body.size() < length) {
            const int read = recv(client, buffer, sizeof buffer, 0);
            if (read <= 0) {
                return;
            }
            body.append(buffer, read);
        }
        body.resize(static_cast<size_t>(length));
        std::pair<int, std::wstring> answer;
        try {
            answer = HandleMessage(Wide(body), Wide(headers["mcp-protocol-version"]));
        } catch (...) { // a member of the wrong JSON type
            answer = { 400, Error(L"null", -32602, L"Invalid params: check the types of method, params and arguments") };
        }
        const auto& [status, json] = answer;
        Respond(client, status, status == 200 ? "OK" : status == 202 ? "Accepted" : status == 404 ? "Not Found" : "Bad Request", Utf8(json));
    }

    // ---- JSON-RPC / MCP -------------------------------------------------------------------------

    static std::wstring Error(const std::wstring& id, int code, std::wstring_view message, std::wstring_view data = {}) {
        return std::format(LR"({{"jsonrpc":"2.0","id":{},"error":{{"code":{},"message":{}{}}}}})", id, code, Q(message),
            data.empty() ? L"" : L",\"data\":" + std::wstring(data));
    }

    static bool Supported(std::wstring_view version) {
        return version == kModernVersion || std::ranges::find(kLegacyVersions, version) != std::end(kLegacyVersions);
    }

    std::pair<int, std::wstring> HandleMessage(const std::wstring& body, std::wstring version) {
        JsonObject message{ nullptr };
        if (!JsonObject::TryParse(body, message)) {
            return { 400, Error(L"null", -32700, L"Parse error") };
        }
        if (!message.HasKey(L"id")) {
            return { 202, L"" }; // notifications/initialized and friends: nothing to do
        }
        const std::wstring id(message.GetNamedValue(L"id").Stringify());
        const std::wstring method(message.GetNamedString(L"method", L""));
        const JsonObject params = message.HasKey(L"params") && message.GetNamedValue(L"params").ValueType() == JsonValueType::Object
            ? message.GetNamedObject(L"params") : JsonObject();
        if (const auto meta = params.GetNamedObject(L"_meta", JsonObject()); meta.HasKey(L"io.modelcontextprotocol/protocolVersion")) {
            version = meta.GetNamedString(L"io.modelcontextprotocol/protocolVersion", version);
        }
        const std::wstring supported = std::format(LR"(["{}","{}","{}","{}"])", kModernVersion, kLegacyVersions[0], kLegacyVersions[1], kLegacyVersions[2]);
        if (!version.empty() && !Supported(version)) {
            return { 400, Error(id, -32022, L"Unsupported protocol version", std::format(LR"({{"supported":{},"requested":{}}})", supported, Q(version))) };
        }
        const bool modern = version == kModernVersion;
        const std::wstring serverInfo = LR"({"name":"aimp","title":"AIMP","version":")" AIMP_MCP_VERSION LR"("})";

        std::wstring result;
        if (method == L"initialize") {
            const std::wstring requested(params.GetNamedString(L"protocolVersion", L""));
            const bool legacy = std::ranges::find(kLegacyVersions, requested) != std::end(kLegacyVersions);
            result = std::format(LR"("protocolVersion":{},"capabilities":{{"tools":{{}}}},"serverInfo":{},"instructions":{})",
                Q(legacy ? requested : kLegacyVersions[0]), serverInfo, Q(kInstructions));
        } else if (method == L"server/discover") {
            result = std::format(LR"("supportedVersions":{},"capabilities":{{"tools":{{}}}},"instructions":{})", supported, Q(kInstructions));
        } else if (method == L"ping") {
        } else if (method == L"tools/list") {
            result = std::wstring(L"\"tools\":") + kTools;
        } else if (method == L"tools/call") {
            const std::wstring name(params.GetNamedString(L"name", L""));
            const Args args = ToArgs(params.GetNamedObject(L"arguments", JsonObject()));
            const auto [text, failed] = CallTool(name, args);
            // A tool's JSON goes both as text (for every client) and as structuredContent.
            result = std::format(LR"("content":[{{"type":"text","text":{}}}],{}"isError":{})", Q(text),
                failed ? L"" : L"\"structuredContent\":" + text + L",", B(failed));
        } else {
            return { modern ? 404 : 200, Error(id, -32601, L"Method not found") };
        }
        if (modern || method == L"server/discover") {
            result += (result.empty() ? L"" : L",") + std::format(LR"("_meta":{{"io.modelcontextprotocol/serverInfo":{}}})", serverInfo);
        }
        return { 200, std::format(LR"({{"jsonrpc":"2.0","id":{},"result":{{"resultType":"complete"{}{}}}}})", id, result.empty() ? L"" : L",", result) };
    }

    // ---- Calling into AIMP ----------------------------------------------------------------------

    using Outcome = std::pair<std::wstring, bool>; // text, failed

    // Runs work on AIMP's main thread and waits for it, without ever blocking AIMP's shutdown.
    Outcome RunOnMain(std::function<std::wstring()> work) {
        struct Call {
            std::mutex mutex;
            std::condition_variable done;
            bool finished = false;
            Outcome outcome;
        };
        const auto call = std::make_shared<Call>();
        ComPtr<IAIMPTask> task;
        task.Attach(new LambdaTask([alive = alive_, call, work = std::move(work)] {
            Outcome outcome{ L"AIMP is closing.", true };
            if (*alive) {
                try {
                    outcome = { work(), false };
                } catch (const std::exception& error) {
                    outcome = { Wide(error.what()), true };
                } catch (...) {
                    outcome = { L"AIMP failed while doing this.", true };
                }
            }
            std::lock_guard lock(call->mutex);
            call->outcome = std::move(outcome), call->finished = true;
            call->done.notify_all();
        }));
        if (FAILED(threads_->ExecuteInMainThread(task.Get(), 0))) {
            return { L"AIMP did not accept the request.", true };
        }
        std::unique_lock lock(call->mutex);
        for (int waited = 0; !call->finished && !stopping_ && waited < 300; ++waited) {
            call->done.wait_for(lock, 100ms);
        }
        return call->finished ? call->outcome : Outcome{ L"AIMP did not answer in 30 s.", true };
    }

    // Transport commands take effect a moment later: wait for the player to change, then report it.
    Outcome CallTool(const std::wstring& name, const Args& args) {
        const bool settles = name == L"player_control" || name == L"play";
        const std::wstring before = settles ? RunOnMain([this] { return Signature(); }).first : L"";
        Outcome outcome = RunOnMain([this, name, args] { return RunTool(name, args); });
        if (!settles || outcome.second) {
            return outcome;
        }
        for (int i = 0; i < 30 && !stopping_; ++i) {
            std::this_thread::sleep_for(100ms);
            if (RunOnMain([this] { return Signature(); }).first != before) {
                std::this_thread::sleep_for(150ms); // let the new track's tags load
                break;
            }
        }
        const Outcome status = RunOnMain([this] { return Status(); });
        return outcome.first.empty() || status.second ? status : Outcome{ Obj().Raw(L"added", outcome.first).Raw(L"status", status.first).Done(), false };
    }

    // ---- Tools (AIMP's main thread) -------------------------------------------------------------

    std::wstring RunTool(const std::wstring& name, const Args& args) {
        if (name == L"get_status") return Status();
        if (name == L"player_control") return Control(args);
        if (name == L"player_set") return PlayerSet(args);
        if (name == L"search_library") return SearchLibrary(args);
        if (name == L"add_folder") return AddFolder(args);
        if (name == L"list_playlists") return ListPlaylists();
        if (name == L"get_playlist") return GetPlaylist(args);
        if (name == L"get_track_info") return TrackInfo(args);
        if (name == L"play") return Play(args);
        if (name == L"add_tracks") return AddTracks(args, Text(args, L"then"));
        if (name == L"remove_tracks") return RemoveTracks(args);
        if (name == L"manage_playlist") return ManagePlaylist(args);
        if (name == L"queue") return Queue(args);
        if (name == L"audio") return Audio(args);
        if (name == L"playback_settings") return PlaybackSettings(args);
        if (name == L"sleep_timer") return SleepTimer(args);
        if (name == L"get_settings") return GetSettings(args);
        throw ToolError(L"Unknown tool: " + name + L". Call tools/list for the tool names.");
    }

    std::wstring Control(const Args& args) {
        static const std::map<std::wstring, int> commands = {
            { L"play", AIMP_MSG_CMD_PLAY }, { L"pause", AIMP_MSG_CMD_PAUSE }, { L"toggle", AIMP_MSG_CMD_PLAYPAUSE },
            { L"stop", AIMP_MSG_CMD_STOP }, { L"next", AIMP_MSG_CMD_NEXT }, { L"previous", AIMP_MSG_CMD_PREV } };
        const auto command = commands.find(Text(args, L"action"));
        if (command == commands.end()) {
            throw ToolError(L"action must be one of play, pause, toggle, stop, next, previous.");
        }
        dispatcher_->Send(command->second, 0, nullptr);
        return L"";
    }

    template <typename T>
    T GetProperty(int message) {
        T value{};
        dispatcher_->Send(message, AIMP_MSG_PROPVALUE_GET, &value);
        return value;
    }

    template <typename T>
    void SetProperty(int message, T value) {
        dispatcher_->Send(message, AIMP_MSG_PROPVALUE_SET, &value);
    }

    // AIMP 6 has a repeat mode; AIMP 5.40 has "repeat track" plus an action at the end of the playlist.
    std::wstring Repeat() {
        if (aimp6_) {
            const int mode = GetProperty<int>(AIMP_MSG_PROPERTY_REPEAT_MODE);
            return mode == 1 ? L"track" : mode == 2 ? L"playlist" : L"off";
        }
        if (GetProperty<BOOL>(AIMP_MSG_PROPERTY_REPEAT)) {
            return L"track";
        }
        return GetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_PLAYLIST) == 1 ? L"playlist" : L"off";
    }

    void SetRepeat(const std::wstring& mode) {
        if (mode != L"off" && mode != L"track" && mode != L"playlist") {
            throw ToolError(L"repeat must be off, track or playlist.");
        }
        if (aimp6_) {
            return SetProperty<int>(AIMP_MSG_PROPERTY_REPEAT_MODE, mode == L"track" ? 1 : mode == L"playlist" ? 2 : 0);
        }
        SetProperty<BOOL>(AIMP_MSG_PROPERTY_REPEAT, mode == L"track");
        if (mode == L"playlist" || GetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_PLAYLIST) == 1) {
            SetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_PLAYLIST, mode == L"playlist" ? 1 : 2); // 2 = do nothing
        }
    }

    std::wstring PlayerSet(const Args& args) {
        if (const auto position = Get<double>(args, L"position")) {
            Check(player_->SetPosition(*position), L"Nothing is playing to seek in.");
        }
        if (const auto volume = Get<double>(args, L"volume")) {
            player_->SetVolume(static_cast<float>(std::clamp(*volume, 0.0, 100.0) / 100.0));
        }
        if (const auto mute = Get<bool>(args, L"mute")) {
            player_->SetMute(*mute);
        }
        if (const auto shuffle = Get<bool>(args, L"shuffle")) {
            SetProperty<BOOL>(AIMP_MSG_PROPERTY_SHUFFLE, *shuffle);
        }
        if (const auto repeat = Get<std::wstring>(args, L"repeat")) {
            SetRepeat(*repeat);
        }
        if (const auto after = Get<std::wstring>(args, L"after_track")) {
            static const std::map<std::wstring, int> actions = { { L"continue", 0 }, { L"stop", 1 }, { L"pause", 2 } };
            const auto action = actions.find(*after);
            if (action == actions.end()) {
                throw ToolError(L"after_track must be continue, stop or pause.");
            }
            SetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_TRACK, action->second);
        }
        return Status();
    }

    // What a transport command changes: the state and the playing track.
    std::wstring Signature() {
        ComPtr<IAIMPPlaylistItem> item;
        if (FAILED(player_->GetPlaylistItem(&item))) {
            item.Detach();
        }
        return std::format(L"{}|{}|{}", player_->GetState(), static_cast<void*>(item.Get()),
            item ? PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_FILENAME) : L"");
    }

    std::wstring Status() {
        static constexpr const wchar_t* states[] = { L"stopped", L"paused", L"playing" };
        static constexpr const wchar_t* afterTrack[] = { L"continue", L"stop", L"pause" };
        const int state = player_->GetState();
        double position = 0, duration = 0;
        float volume = 0;
        BOOL mute = FALSE;
        player_->GetPosition(&position);
        player_->GetDuration(&duration);
        player_->GetVolume(&volume);
        player_->GetMute(&mute);
        const int after = GetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_TRACK);
        Obj status;
        status.Str(L"state", state >= 0 && state <= 2 ? states[state] : L"unknown").Num(L"position", position).Num(L"duration", duration)
            .Num(L"volume", volume * 100, 1).Bool(L"mute", mute).Bool(L"shuffle", GetProperty<BOOL>(AIMP_MSG_PROPERTY_SHUFFLE))
            .Str(L"repeat", Repeat()).Str(L"afterTrack", after >= 0 && after <= 2 ? afterTrack[after] : L"continue");
        ComPtr<IAIMPFileInfo> info;
        if (state != AIMP_PLAYER_STATE_STOPPED && SUCCEEDED(player_->GetInfo(&info)) && info) {
            status.Raw(L"track", TrackJson(info.Get(), false));
        } else {
            info.Detach();
        }
        ComPtr<IAIMPPlaylistItem> item;
        if (SUCCEEDED(player_->GetPlaylistItem(&item)) && item) {
            status.Num(L"trackIndex", IntProperty(item.Get(), AIMP_PLAYLISTITEM_PROPID_INDEX), 1);
        } else {
            item.Detach();
        }
        const auto ref = [](const ComPtr<IAIMPPlaylist>& playlist) {
            return playlist ? Obj().Str(L"id", Id(playlist.Get())).Str(L"name", Name(playlist.Get())).Done() : std::wstring(L"null");
        };
        status.Raw(L"playingPlaylist", ref(PlayingPlaylist())).Raw(L"activePlaylist", ref(ActivePlaylist()));
        if (queue_) {
            status.Num(L"queueLength", queue_->GetItemCount(), 1);
        }
        if (sleepTimer_) {
            const double left = std::chrono::duration<double>(sleepDeadline_ - std::chrono::steady_clock::now()).count();
            status.Raw(L"sleepTimer", Obj().Str(L"action", sleepAction_).Num(L"minutesLeft", std::max(0.0, left / 60)).Done());
        }
        return status.Str(L"aimp", aimpVersion_).Done();
    }

    ComPtr<IAIMPPlaylist> ActivePlaylist() {
        ComPtr<IAIMPPlaylist> playlist;
        if (FAILED(playlists_->GetActivePlaylist(&playlist))) {
            playlist.Detach();
        }
        return playlist;
    }

    ComPtr<IAIMPPlaylist> PlayingPlaylist() {
        ComPtr<IAIMPPlaylist> playlist;
        if (FAILED(playlists_->GetPlayingPlaylist(&playlist))) {
            playlist.Detach();
        }
        return playlist;
    }

    // The playlist named by the "playlist" argument (id first, then name), or the active one.
    ComPtr<IAIMPPlaylist> FindPlaylist(const Args& args) {
        const auto key = Get<std::wstring>(args, L"playlist");
        if (!key) {
            if (auto playlist = ActivePlaylist()) {
                return playlist;
            }
            throw ToolError(L"There is no active playlist. Create one with manage_playlist (action create).");
        }
        const auto text = MakeAimpString(core_.Get(), *key);
        ComPtr<IAIMPPlaylist> playlist;
        if (SUCCEEDED(playlists_->GetLoadedPlaylistByID(text.Get(), &playlist)) && playlist) {
            return playlist;
        }
        playlist.Detach();
        if (SUCCEEDED(playlists_->GetLoadedPlaylistByName(text.Get(), &playlist)) && playlist) {
            return playlist;
        }
        playlist.Detach();
        std::vector<std::wstring> names;
        for (int i = 0; i < playlists_->GetLoadedPlaylistCount(); ++i) {
            ComPtr<IAIMPPlaylist> other;
            if (SUCCEEDED(playlists_->GetLoadedPlaylist(i, &other)) && other) {
                names.push_back(Q(Name(other.Get())));
            } else {
                other.Detach();
            }
        }
        throw ToolError(L"No open playlist has the id or name \"" + *key + L"\". Open playlists: " + Join(names));
    }

    // Where added tracks go: the named playlist, or our own one, so the user's playlists stay as they are.
    ComPtr<IAIMPPlaylist> TargetPlaylist(const Args& args) {
        if (Get<std::wstring>(args, L"playlist")) {
            return FindPlaylist(args);
        }
        const auto name = MakeAimpString(core_.Get(), kOwnPlaylist);
        ComPtr<IAIMPPlaylist> playlist;
        if (SUCCEEDED(playlists_->GetLoadedPlaylistByName(name.Get(), &playlist)) && playlist) {
            return playlist;
        }
        playlist.Detach();
        Check(playlists_->CreatePlaylist(name.Get(), FALSE, &playlist), L"AIMP could not create a playlist for the tracks.");
        return playlist;
    }

    static ComPtr<IAIMPPlaylistItem> Item(IAIMPPlaylist* playlist, int index) {
        ComPtr<IAIMPPlaylistItem> item;
        if (index < 0 || FAILED(playlist->GetItem(index, IID_IAIMPPlaylistItem, &item)) || !item) {
            item.Detach();
            throw ToolError(std::format(L"Playlist \"{}\" has no track {}; it has {} (indexes 0-{}).", Name(playlist), index,
                playlist->GetItemCount(), playlist->GetItemCount() - 1));
        }
        return item;
    }

    std::wstring ListPlaylists() {
        const std::wstring active = Id(ActivePlaylist().Get()), playing = Id(PlayingPlaylist().Get());
        std::vector<std::wstring> items;
        for (int i = 0; i < playlists_->GetLoadedPlaylistCount(); ++i) {
            ComPtr<IAIMPPlaylist> playlist;
            if (FAILED(playlists_->GetLoadedPlaylist(i, &playlist)) || !playlist) {
                playlist.Detach();
                continue;
            }
            const std::wstring id = Id(playlist.Get());
            items.push_back(PlaylistObj(playlist.Get()).Bool(L"active", id == active).Bool(L"playing", id == playing).Done());
        }
        return Obj().Raw(L"playlists", Join(items)).Done();
    }

    std::wstring GetPlaylist(const Args& args) {
        const auto playlist = FindPlaylist(args);
        const int offset = Int(args, L"offset", 0, 0, INT_MAX), limit = Int(args, L"limit", 50, 1, 500);
        const std::wstring query = Lower(Text(args, L"query"));
        std::vector<std::wstring> tracks;
        int matched = 0, next = -1;
        for (int i = 0; i < playlist->GetItemCount(); ++i) {
            ComPtr<IAIMPPlaylistItem> item;
            if (FAILED(playlist->GetItem(i, IID_IAIMPPlaylistItem, &item)) || !item) {
                item.Detach();
                continue;
            }
            const auto info = ItemInfo(item.Get());
            if (!query.empty() && !Contains(PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_DISPLAYTEXT) + L" " +
                    PropertyString(info.Get(), AIMP_FILEINFO_PROPID_ALBUM), query)) {
                continue;
            }
            if (matched++ < offset) {
                continue;
            }
            if (static_cast<int>(tracks.size()) == limit) {
                next = offset + limit;
                break;
            }
            const std::wstring track = info ? TrackJson(info.Get(), false)
                                            : Obj().Str(L"title", PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_DISPLAYTEXT)).Done();
            tracks.push_back(L"{\"index\":" + std::to_wstring(i) + (track.size() > 2 ? L"," : L"") + track.substr(1));
        }
        auto result = PlaylistObj(playlist.Get());
        const int playing = IntProperty(As<IAIMPPropertyList>(playlist.Get(), IID_IAIMPPropertyList).Get(), AIMP_PLAYLIST_PROPID_PLAYINGINDEX);
        if (playing >= 0 && PlayingPlaylist().Get() == playlist.Get()) {
            result.Num(L"playingIndex", playing, 1);
        }
        result.Raw(L"tracks", Join(tracks));
        if (next >= 0) {
            result.Num(L"nextOffset", next, 1);
        }
        return result.Done();
    }

    std::wstring TrackInfo(const Args& args) {
        ComPtr<IAIMPFileInfo> info;
        if (const auto index = Get<double>(args, L"index")) {
            const auto playlist = FindPlaylist(args);
            info = ItemInfo(Item(playlist.Get(), static_cast<int>(*index)).Get());
        } else if (player_->GetState() == AIMP_PLAYER_STATE_STOPPED || FAILED(player_->GetInfo(&info)) || !info) {
            info.Detach();
            throw ToolError(L"Nothing is playing. Give playlist and index to describe a playlist track.");
        }
        if (!info) {
            throw ToolError(L"AIMP has no details for that track.");
        }
        return TrackJson(info.Get(), true);
    }

    std::wstring Play(const Args& args) {
        if (Get<std::vector<std::wstring>>(args, L"library_ids")) {
            return AddTracks(args, L"play");
        }
        if (const auto file = Get<std::wstring>(args, L"file")) {
            Check(player_->Play4(MakeAimpString(core_.Get(), *file).Get(), 0), L"AIMP could not play " + *file);
        } else if (const auto index = Get<double>(args, L"index")) {
            const auto playlist = FindPlaylist(args);
            Check(player_->Play2(Item(playlist.Get(), static_cast<int>(*index)).Get()), L"AIMP could not play that track.");
        } else {
            Check(player_->Play3(FindPlaylist(args).Get()), L"AIMP could not play that playlist; is it empty?");
        }
        return L"";
    }

    std::wstring AddTracks(const Args& args, std::wstring then) {
        if (then.empty()) {
            then = L"nothing";
        }
        if (then != L"nothing" && then != L"play" && then != L"queue" && then != L"queue_next") {
            throw ToolError(L"then must be nothing, play, queue or queue_next.");
        }
        const auto ids = Get<std::vector<std::wstring>>(args, L"library_ids").value_or(std::vector<std::wstring>{});
        const auto files = Get<std::vector<std::wstring>>(args, L"files").value_or(std::vector<std::wstring>{});
        if (ids.empty() && files.empty()) {
            throw ToolError(L"Give library_ids (from search_library) or files.");
        }
        // The library already has the tags; handing them over spares AIMP reading every file or stream.
        const auto tracks = Create<IAIMPObjectList>(core_.Get(), IID_IAIMPObjectList);
        for (const auto& id : ids) {
            const auto found = libraryTracks_.find(id);
            if (found == libraryTracks_.end()) {
                throw ToolError(L"Unknown library id \"" + id + L"\". Ids come from search_library and last until AIMP restarts: search again.");
            }
            const auto info = Create<IAIMPFileInfo>(core_.Get(), IID_IAIMPFileInfo);
            SetPropertyString(core_.Get(), info.Get(), AIMP_FILEINFO_PROPID_FILENAME, found->second.file);
            SetPropertyString(core_.Get(), info.Get(), AIMP_FILEINFO_PROPID_TITLE, found->second.title);
            SetPropertyString(core_.Get(), info.Get(), AIMP_FILEINFO_PROPID_ARTIST, found->second.artist);
            SetPropertyString(core_.Get(), info.Get(), AIMP_FILEINFO_PROPID_ALBUM, found->second.album);
            info->SetValueAsFloat(AIMP_FILEINFO_PROPID_DURATION, found->second.duration);
            tracks->Add(info.Get());
        }
        const auto playlist = TargetPlaylist(args);
        const int before = playlist->GetItemCount();
        const int at = Get<double>(args, L"position") ? Int(args, L"position", 0, 0, before) : -1;
        if (!ids.empty()) {
            Check(playlist->AddList(tracks.Get(), AIMP_PLAYLIST_ADD_FLAGS_FILEINFO | AIMP_PLAYLIST_ADD_FLAGS_NOCHECKFORMAT | AIMP_PLAYLIST_ADD_FLAGS_NOTHREADING, at),
                L"AIMP could not add the library tracks.");
        }
        const bool background = !files.empty() && then == L"nothing";
        if (!files.empty()) {
            const auto list = Create<IAIMPObjectList>(core_.Get(), IID_IAIMPObjectList);
            for (const auto& file : files) {
                list->Add(MakeAimpString(core_.Get(), file).Get());
            }
            // Big folders load in the background unless the files are needed right away.
            Check(playlist->AddList(list.Get(), background ? 0 : AIMP_PLAYLIST_ADD_FLAGS_NOTHREADING,
                      at < 0 ? -1 : at + playlist->GetItemCount() - before),
                L"AIMP could not add the files.");
        }
        const int added = playlist->GetItemCount() - before, first = at < 0 ? before : at;
        if (then != L"nothing") {
            if (added <= 0) {
                throw ToolError(L"Nothing was added: check that the files exist and AIMP can play them.");
            }
            if (then == L"play") {
                Check(player_->Play2(Item(playlist.Get(), first).Get()), L"AIMP could not play the added track.");
            } else {
                if (!queue_) {
                    throw ToolError(L"This AIMP has no playback queue.");
                }
                const auto items = Create<IAIMPObjectList>(core_.Get(), IID_IAIMPObjectList);
                for (int i = first; i < first + added; ++i) {
                    items->Add(Item(playlist.Get(), i).Get());
                }
                Check(queue_->AddList(items.Get(), then == L"queue_next"), L"AIMP could not queue the tracks.");
            }
        }
        auto result = Obj().Raw(L"playlist", PlaylistObj(playlist.Get()).Done()).Num(L"added", added, 1).Num(L"firstIndex", first, 1);
        if (background) {
            result.Str(L"note", L"Files are still loading in the background; get_playlist shows them when done.");
        }
        return result.Done();
    }

    std::wstring RemoveTracks(const Args& args) {
        const auto playlist = FindPlaylist(args);
        if (Get<bool>(args, L"all").value_or(false)) {
            Check(playlist->DeleteAll(), L"AIMP could not clear the playlist.");
        } else {
            auto indexes = Indexes(args);
            if (indexes.empty()) {
                throw ToolError(L"Give indexes, or all: true.");
            }
            for (const int index : indexes) {
                Item(playlist.Get(), index); // all valid before anything goes
            }
            std::ranges::sort(indexes, std::greater{});
            indexes.erase(std::unique(indexes.begin(), indexes.end()), indexes.end());
            for (const int index : indexes) {
                Check(playlist->Delete2(index), std::format(L"AIMP could not remove track {}.", index));
            }
        }
        return PlaylistObj(playlist.Get()).Done();
    }

    std::wstring ManagePlaylist(const Args& args) {
        const std::wstring action = Text(args, L"action"), name = Text(args, L"name");
        if (action == L"create") {
            if (name.empty()) {
                throw ToolError(L"Give the name of the new playlist.");
            }
            ComPtr<IAIMPPlaylist> playlist;
            Check(playlists_->CreatePlaylist(MakeAimpString(core_.Get(), name).Get(), TRUE, &playlist), L"AIMP could not create the playlist.");
            return PlaylistObj(playlist.Get()).Done();
        }
        const auto playlist = FindPlaylist(args);
        if (action == L"rename") {
            if (name.empty()) {
                throw ToolError(L"Give the new name.");
            }
            SetPropertyString(core_.Get(), As<IAIMPPropertyList>(playlist.Get(), IID_IAIMPPropertyList).Get(), AIMP_PLAYLIST_PROPID_NAME, name);
        } else if (action == L"activate") {
            Check(playlists_->SetActivePlaylist(playlist.Get()), L"AIMP could not switch playlists.");
        } else if (action == L"sort") {
            static const std::map<std::wstring, int> modes = {
                { L"title", AIMP_PLAYLIST_SORTMODE_TITLE }, { L"artist", AIMP_PLAYLIST_SORTMODE_ARTIST }, { L"file", AIMP_PLAYLIST_SORTMODE_FILENAME },
                { L"duration", AIMP_PLAYLIST_SORTMODE_DURATION }, { L"reverse", AIMP_PLAYLIST_SORTMODE_INVERSE }, { L"random", AIMP_PLAYLIST_SORTMODE_RANDOMIZE } };
            const auto mode = modes.find(Text(args, L"sort_by"));
            if (mode == modes.end()) {
                throw ToolError(L"sort_by must be title, artist, file, duration, reverse or random.");
            }
            Check(playlist->Sort(mode->second), L"AIMP could not sort the playlist.");
        } else if (action == L"reload") {
            ComPtr<IAIMPPlaylistPreimage> preimage;
            if (FAILED(As<IAIMPPropertyList>(playlist.Get(), IID_IAIMPPropertyList)->GetValueAsObject(AIMP_PLAYLIST_PROPID_PREIMAGE,
                    IID_IAIMPPlaylistPreimage, reinterpret_cast<void**>(preimage.GetAddressOf()))) || !preimage) {
                preimage.Detach();
                throw ToolError(L"Playlist \"" + Name(playlist.Get()) + L"\" is not linked to folders; add_folder makes such playlists.");
            }
            Check(playlist->ReloadFromPreimage(), L"AIMP could not reload the playlist.");
        } else if (action == L"delete") {
            const std::wstring result = Obj().Str(L"deleted", Name(playlist.Get())).Done();
            Check(playlist->Close(AIMP_PLAYLIST_CLOSE_FLAGS_FORCE_REMOVE), L"AIMP could not delete the playlist.");
            return result;
        } else {
            throw ToolError(L"action must be create, rename, activate, sort, reload or delete.");
        }
        return PlaylistObj(playlist.Get()).Done();
    }

    ComPtr<IAIMPPlaylistItem> Queued(int position) {
        ComPtr<IAIMPPlaylistItem> item;
        if (FAILED(queue_->GetItem(position, IID_IAIMPPlaylistItem, &item)) || !item) {
            item.Detach();
            throw ToolError(std::format(L"The queue has no position {}; it holds {}.", position, queue_->GetItemCount()));
        }
        return item;
    }

    std::wstring Queue(const Args& args) {
        if (!queue_) {
            throw ToolError(L"This AIMP has no playback queue.");
        }
        const std::wstring action = Text(args, L"action");
        if (action == L"add" || action == L"add_next") {
            const auto playlist = FindPlaylist(args);
            const auto indexes = Indexes(args);
            if (indexes.empty()) {
                throw ToolError(L"Give indexes of playlist tracks to queue.");
            }
            const auto items = Create<IAIMPObjectList>(core_.Get(), IID_IAIMPObjectList);
            for (const int index : indexes) {
                items->Add(Item(playlist.Get(), index).Get());
            }
            Check(queue_->AddList(items.Get(), action == L"add_next"), L"AIMP could not queue the tracks.");
        } else if (action == L"remove") {
            const auto positions = Indexes(args);
            if (positions.empty()) {
                throw ToolError(L"Give indexes: positions in the queue, as queue list shows them.");
            }
            std::vector<ComPtr<IAIMPPlaylistItem>> items;
            for (const int position : positions) {
                items.push_back(Queued(position));
            }
            for (const auto& item : items) {
                queue_->Delete(item.Get());
            }
        } else if (action == L"clear") {
            if (const auto queue3 = As<IAIMPPlaylistQueue3>(queue_.Get(), IID_IAIMPPlaylistQueue3)) {
                queue3->Clear();
            } else { // AIMP 5.40
                for (int left = queue_->GetItemCount(); left > 0 && SUCCEEDED(queue_->Delete(Queued(0).Get())); --left) {
                }
            }
        } else if (action != L"list") {
            throw ToolError(L"action must be list, add, add_next, remove or clear.");
        }
        std::vector<std::wstring> items;
        for (int i = 0; i < queue_->GetItemCount() && i < 200; ++i) {
            const auto item = Queued(i);
            ComPtr<IAIMPPlaylist> playlist;
            if (FAILED(item->GetValueAsObject(AIMP_PLAYLISTITEM_PROPID_PLAYLIST, IID_IAIMPPlaylist, &playlist))) {
                playlist.Detach();
            }
            items.push_back(Obj().Num(L"position", i, 1).Str(L"title", PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_DISPLAYTEXT))
                .Str(L"playlist", Name(playlist.Get())).Num(L"index", IntProperty(item.Get(), AIMP_PLAYLISTITEM_PROPID_INDEX), 1).Done());
        }
        return Obj().Num(L"length", queue_->GetItemCount(), 1).Raw(L"queue", Join(items)).Done();
    }

    std::wstring SearchLibrary(const Args& args) {
        if (!library_ || library_->GetStorageCount() == 0) {
            throw ToolError(L"AIMP has no music library.");
        }
        const int offset = Int(args, L"offset", 0, 0, INT_MAX), limit = Int(args, L"limit", 50, 1, 500);
        const std::wstring only = Lower(Text(args, L"library"));
        std::vector<std::wstring> words;
        for (const auto& word : std::views::split(Lower(Text(args, L"query")), L' ')) {
            if (!word.empty()) {
                words.emplace_back(word.begin(), word.end());
            }
        }
        static constexpr std::pair<const wchar_t*, const wchar_t*> byField[] = {
            { L"title", L"Title" }, { L"artist", L"Artist" }, { L"album", L"Album" }, { L"genre", L"Genre" } };
        static constexpr const wchar_t* fields[] = { L"ID", L"FileName", L"Title", L"Artist", L"Album", L"Duration", L"Year" };
        // ponytail: ids pile up for the whole session; forget them all past a sane size
        if (libraryTracks_.size() > 100000) {
            libraryTracks_.clear();
        }
        std::vector<std::wstring> results, libraries, problems;
        int seen = 0, next = -1;
        for (int s = 0; s < library_->GetStorageCount() && next < 0; ++s) {
            ComPtr<IAIMPMLDataStorage2> storage;
            if (FAILED(library_->GetStorage(s, IID_IAIMPMLDataStorage2, &storage)) || !storage) {
                storage.Detach();
                continue;
            }
            const std::wstring caption = PropertyString(storage.Get(), AIMPML_DATASTORAGE_PROPID_CAPTION);
            libraries.push_back(Q(caption));
            const auto provider = As<IAIMPMLDataProvider>(storage.Get(), IID_IAIMPMLDataProvider);
            ComPtr<IAIMPMLDataFilter> filter;
            if ((!only.empty() && only != Lower(caption)) || !provider || FAILED(storage->CreateObject(IID_IAIMPMLDataFilter, reinterpret_cast<void**>(filter.GetAddressOf()))) || !filter) {
                filter.Detach();
                continue;
            }
            filter->SetValueAsInt32(AIMPML_FILTERGROUP_OPERATION, AIMPML_FILTERGROUP_OPERATION_AND);
            if (words.empty()) {
                filter->SetValueAsInt32(AIMPML_FILTER_LIMIT, offset + limit + 1 - seen);
            }
            // Field conditions work in every library; how libraries combine OR groups and search strings
            // varies, so the words of query are matched here, against the title, artist and album.
            const auto condition = [&](IAIMPMLDataFilterGroup* group, const wchar_t* name, const std::wstring& value) {
                const auto field = Create<IAIMPMLDataField>(core_.Get(), IID_IAIMPMLDataField);
                field->SetValueAsInt32(AIMPML_FIELD_PROPID_TYPE, AIMPML_FIELDTYPE_STRING);
                SetPropertyString(core_.Get(), field.Get(), AIMPML_FIELD_PROPID_NAME, name);
                VARIANT text{}, none{};
                text.vt = VT_BSTR;
                text.bstrVal = SysAllocStringLen(value.data(), static_cast<UINT>(value.size()));
                ComPtr<IAIMPMLDataFieldFilter> added;
                group->Add(field.Get(), text, none, AIMPML_FIELDFILTER_OPERATION_CONTAINS, &added);
                VariantClear(&text);
            };
            for (const auto& [arg, name] : byField) {
                if (const auto value = Text(args, arg); !value.empty()) {
                    condition(filter.Get(), name, value);
                }
            }
            const auto names = Create<IAIMPObjectList>(core_.Get(), IID_IAIMPObjectList);
            for (const auto* field : fields) {
                names->Add(MakeAimpString(core_.Get(), field).Get());
            }
            ComPtr<IUnknown> data;
            if (FAILED(provider->GetData(names.Get(), filter.Get(), &data)) || !data) {
                data.Detach();
                problems.push_back(Q(caption + L": search failed"));
                continue;
            }
            const auto rows = As<IAIMPMLDataProviderSelection>(data.Get(), IID_IAIMPMLDataProviderSelection);
            if (!rows) {
                continue; // a library answers "nothing found" with a message instead of rows
            }
            const auto value = [&](int column) {
                int length = 0;
                const wchar_t* text = rows->GetValueAsString(column, &length);
                return text && length > 0 ? std::wstring(text, length) : std::wstring();
            };
            do {
                const std::wstring id = value(0), file = value(1);
                const std::wstring text = Lower(value(2) + L" " + value(3) + L" " + value(4));
                if (file.empty() || !std::ranges::all_of(words, [&](const std::wstring& word) { return text.find(word) != std::wstring::npos; }) ||
                    seen++ < offset) {
                    continue;
                }
                if (static_cast<int>(results.size()) == limit) {
                    next = offset + limit;
                    break;
                }
                const std::wstring key = std::format(L"{}:{}", s, id.empty() ? file : id);
                LibraryTrack track{ file, value(2), value(3), value(4), rows->GetValueAsFloat(5) };
                results.push_back(Obj().Str(L"id", key).Str(L"title", track.title).Str(L"artist", track.artist).Str(L"album", track.album)
                    .Str(L"year", value(6)).Num(L"duration", track.duration, 1).Str(L"library", caption).Done());
                libraryTracks_[key] = std::move(track);
            } while (rows->NextRow());
        }
        auto result = Obj().Raw(L"tracks", Join(results));
        if (next >= 0) {
            result.Num(L"nextOffset", next, 1);
        }
        if (results.empty()) {
            result.Raw(L"libraries", Join(libraries)).Str(L"hint", L"Nothing found. Try fewer words, or only artist or only title.");
        }
        if (!problems.empty()) {
            result.Raw(L"problems", Join(problems));
        }
        return result.Done();
    }

    static std::vector<std::wstring> Folders(IAIMPPlaylistPreimageFolders* preimage) {
        std::vector<std::wstring> folders;
        for (int i = 0; i < preimage->ItemsGetCount(); ++i) {
            // The C++ SDK header says IAIMPString*, but AIMP writes an IAIMPString** (Delphi: out Path).
            ComPtr<IAIMPString> path;
            BOOL subfolders = FALSE;
            if (SUCCEEDED(preimage->ItemsGet(i, reinterpret_cast<IAIMPString*>(path.GetAddressOf()), &subfolders)) && path) {
                folders.push_back(FromAimpString(path.Get()));
            } else {
                path.Detach();
            }
        }
        return folders;
    }

    std::wstring AddFolder(const Args& args) {
        auto folders = Get<std::vector<std::wstring>>(args, L"folders").value_or(std::vector<std::wstring>{});
        if (folders.empty()) {
            throw ToolError(L"Give folders: absolute paths of folders.");
        }
        for (auto& folder : folders) {
            const DWORD attributes = GetFileAttributesW(folder.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
                throw ToolError(L"No folder at \"" + folder + L"\". Give an absolute path of an existing folder.");
            }
            if (!folder.ends_with(L'\\')) {
                folder += L'\\';
            }
        }
        std::wstring name = Text(args, L"playlist");
        if (name.empty()) {
            name = folders.front().substr(0, folders.front().size() - 1);
            name = name.substr(name.find_last_of(L"\\/:") + 1);
        }
        const auto aimpName = MakeAimpString(core_.Get(), name);
        ComPtr<IAIMPPlaylist> playlist;
        ComPtr<IAIMPPlaylistPreimageFolders> preimage;
        const bool existing = SUCCEEDED(playlists_->GetLoadedPlaylistByName(aimpName.Get(), &playlist)) && playlist;
        if (existing) {
            const auto properties = As<IAIMPPropertyList>(playlist.Get(), IID_IAIMPPropertyList);
            if (FAILED(properties->GetValueAsObject(AIMP_PLAYLIST_PROPID_PREIMAGE, IID_IAIMPPlaylistPreimageFolders,
                    reinterpret_cast<void**>(preimage.GetAddressOf()))) || !preimage) {
                preimage.Detach();
                throw ToolError(L"Playlist \"" + name + L"\" is an ordinary playlist; syncing it with folders would replace its tracks. Give another playlist name.");
            }
        } else {
            playlist.Detach();
            ComPtr<IAIMPExtensionPlaylistPreimageFactory> factory;
            ComPtr<IAIMPPlaylistPreimage> created;
            const auto manager = As<IAIMPServicePlaylistManager2>(playlists_.Get(), IID_IAIMPServicePlaylistManager2);
            if (!manager || FAILED(manager->GetPreimageFactoryByID(MakeAimpString(core_.Get(), AIMP_PREIMAGEFACTORY_FOLDERS_ID).Get(), &factory)) || !factory
                || FAILED(factory->CreatePreimage(&created)) || !created) {
                factory.Detach();
                created.Detach();
                throw ToolError(L"This AIMP cannot make folder-based playlists.");
            }
            preimage = As<IAIMPPlaylistPreimageFolders>(created.Get(), IID_IAIMPPlaylistPreimageFolders);
            Check(playlists_->CreatePlaylist(aimpName.Get(), FALSE, &playlist), L"AIMP could not create the playlist.");
        }
        const BOOL recursive = Get<bool>(args, L"recursive").value_or(true);
        auto known = Folders(preimage.Get());
        for (auto& folder : known) {
            folder = Lower(folder);
        }
        for (const auto& folder : folders) {
            if (std::ranges::find(known, Lower(folder)) == known.end()) {
                known.push_back(Lower(folder));
                preimage->ItemsAdd(MakeAimpString(core_.Get(), folder).Get(), recursive);
            }
        }
        preimage->SetValueAsInt32(AIMP_PLAYLISTPREIMAGE_PROPID_AUTOSYNC, 1);
        preimage->SetValueAsInt32(AIMP_PLAYLISTPREIMAGE_PROPID_AUTOSYNC_ON_STARTUP, 1);
        const auto properties = As<IAIMPPropertyList>(playlist.Get(), IID_IAIMPPropertyList);
        if (!existing) {
            Check(properties->SetValueAsObject(AIMP_PLAYLIST_PROPID_PREIMAGE, preimage.Get()), L"AIMP could not link the playlist to the folders.");
        }
        Check(playlist->ReloadFromPreimage(), L"AIMP could not load the folders.");
        preimage.Reset();
        properties->GetValueAsObject(AIMP_PLAYLIST_PROPID_PREIMAGE, IID_IAIMPPlaylistPreimageFolders, reinterpret_cast<void**>(preimage.GetAddressOf()));
        if (!preimage) {
            preimage.Detach();
            throw ToolError(L"AIMP dropped the folder link of the playlist.");
        }
        std::vector<std::wstring> watched;
        for (const auto& folder : Folders(preimage.Get())) {
            watched.push_back(Q(folder));
        }
        return Obj().Raw(L"playlist", PlaylistObj(playlist.Get()).Done()).Raw(L"folders", Join(watched))
            .Str(L"note", L"AIMP loads the files in the background; get_playlist lists them in a few seconds.").Done();
    }

    std::wstring Audio(const Args& args) {
        if (const auto on = Get<bool>(args, L"equalizer")) {
            SetProperty<BOOL>(AIMP_MSG_PROPERTY_EQUALIZER, *on);
        }
        if (equalizer_) {
            if (const auto name = Get<std::wstring>(args, L"preset")) {
                ComPtr<IAIMPEqualizerPreset> preset;
                if (!presets_ || FAILED(presets_->FindByName(MakeAimpString(core_.Get(), *name).Get(), IID_IAIMPEqualizerPreset,
                                     reinterpret_cast<void**>(preset.GetAddressOf()))) || !preset) {
                    preset.Detach();
                    throw ToolError(L"No equalizer preset is named \"" + *name + L"\". Call audio without arguments for the names.");
                }
                Check(equalizer_->SetPreset(preset.Get()), L"AIMP could not apply the preset.");
            }
            if (const auto preamp = Get<double>(args, L"preamp")) {
                equalizer_->SetPreamp(std::clamp(*preamp, -15.0, 15.0));
            }
            const auto bands = Get<std::vector<double>>(args, L"bands").value_or(std::vector<double>{});
            for (int i = 0; i < static_cast<int>(bands.size()) && i < equalizer_->GetBandCount(); ++i) {
                equalizer_->SetBandGain(i, std::clamp(bands[i], -15.0, 15.0));
            }
        }
        const bool reset = Get<bool>(args, L"reset_effects").value_or(false);
        for (const auto& effect : kEffects) {
            if (const auto value = Get<double>(args, effect.name)) {
                SetProperty<float>(effect.message, std::clamp(static_cast<float>(*value), effect.low, effect.high));
            } else if (reset) {
                SetProperty<float>(effect.message, effect.neutral);
            }
        }

        Obj equalizer;
        equalizer.Bool(L"enabled", GetProperty<BOOL>(AIMP_MSG_PROPERTY_EQUALIZER));
        if (equalizer_) {
            ComPtr<IAIMPEqualizerPreset> current;
            ComPtr<IAIMPString> name;
            if (SUCCEEDED(equalizer_->GetPreset(IID_IAIMPEqualizerPreset, reinterpret_cast<void**>(current.GetAddressOf()))) && current &&
                SUCCEEDED(current->GetName(&name))) {
                // Applying a preset copies it into AIMP's own "Player.CustomEqPreset": not a name to show.
                if (const std::wstring text = FromAimpString(name.Get()); !text.starts_with(L"Player.")) {
                    equalizer.Str(L"preset", text);
                }
            } else {
                current.Detach(), name.Detach();
            }
            double preamp = 0;
            equalizer_->GetPreamp(&preamp);
            std::vector<std::wstring> bands;
            for (int i = 0; i < equalizer_->GetBandCount(); ++i) {
                double hz = 0, gain = 0;
                equalizer_->GetBandFrequency(i, &hz);
                equalizer_->GetBandGain(i, &gain);
                bands.push_back(Obj().Num(L"hz", hz, 1).Num(L"gain", gain).Done());
            }
            equalizer.Num(L"preamp", preamp).Raw(L"bands", Join(bands));
        }
        std::vector<std::wstring> names;
        for (int i = 0; presets_ && i < presets_->GetPresetCount(); ++i) {
            ComPtr<IAIMPEqualizerPreset> preset;
            ComPtr<IAIMPString> name;
            if (SUCCEEDED(presets_->GetPreset(i, IID_IAIMPEqualizerPreset, reinterpret_cast<void**>(preset.GetAddressOf()))) && preset &&
                SUCCEEDED(preset->GetName(&name))) {
                names.push_back(Q(FromAimpString(name.Get())));
            } else {
                preset.Detach(), name.Detach();
            }
        }
        Obj effects;
        for (const auto& effect : kEffects) {
            effects.Num(effect.name, GetProperty<float>(effect.message), 0.01);
        }
        return Obj().Raw(L"equalizer", equalizer.Done()).Raw(L"presets", Join(names)).Raw(L"effects", effects.Done()).Done();
    }

    std::wstring PlaybackSettings(const Args& args) {
        const auto properties = As<IAIMPPropertyList>(player_.Get(), IID_IAIMPPropertyList);
        if (!properties) {
            throw ToolError(L"This AIMP does not expose playback settings.");
        }
        for (const auto& [name, id, isTime] : kSwitching) {
            if (const auto flag = Get<bool>(args, name)) {
                properties->SetValueAsInt32(id, *flag);
            } else if (const auto ms = Get<double>(args, name)) {
                properties->SetValueAsInt32(id, static_cast<int>(std::clamp(*ms, 0.0, 20000.0)));
            }
        }
        if (const auto mixing = Get<bool>(args, L"cross_mixing")) {
            SetProperty<BOOL>(AIMP_MSG_PROPERTY_CROSSMIXING, *mixing);
        }
        Obj result;
        for (const auto& [name, id, isTime] : kSwitching) {
            const int value = IntProperty(properties.Get(), id);
            if (isTime) {
                result.Num(name, value, 1);
            } else {
                result.Bool(name, value != 0);
            }
        }
        return result.Bool(L"cross_mixing", GetProperty<BOOL>(AIMP_MSG_PROPERTY_CROSSMIXING))
            .Str(L"output", PropertyString(properties.Get(), AIMP_PLAYER_PROPID_OUTPUT)).Done();
    }

public:
    void FireSleepTimer() {
        const int command = sleepAction_ == L"pause" ? AIMP_MSG_CMD_PAUSE : sleepAction_ == L"quit" ? AIMP_MSG_CMD_QUIT : AIMP_MSG_CMD_STOP;
        CancelSleepTimer();
        dispatcher_->Send(command, 0, nullptr);
    }

private:
    // The sleep timer is a plain thread timer on AIMP's main thread: AIMP's message loop calls us back there.
    static void CALLBACK OnSleepTimer(HWND, UINT, UINT_PTR, DWORD);

    void CancelSleepTimer() {
        if (sleepTimer_) {
            KillTimer(nullptr, sleepTimer_);
            sleepTimer_ = 0;
        }
    }

    std::wstring SleepTimer(const Args& args) {
        const double minutes = std::clamp(Get<double>(args, L"minutes").value_or(0), 0.0, 1440.0);
        const std::wstring action = Get<std::wstring>(args, L"action").value_or(L"stop");
        if (action != L"stop" && action != L"pause" && action != L"quit") {
            throw ToolError(L"action must be stop, pause or quit.");
        }
        CancelSleepTimer();
        if (minutes <= 0) {
            return Obj().Bool(L"cancelled", true).Done();
        }
        sleepTimer_ = SetTimer(nullptr, 0, static_cast<UINT>(minutes * 60000), &OnSleepTimer);
        if (!sleepTimer_) {
            throw ToolError(L"Windows refused to start a timer.");
        }
        sleepAction_ = action;
        sleepDeadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<long long>(minutes * 60000));
        return Obj().Str(L"action", action).Num(L"minutesLeft", minutes).Done();
    }

    // AIMP.ini as saved on disk (UTF-16), filtered by section or key name.
    std::wstring GetSettings(const Args& args) {
        const std::wstring query = Lower(Text(args, L"query"));
        if (query.empty()) {
            throw ToolError(L"Give query: part of a section or key name, e.g. SoundOut, Volume or Skin.");
        }
        const int limit = Int(args, L"limit", 100, 1, 300);
        ComPtr<IAIMPString> folder;
        if (FAILED(core_->GetPath(AIMP_CORE_PATH_PROFILE, &folder)) || !folder) {
            folder.Detach();
            throw ToolError(L"AIMP did not say where its profile is.");
        }
        std::ifstream file(FromAimpString(folder.Get()) + L"AIMP.ini", std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (bytes.empty()) {
            throw ToolError(L"AIMP.ini was not found in the profile folder.");
        }
        const bool utf16 = bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE;
        const std::wstring text = utf16 ? std::wstring(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / 2) : Wide(bytes);
        static const std::wregex secret(LR"(pass|token|secret|salt|cookie|auth|user|login|e-?mail|api.?key)", std::regex::icase);
        Obj found;
        int count = 0;
        bool more = false;
        std::wstring section;
        for (size_t at = 0; at < text.size();) {
            const size_t end = text.find(L'\n', at);
            std::wstring line = text.substr(at, end == std::wstring::npos ? std::wstring::npos : end - at);
            at = end == std::wstring::npos ? text.size() : end + 1;
            if (!line.empty() && line.back() == L'\r') {
                line.pop_back();
            }
            if (line.starts_with(L'[')) {
                section = line.substr(1, line.find(L']') - 1);
                continue;
            }
            const size_t equals = line.find(L'=');
            if (equals == std::wstring::npos) {
                continue;
            }
            const std::wstring key = section + L"\\" + line.substr(0, equals);
            if (!Contains(key, query)) {
                continue;
            }
            if (count++ == limit) {
                more = true;
                break;
            }
            std::wstring value = std::regex_search(key, secret) ? L"***" : HideSecrets(line.substr(equals + 1));
            if (value.size() > 200) {
                value = std::format(L"({} characters of binary data)", value.size());
            }
            found.Raw(key, Q(value));
        }
        auto result = Obj().Raw(L"settings", found.Done());
        if (more) {
            result.Str(L"note", L"More keys match: narrow the query or raise limit.");
        }
        return result.Done();
    }

    ComPtr<IAIMPCore> core_;
    ComPtr<IAIMPServicePlayer> player_;
    ComPtr<IAIMPServicePlaylistManager> playlists_;
    ComPtr<IAIMPServiceMessageDispatcher> dispatcher_;
    ComPtr<IAIMPServiceThreads> threads_;
    ComPtr<IAIMPPlaylistQueue> queue_;
    ComPtr<IAIMPServicePlayerEqualizer> equalizer_;
    ComPtr<IAIMPServicePlayerEqualizerPresets> presets_;
    ComPtr<IAIMPServiceMusicLibrary> library_;
    std::wstring aimpVersion_;
    bool aimp6_ = false;
    std::map<std::wstring, LibraryTrack> libraryTracks_; // main thread only, like the sleep timer below
    UINT_PTR sleepTimer_ = 0;
    std::wstring sleepAction_;
    std::chrono::steady_clock::time_point sleepDeadline_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::atomic<bool> stopping_{ false };
    SOCKET listener_ = INVALID_SOCKET;
    std::atomic<SOCKET> client_{ INVALID_SOCKET };
    std::thread server_;
};

void CALLBACK AimpMcpPlugin::OnSleepTimer(HWND, UINT, UINT_PTR, DWORD) {
    if (g_plugin) {
        g_plugin->FireSleepTimer();
    }
}

} // namespace

#if defined(_M_IX86)
#pragma comment(linker, "/EXPORT:AIMPPluginGetHeader=_AIMPPluginGetHeader@4")
extern "C"
#else
extern "C" __declspec(dllexport)
#endif
HRESULT WINAPI AIMPPluginGetHeader(IAIMPPlugin** header) {
    if (!header) {
        return E_POINTER;
    }
    *header = new (std::nothrow) AimpMcpPlugin();
    return *header ? S_OK : E_OUTOFMEMORY;
}
