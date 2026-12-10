#pragma once
#include <juce_core/juce_core.h>

// Что лежит на этом компьютере: %APPDATA%/NASLUX Stage/songs/<песня>/<набор>/
// -- дорожки и info.json (название, дорожки, доли для метронома). Играется
// без интернета.
struct LocalTrack
{
    juce::String label;
    juce::File file;
};

struct LocalSong
{
    juce::String songId, setId, title, setLabel;
    juce::File folder;
    std::vector<LocalTrack> tracks;
    std::vector<double> beats, downbeats;
    double bpm = 0;
    juce::String key() const { return songId + "/" + setId; }
};

// Что можно скачать с сайта: песня + набор дорожек (12 дорожек, минус и
// голос, партии) или одна версия целиком
struct RemoteItem
{
    juce::String songId, setId, title, setLabel;
    juce::String analysisPath;                   // откуда брать доли и темп
    juce::StringArray labels, urls, names;
    double at = 0;
    juce::String key() const { return songId + "/" + setId; }
};

class Store
{
public:
    Store();
    juce::File root;

    juce::String loadToken() const;
    void saveToken (const juce::String& token) const;

    std::vector<LocalSong> localSongs() const;
    static bool readSong (const juce::File& folder, LocalSong& song);
    juce::File folderFor (const RemoteItem& item) const;
    static void writeInfo (const juce::File& folder, const RemoteItem& item, const juce::var& analysis);
    bool removeSong (const LocalSong& song) const;

    // Ответ /api/app/library -> что можно скачать
    static std::vector<RemoteItem> parseLibrary (const juce::var& library);
};
