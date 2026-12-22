// Playback, sound, the sleep timer and settings; the table of all tools.
#include "Tools.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <tuple>

namespace {

Tools* g_tools = nullptr; // for the sleep timer's callback; set while the plugin is loaded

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

// The sleep timer is a plain thread timer on AIMP's main thread: AIMP's message loop calls us back there.
void CALLBACK OnSleepTimer(HWND, UINT, UINT_PTR, DWORD) {
    if (g_tools) {
        g_tools->FireSleepTimer();
    }
}

} // namespace

std::wstring TrackJson(IAIMPFileInfo* info, bool detailed) {
    Obj track;
    track.Str(L"title", HideSecrets(PropertyString(info, AIMP_FILEINFO_PROPID_TITLE)))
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

bool Tools::Connect(IAIMPCore* core) {
    core_ = core;
    player_ = As<IAIMPServicePlayer>(core, IID_IAIMPServicePlayer);
    playlists_ = As<IAIMPServicePlaylistManager>(core, IID_IAIMPServicePlaylistManager);
    dispatcher_ = As<IAIMPServiceMessageDispatcher>(core, IID_IAIMPServiceMessageDispatcher);
    queue_ = As<IAIMPPlaylistQueue>(core, IID_IAIMPPlaylistQueue);
    equalizer_ = As<IAIMPServicePlayerEqualizer>(core, IID_IAIMPServicePlayerEqualizer);
    presets_ = As<IAIMPServicePlayerEqualizerPresets>(core, IID_IAIMPServicePlayerEqualizerPresets);
    library_ = As<IAIMPServiceMusicLibrary>(core, IID_IAIMPServiceMusicLibrary);
    if (const auto version = As<IAIMPServiceVersionInfo>(core, IID_IAIMPServiceVersionInfo)) {
        ComPtr<IAIMPString> text;
        if (SUCCEEDED(version->FormatInfo(&text))) {
            aimpVersion_ = FromAimpString(text.Get());
        } else {
            text.Detach();
        }
        aimp6_ = version->GetVersionID() >= 6000;
    }
    g_tools = this;
    return player_ && playlists_ && dispatcher_;
}

void Tools::Disconnect() {
    CancelSleepTimer();
    g_tools = nullptr;
    library_.Reset();
    presets_.Reset();
    equalizer_.Reset();
    queue_.Reset();
    dispatcher_.Reset();
    playlists_.Reset();
    player_.Reset();
    core_.Reset();
}

std::wstring Tools::Run(const std::wstring& name, const Args& args) {
    if (name == L"get_status") return Status();
    if (name == L"player_control") return Control(args);
    if (name == L"player_set") return PlayerSet(args);
    if (name == L"search_library") return SearchLibrary(args);
    if (name == L"browse_library") return BrowseLibrary(args);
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
// What a transport command changes: the state and the playing track, or the position when it starts again.
std::pair<std::wstring, double> Tools::Signature() {
    ComPtr<IAIMPPlaylistItem> item;
    if (FAILED(player_->GetPlaylistItem(&item))) {
        item.Detach();
    }
    double position = 0;
    player_->GetPosition(&position);
    return { std::format(L"{}|{}|{}", player_->GetState(), static_cast<void*>(item.Get()),
                 item ? PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_FILENAME) : L""), position };
}

std::wstring Tools::Status() {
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
        // AIMP keeps the last playlist track while it plays a file from outside the playlists.
        if (!info || PropertyString(item.Get(), AIMP_PLAYLISTITEM_PROPID_FILENAME) == PropertyString(info.Get(), AIMP_FILEINFO_PROPID_FILENAME)) {
            status.Num(L"trackIndex", IntProperty(item.Get(), AIMP_PLAYLISTITEM_PROPID_INDEX), 1);
        }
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

std::wstring Tools::Control(const Args& args) {
    static const std::map<std::wstring, int> commands = {
        { L"play", AIMP_MSG_CMD_PLAY }, { L"pause", AIMP_MSG_CMD_PAUSE }, { L"toggle", AIMP_MSG_CMD_PLAYPAUSE },
        { L"stop", AIMP_MSG_CMD_STOP }, { L"next", AIMP_MSG_CMD_NEXT }, { L"previous", AIMP_MSG_CMD_PREV } };
    const std::wstring action = Text(args, L"action");
    const int state = player_->GetState();
    if ((action == L"stop" && state == AIMP_PLAYER_STATE_STOPPED) || (action == L"pause" && state != AIMP_PLAYER_STATE_PLAYING)) {
        return Status(); // already so: nothing to wait for
    }
    dispatcher_->Send(commands.at(action), 0, nullptr);
    return L"";
}

// AIMP 6 has a repeat mode; AIMP 5.40 has "repeat track" plus an action at the end of the playlist.
std::wstring Tools::Repeat() {
    if (aimp6_) {
        const int mode = GetProperty<int>(AIMP_MSG_PROPERTY_REPEAT_MODE);
        return mode == 1 ? L"track" : mode == 2 ? L"playlist" : L"off";
    }
    if (GetProperty<BOOL>(AIMP_MSG_PROPERTY_REPEAT)) {
        return L"track";
    }
    return GetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_PLAYLIST) == 1 ? L"playlist" : L"off";
}

void Tools::SetRepeat(const std::wstring& mode) {
    if (aimp6_) {
        return SetProperty<int>(AIMP_MSG_PROPERTY_REPEAT_MODE, mode == L"track" ? 1 : mode == L"playlist" ? 2 : 0);
    }
    SetProperty<BOOL>(AIMP_MSG_PROPERTY_REPEAT, mode == L"track");
    if (mode == L"playlist" || GetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_PLAYLIST) == 1) {
        SetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_PLAYLIST, mode == L"playlist" ? 1 : 2); // 2 = do nothing
    }
}

