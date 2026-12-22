// Playlists, the playback queue and the music library.
#include "Tools.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <random>

namespace {

constexpr const wchar_t* kOwnPlaylist = L"AIMP MCP"; // where play and add_tracks put tracks unless told otherwise

// The library fields search_library and browse_library read, next to the ID and the file name every library has.
enum LibraryField { kTitle, kArtist, kAlbum, kDuration, kYear, kGenre, kAlbumArtist, kRating, kPlays, kPlayed, kAdded };
constexpr const wchar_t* kLibraryFields[] = { L"Title", L"Artist", L"Album", L"Duration", L"Year", L"Genre", L"AlbumArtist", L"UserMark",
    L"PlaybackCount", L"LastPlayback", L"Added" };

std::wstring Cell(const ComPtr<IAIMPMLDataProviderSelection>& rows, int column) {
    int length = 0;
    const wchar_t* text = column >= 0 ? rows->GetValueAsString(column, &length) : nullptr;
    return text && length > 0 ? std::wstring(text, length) : std::wstring();
}

// One page of a list, with the total and where the next page starts.
Obj Page(const Args& args, std::wstring_view name, size_t total, const std::vector<std::wstring>& notes, const std::function<std::wstring(size_t)>& item) {
    const size_t offset = Int(args, L"offset", 0, 0, INT_MAX), end = offset + Int(args, L"limit", 50, 1, 500);
    std::vector<std::wstring> items;
    for (size_t i = offset; i < std::min(end, total); ++i) {
        items.push_back(item(i));
    }
    Obj page;
    page.Num(L"total", static_cast<double>(total), 1).Raw(name, Join(items));
    if (end < total && Text(args, L"sort") != L"random") { // the next page would be shuffled anew
        page.Num(L"nextOffset", static_cast<double>(end), 1);
    }
    if (!notes.empty()) {
        page.Raw(L"notes", Join(notes));
    }
    return page;
}

std::vector<std::wstring> Folders(IAIMPPlaylistPreimageFolders* preimage) {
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

} // namespace

// ---- Playlists ------------------------------------------------------------------------------------

ComPtr<IAIMPPlaylist> Tools::ActivePlaylist() {
    ComPtr<IAIMPPlaylist> playlist;
    if (FAILED(playlists_->GetActivePlaylist(&playlist))) {
        playlist.Detach();
    }
    return playlist;
}

ComPtr<IAIMPPlaylist> Tools::PlayingPlaylist() {
    ComPtr<IAIMPPlaylist> playlist;
    if (FAILED(playlists_->GetPlayingPlaylist(&playlist))) {
        playlist.Detach();
    }
    return playlist;
}

// The playlist named by the "playlist" argument (id first, then name), or the active one.
ComPtr<IAIMPPlaylist> Tools::FindPlaylist(const Args& args) {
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
ComPtr<IAIMPPlaylist> Tools::TargetPlaylist(const Args& args) {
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

ComPtr<IAIMPPlaylistItem> Tools::Item(IAIMPPlaylist* playlist, int index) {
    ComPtr<IAIMPPlaylistItem> item;
    if (index < 0 || FAILED(playlist->GetItem(index, IID_IAIMPPlaylistItem, &item)) || !item) {
        item.Detach();
        throw ToolError(std::format(L"Playlist \"{}\" has no track {}; it has {} (indexes 0-{}).", Name(playlist), index,
            playlist->GetItemCount(), playlist->GetItemCount() - 1));
    }
    return item;
}

std::wstring Tools::ListPlaylists() {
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

std::wstring Tools::GetPlaylist(const Args& args) {
    const auto playlist = FindPlaylist(args);
    const int offset = Int(args, L"offset", 0, 0, INT_MAX), limit = Int(args, L"limit", 50, 1, 500);
    const auto words = Split(Fold(Text(args, L"query")), L' ');
    std::vector<std::wstring> tracks;
    int matched = 0, next = -1;
    for (int i = 0; i < playlist->GetItemCount(); ++i) {
        ComPtr<IAIMPPlaylistItem> item;
        if (FAILED(playlist->GetItem(i, IID_IAIMPPlaylistItem, &item)) || !item) {
            item.Detach();
            continue;
        }
        const auto info = ItemInfo(item.Get());
        if (!words.empty() && !HasWords(PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_DISPLAYTEXT) + L" " + PropertyString(info.Get(), AIMP_FILEINFO_PROPID_TITLE) + L" " +
                PropertyString(info.Get(), AIMP_FILEINFO_PROPID_ARTIST) + L" " + PropertyString(info.Get(), AIMP_FILEINFO_PROPID_ALBUM), words)) {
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
                                        : Obj().Str(L"title", HideSecrets(PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_DISPLAYTEXT))).Done();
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

std::wstring Tools::AddTracks(const Args& args, std::wstring then) {
    if (then.empty()) {
        then = L"nothing";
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

std::wstring Tools::RemoveTracks(const Args& args) {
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

std::wstring Tools::ManagePlaylist(const Args& args) {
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
    } else { // delete
        const std::wstring result = Obj().Str(L"deleted", Name(playlist.Get())).Done();
        Check(playlist->Close(AIMP_PLAYLIST_CLOSE_FLAGS_FORCE_REMOVE), L"AIMP could not delete the playlist.");
        return result;
    }
    return PlaylistObj(playlist.Get()).Done();
}

ComPtr<IAIMPPlaylistItem> Tools::Queued(int position) {
    ComPtr<IAIMPPlaylistItem> item;
    if (position < 0 || FAILED(queue_->GetItem(position, IID_IAIMPPlaylistItem, &item)) || !item) {
        item.Detach();
        throw ToolError(std::format(L"The queue has no position {}; it holds {}.", position, queue_->GetItemCount()));
    }
    return item;
}

std::wstring Tools::Queue(const Args& args) {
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
    }
    std::vector<std::wstring> items;
    for (int i = 0; i < queue_->GetItemCount() && i < 200; ++i) {
        const auto item = Queued(i);
        ComPtr<IAIMPPlaylist> playlist;
        if (FAILED(item->GetValueAsObject(AIMP_PLAYLISTITEM_PROPID_PLAYLIST, IID_IAIMPPlaylist, &playlist))) {
            playlist.Detach();
        }
        items.push_back(Obj().Num(L"position", i, 1).Str(L"title", HideSecrets(PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_DISPLAYTEXT)))
            .Str(L"playlist", Name(playlist.Get())).Num(L"index", IntProperty(item.Get(), AIMP_PLAYLISTITEM_PROPID_INDEX), 1).Done());
    }
    return Obj().Num(L"length", queue_->GetItemCount(), 1).Raw(L"queue", Join(items)).Done();
}

void Tools::CheckFiles(const std::wstring& tool, Args& args) {
    if (const std::wstring file = Text(args, L"file"); tool == L"play" && std::filesystem::path(file).is_absolute()) {
        // Up to a second colon: a track inside a file is written as path:index.
        if (GetFileAttributesW(file.substr(0, file.find(L':', 2)).c_str()) == INVALID_FILE_ATTRIBUTES) {
            throw ToolError(L"No file at \"" + file + L"\".");
        }
    }
    if (tool != L"add_folder") {
        return;
    }
    auto folders = Get<std::vector<std::wstring>>(args, L"folders").value_or(std::vector<std::wstring>{});
    if (folders.empty()) {
        throw ToolError(L"Give folders: absolute paths of folders.");
    }
    for (auto& folder : folders) {
        const std::filesystem::path path = std::filesystem::path(folder).lexically_normal();
        const DWORD attributes = path.is_absolute() ? GetFileAttributesW(path.c_str()) : INVALID_FILE_ATTRIBUTES;
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            throw ToolError(L"No folder at \"" + folder + L"\". Give an absolute path of an existing folder.");
        }
        folder = path.wstring();
        folder.erase(folder.find_last_not_of(L'\\') + 1);
    }
    if (Text(args, L"playlist").empty()) {
        const std::wstring name = folders.front().substr(folders.front().find_last_of(L"\\:") + 1);
        args[L"playlist"] = name.empty() ? folders.front().substr(0, 1) : name; // D:\ -> D
    }
    for (auto& folder : folders) {
        folder += L'\\';
    }
    args[L"folders"] = folders;
}

std::wstring Tools::AddFolder(const Args& args) {
    const auto folders = Get<std::vector<std::wstring>>(args, L"folders").value();
    const std::wstring name = Text(args, L"playlist");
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
    for (const auto& folder : folders) {
        if (std::ranges::none_of(known, [&](const std::wstring& other) { return CompareStringOrdinal(folder.c_str(), -1, other.c_str(), -1, TRUE) == CSTR_EQUAL; })) {
            known.push_back(folder);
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

// ---- Music library --------------------------------------------------------------------------------

// All rows of a library (or the first few), unfiltered: libraries differ in how they compare text and combine conditions.
Tools::LibraryRows Tools::Rows(IAIMPMLDataStorage2* storage, const std::vector<const wchar_t*>& fields, int limit) {
    const auto provider = As<IAIMPMLDataProvider>(storage, IID_IAIMPMLDataProvider);
    ComPtr<IAIMPMLDataFilter> filter;
    if (!provider || FAILED(storage->CreateObject(IID_IAIMPMLDataFilter, reinterpret_cast<void**>(filter.GetAddressOf()))) || !filter) {
        filter.Detach();
        return {};
    }
    if (limit) {
        filter->SetValueAsInt32(AIMPML_FILTER_LIMIT, limit);
    }
    const auto names = Create<IAIMPObjectList>(core_.Get(), IID_IAIMPObjectList);
    for (const auto* field : fields) {
        names->Add(MakeAimpString(core_.Get(), field).Get());
    }
    ComPtr<IUnknown> data;
    if (FAILED(provider->GetData(names.Get(), filter.Get(), &data)) || !data) {
        data.Detach();
        throw ToolError(L"AIMP could not read the library.");
    }
    return As<IAIMPMLDataProviderSelection>(data.Get(), IID_IAIMPMLDataProviderSelection); // an empty library answers with a message instead
}

// Which of kLibraryFields a library has. AIMP leaves out the ones it does not know (bookmarks have only a path
// and a duration), and the columns after them move up: asked for between ID and FileName, such a field shows the path.
std::vector<bool> Tools::KnownFields(IAIMPMLDataStorage2* storage) {
    auto& known = libraryFields_[PropertyString(storage, AIMPML_DATASTORAGE_PROPID_ID)];
    const auto first = known.empty() ? Rows(storage, { L"ID", L"FileName" }, 1) : LibraryRows();
    if (first) {
        std::vector<bool> fields;
        for (const auto* field : kLibraryFields) {
            const auto rows = Rows(storage, { L"ID", field, L"FileName" }, 1);
            if (!rows || Cell(rows, 0) != Cell(first, 0)) {
                throw ToolError(L"The library changed meanwhile.");
            }
            fields.push_back(Cell(rows, 1) != Cell(first, 1));
        }
        known = fields; // only a complete answer is remembered
    }
    return known;
}

// The tracks of every library, or of the one named, that pass the filters search_library and browse_library share.
std::vector<LibraryTrack> Tools::LibraryTracks(const Args& args, const std::vector<std::wstring>& words, std::vector<std::wstring>& notes) {
    const std::wstring only = Fold(Text(args, L"library")), title = Fold(Text(args, L"title")), artist = Fold(Text(args, L"artist")),
        album = Fold(Text(args, L"album")), genre = Fold(Text(args, L"genre"));
    const auto yearFrom = Get<double>(args, L"year_from"), yearTo = Get<double>(args, L"year_to"), minRating = Get<double>(args, L"min_rating"),
        notPlayed = Get<double>(args, L"not_played_days"), addedWithin = Get<double>(args, L"added_days");
    SYSTEMTIME local{};
    double now = 0;
    GetLocalTime(&local);
    SystemTimeToVariantTime(&local, &now);
    std::vector<LibraryTrack> tracks;
    std::vector<std::wstring> names;
    bool found = false;
    for (int s = 0; library_ && s < library_->GetStorageCount(); ++s) {
        ComPtr<IAIMPMLDataStorage2> storage;
        if (FAILED(library_->GetStorage(s, IID_IAIMPMLDataStorage2, &storage)) || !storage) {
            storage.Detach();
            continue;
        }
        const std::wstring caption = PropertyString(storage.Get(), AIMPML_DATASTORAGE_PROPID_CAPTION);
        names.push_back(Q(caption));
        if (!only.empty() && only != Fold(caption)) {
            continue;
        }
        found = true;
        std::vector<const wchar_t*> fields = { L"ID", L"FileName" };
        int columns[std::size(kLibraryFields)];
        LibraryRows rows;
        try {
            const auto known = KnownFields(storage.Get());
            if (known.empty() || !known[0]) {
                continue; // empty, or a library without titles
            }
            for (size_t i = 0; i < std::size(columns); ++i) {
                columns[i] = known[i] ? static_cast<int>(fields.size()) : -1;
                if (known[i]) {
                    fields.push_back(kLibraryFields[i]);
                }
            }
            rows = Rows(storage.Get(), fields);
        } catch (const ToolError&) {
            notes.push_back(Q(caption + L" could not be read, so its tracks are missing here"));
        }
        if (!rows) {
            continue;
        }
        const auto text = [&](LibraryField field) { return Cell(rows, columns[field]); };
        const auto number = [&](LibraryField field) { return columns[field] < 0 ? 0 : rows->GetValueAsFloat(columns[field]); };
        bool anyPlayed = false;
        do {
            LibraryTrack track{ .library = caption, .file = Cell(rows, 1), .title = text(kTitle), .artist = text(kArtist), .album = text(kAlbum), .year = text(kYear).substr(0, 4),
                .genre = text(kGenre), .albumArtist = text(kAlbumArtist), .duration = number(kDuration), .rating = number(kRating), .plays = number(kPlays),
                .played = number(kPlayed), .added = number(kAdded) };
            anyPlayed |= track.played > 0;
            const int year = _wtoi(track.year.c_str());
            const auto has = [](const std::wstring& value, const std::wstring& part) { return part.empty() || Fold(value).find(part) != std::wstring::npos; };
            if (track.file.empty() || (yearFrom && year < *yearFrom) || (yearTo && (!year || year > *yearTo)) || (minRating && track.rating < *minRating) ||
                (notPlayed && track.played > now - *notPlayed) || (addedWithin && track.added < now - *addedWithin) || !has(track.title, title) ||
                !(has(track.artist, artist) || has(track.albumArtist, artist)) || !has(track.album, album) || !has(track.genre, genre) ||
                !HasWords(track.title + L" " + track.artist + L" " + track.album, words)) {
                continue;
            }
            const std::wstring id = Cell(rows, 0);
            track.key = std::format(L"{}:{}", s, id.empty() ? HideSecrets(track.file) : id);
            tracks.push_back(std::move(track));
        } while (rows->NextRow());
        if (notPlayed && !anyPlayed) {
            notes.push_back(Q(caption + L" has no play dates: all its tracks count as never played"));
        }
    }
    if (names.empty()) {
        throw ToolError(L"AIMP has no music library.");
    }
    if (!found) {
        throw ToolError(L"No library is named \"" + Text(args, L"library") + L"\". Libraries: " + Join(names));
    }
    return tracks;
}

std::wstring Tools::SearchLibrary(const Args& args) {
    std::vector<std::wstring> notes;
    auto tracks = LibraryTracks(args, Split(Fold(Text(args, L"query")), L' '), notes);
    const std::wstring sort = Text(args, L"sort");
    if (sort == L"random") {
        std::ranges::shuffle(tracks, std::mt19937(std::random_device{}()));
    } else if (!sort.empty()) {
        std::ranges::stable_sort(tracks, std::greater{}, [&](const LibraryTrack& track) {
            return sort == L"rating" ? track.rating : sort == L"play_count" ? track.plays : sort == L"last_played" ? track.played
                : sort == L"added" ? track.added : _wtof(track.year.c_str());
        });
    }
    // ponytail: ids pile up for the whole session; forget them all past a sane size
    if (libraryTracks_.size() > 100000) {
        libraryTracks_.clear();
    }
    auto result = Page(args, L"tracks", tracks.size(), notes, [&](size_t i) {
        const LibraryTrack& track = tracks[i];
        libraryTracks_[track.key] = track;
        Obj item;
        item.Str(L"id", track.key).Str(L"title", track.title).Str(L"artist", track.artist).Str(L"album", track.album).Str(L"year", track.year)
            .Num(L"duration", track.duration, 1);
        if (track.rating > 0) {
            item.Num(L"rating", track.rating);
        }
        if (track.plays > 0) {
            item.Num(L"playCount", track.plays, 1);
        }
        return item.Str(L"library", track.library).Done();
    });
    return (tracks.empty() ? result.Str(L"hint", L"Nothing found. Try fewer words or filters; browse_library shows the names there are.") : result).Done();
}

std::wstring Tools::BrowseLibrary(const Args& args) {
    struct Group {
        std::wstring name, artist, year;
        int tracks = 0;
    };
    std::vector<std::wstring> notes;
    const auto words = Split(Fold(Text(args, L"query")), L' ');
    const std::wstring by = Text(args, L"by");
    std::map<std::wstring, Group> groups;
    for (const auto& track : LibraryTracks(args, {}, notes)) {
        const auto count = [&](const std::wstring& name, const std::wstring& artist, const std::wstring& year) {
            if (!name.empty() && HasWords(name, words)) {
                auto& group = groups.try_emplace(Fold(name + L"\n" + artist), name, artist, year).first->second;
                ++group.tracks;
            }
        };
        if (by == L"album") {
            count(track.album, track.albumArtist.empty() ? track.artist : track.albumArtist, track.year);
        } else if (by == L"year") {
            count(track.year, L"", L"");
        } else {
            for (const auto& name : Split(by == L"genre" ? track.genre : track.artist, L';')) { // AIMP joins several values with ;
                count(name, L"", L"");
            }
        }
    }
    std::vector<Group> sorted;
    for (auto& [key, group] : groups) {
        sorted.push_back(std::move(group));
    }
    if (Text(args, L"sort") != L"name") {
        std::ranges::stable_sort(sorted, std::greater{}, &Group::tracks);
    }
    return Page(args, by + L"s", sorted.size(), notes, [&](size_t i) {
        return Obj().Str(L"name", sorted[i].name).Str(L"artist", sorted[i].artist).Str(L"year", sorted[i].year).Num(L"tracks", sorted[i].tracks, 1).Done();
    }).Done();
}
