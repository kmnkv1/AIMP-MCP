// The tools an agent calls. Everything here runs on AIMP's main thread, except CheckFiles.
#pragma once

#include <chrono>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "Aimp.h"
#include "Text.h"
#include "apiFileManager.h"
#include "apiMessages.h"
#include "apiMusicLibrary.h"
#include "apiPlayer.h"
#include "apiPlaylists.h"
#include "apiPlugin.h"

// ---- Arguments ------------------------------------------------------------------------------------

using Arg = std::variant<std::monostate, bool, double, std::wstring, std::vector<std::wstring>, std::vector<double>>;
using Args = std::map<std::wstring, Arg>;

template <typename T>
std::optional<T> Get(const Args& args, const wchar_t* name) {
    const auto it = args.find(name);
    if (it != args.end() && std::holds_alternative<T>(it->second)) {
        return std::get<T>(it->second);
    }
    return std::nullopt;
}

inline std::wstring Text(const Args& args, const wchar_t* name) { return Get<std::wstring>(args, name).value_or(L""); }

inline int Int(const Args& args, const wchar_t* name, int fallback, int low, int high) {
    return static_cast<int>(std::clamp(Get<double>(args, name).value_or(fallback), double(low), double(high)));
}

inline std::vector<int> Indexes(const Args& args) {
    std::vector<int> out;
    for (const double value : Get<std::vector<double>>(args, L"indexes").value_or(std::vector<double>{})) {
        out.push_back(static_cast<int>(value));
    }
    return out;
}

struct ToolError : std::runtime_error {
    explicit ToolError(const std::wstring& message) : std::runtime_error(Utf8(message)) {}
};

// ---- AIMP glue ------------------------------------------------------------------------------------

inline void Check(HRESULT result, const std::wstring& message) {
    if (FAILED(result)) {
        throw ToolError(message);
    }
}

inline double FloatProperty(IAIMPPropertyList* list, int id) {
    double value = 0;
    return list && SUCCEEDED(list->GetValueAsFloat(id, &value)) ? value : 0;
}

inline int IntProperty(IAIMPPropertyList* list, int id) {
    int value = 0;
    return list && SUCCEEDED(list->GetValueAsInt32(id, &value)) ? value : 0;
}

inline ComPtr<IAIMPFileInfo> ItemInfo(IAIMPPlaylistItem* item) {
    ComPtr<IAIMPFileInfo> info;
    if (FAILED(item->GetValueAsObject(AIMP_PLAYLISTITEM_PROPID_FILEINFO, IID_IAIMPFileInfo, &info))) {
        info.Detach();
    }
    return info;
}

inline std::wstring Id(IAIMPPlaylist* playlist) {
    return playlist ? PropertyString(As<IAIMPPropertyList>(playlist, IID_IAIMPPropertyList).Get(), AIMP_PLAYLIST_PROPID_ID) : L"";
}

inline std::wstring Name(IAIMPPlaylist* playlist) {
    return playlist ? PropertyString(As<IAIMPPropertyList>(playlist, IID_IAIMPPropertyList).Get(), AIMP_PLAYLIST_PROPID_NAME) : L"";
}

inline Obj PlaylistObj(IAIMPPlaylist* playlist) {
    Obj result;
    result.Str(L"id", Id(playlist)).Str(L"name", Name(playlist)).Num(L"trackCount", playlist->GetItemCount(), 1);
    return result;
}

// Tags of a file: the short form for lists and status, or everything AIMP knows.
std::wstring TrackJson(IAIMPFileInfo* info, bool detailed);

// A track of a library. Its file name stays here: for Subsonic it is a URL with credentials.
struct LibraryTrack {
    std::wstring key, library, file, title, artist, album, year, genre, albumArtist;
    double duration = 0, rating = 0, plays = 0, played = 0, added = 0; // played and added: days, as in Delphi's TDateTime
};

class Tools {
public:
    bool Connect(IAIMPCore* core);
    void Disconnect();

    std::wstring Run(const std::wstring& name, const Args& args);
    std::wstring Status();
    // What a transport command changes: the state and the playing track, or the position when it starts again.
    std::pair<std::wstring, double> Signature();
    // Checks that the files and folders in the arguments exist, writes folders the way AIMP does (D:\Music\) and names
    // the playlist after the first one. Not on AIMP's thread: a network drive may take its time.
    static void CheckFiles(const std::wstring& tool, Args& args);
    void FireSleepTimer();

private:
    // Player.cpp: playback, sound, sleep timer, settings
    std::wstring Control(const Args& args);
    std::wstring Repeat();
    void SetRepeat(const std::wstring& mode);
    std::wstring PlayerSet(const Args& args);
    std::wstring TrackInfo(const Args& args);
    std::wstring Play(const Args& args);
    std::wstring Audio(const Args& args);
    std::wstring PlaybackSettings(const Args& args);
    std::wstring SleepTimer(const Args& args);
    std::wstring GetSettings(const Args& args);
    void CancelSleepTimer();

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

    // Library.cpp: playlists, the queue and the music library
    ComPtr<IAIMPPlaylist> ActivePlaylist();
    ComPtr<IAIMPPlaylist> PlayingPlaylist();
    ComPtr<IAIMPPlaylist> FindPlaylist(const Args& args);
    ComPtr<IAIMPPlaylist> TargetPlaylist(const Args& args);
    static ComPtr<IAIMPPlaylistItem> Item(IAIMPPlaylist* playlist, int index);
    std::wstring ListPlaylists();
    std::wstring GetPlaylist(const Args& args);
    std::wstring AddTracks(const Args& args, std::wstring then);
    std::wstring RemoveTracks(const Args& args);
    std::wstring ManagePlaylist(const Args& args);
    ComPtr<IAIMPPlaylistItem> Queued(int position);
    std::wstring Queue(const Args& args);
    std::wstring AddFolder(const Args& args);

    using LibraryRows = ComPtr<IAIMPMLDataProviderSelection>;
    LibraryRows Rows(IAIMPMLDataStorage2* storage, const std::vector<const wchar_t*>& fields, int limit = 0);
    std::vector<bool> KnownFields(IAIMPMLDataStorage2* storage);
    std::vector<LibraryTrack> LibraryTracks(const Args& args, const std::vector<std::wstring>& words, std::vector<std::wstring>& notes);
    std::wstring SearchLibrary(const Args& args);
    std::wstring BrowseLibrary(const Args& args);

    ComPtr<IAIMPCore> core_;
    ComPtr<IAIMPServicePlayer> player_;
    ComPtr<IAIMPServicePlaylistManager> playlists_;
    ComPtr<IAIMPServiceMessageDispatcher> dispatcher_;
    ComPtr<IAIMPPlaylistQueue> queue_;
    ComPtr<IAIMPServicePlayerEqualizer> equalizer_;
    ComPtr<IAIMPServicePlayerEqualizerPresets> presets_;
    ComPtr<IAIMPServiceMusicLibrary> library_;
    std::wstring aimpVersion_;
    bool aimp6_ = false;
    std::map<std::wstring, LibraryTrack> libraryTracks_; // what search_library has returned, by id
    std::map<std::wstring, std::vector<bool>> libraryFields_; // by library id, see KnownFields
    UINT_PTR sleepTimer_ = 0;
    std::wstring sleepAction_;
    std::chrono::steady_clock::time_point sleepDeadline_;
};