std::wstring Tools::PlayerSet(const Args& args) {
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
        SetProperty<int>(AIMP_MSG_PROPERTY_ACTION_ON_END_OF_TRACK, actions.at(*after));
    }
    return Status();
}

std::wstring Tools::TrackInfo(const Args& args) {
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

std::wstring Tools::Play(const Args& args) {
    if (Get<std::vector<std::wstring>>(args, L"library_ids")) {
        return AddTracks(args, L"play");
    }
    if (const auto file = Get<std::wstring>(args, L"file")) {
        Check(player_->Play4(MakeAimpString(core_.Get(), *file).Get(), AIMP_SERVICE_PLAYER_FLAGS_PLAY_WITHOUT_ADDING_TO_PLAYLIST),
            L"AIMP could not play " + *file);
    } else if (const auto index = Get<double>(args, L"index")) {
        const auto playlist = FindPlaylist(args);
        Check(player_->Play2(Item(playlist.Get(), static_cast<int>(*index)).Get()), L"AIMP could not play that track.");
    } else {
        Check(player_->Play3(FindPlaylist(args).Get()), L"AIMP could not play that playlist; is it empty?");
    }
    return L"";
}

std::wstring Tools::Audio(const Args& args) {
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

std::wstring Tools::PlaybackSettings(const Args& args) {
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

void Tools::FireSleepTimer() {
    const int command = sleepAction_ == L"pause" ? AIMP_MSG_CMD_PAUSE : sleepAction_ == L"quit" ? AIMP_MSG_CMD_QUIT : AIMP_MSG_CMD_STOP;
    CancelSleepTimer();
    dispatcher_->Send(command, 0, nullptr);
}

void Tools::CancelSleepTimer() {
    if (sleepTimer_) {
        KillTimer(nullptr, sleepTimer_);
        sleepTimer_ = 0;
    }
}

std::wstring Tools::SleepTimer(const Args& args) {
    const double minutes = std::clamp(Get<double>(args, L"minutes").value_or(0), 0.0, 1440.0);
    const std::wstring action = Get<std::wstring>(args, L"action").value_or(L"stop");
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
std::wstring Tools::GetSettings(const Args& args) {
    const std::wstring query = Fold(Text(args, L"query"));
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
    static const std::wregex secret(LR"(pass|token|secret|salt|cookie|auth|user|login|e-?mail|api.?key|session|pwd|credential|proxy)", std::regex::icase);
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
        if (Fold(key).find(query) == std::wstring::npos) {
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
