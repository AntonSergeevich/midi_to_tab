#pragma once
#include <juce_core/juce_core.h>

// Что лежит на этом компьютере: %APPDATA%/NASLUX Stage/songs/<песня>/<набор>/
// -- дорожки, info.json (название, дорожки, доли, аккорды) и session.json
// (какие дорожки в мультитреке, громкость, выходы). Играется без интернета.

struct Chord
{
    double start = 0, end = 0;
    juce::String name;
};

// Выход звуковой карты: первый канал (с нуля) и стерео/моно
struct Route
{
    int first = 0;
    bool stereo = true;
    int toId() const { return 1 + first * 2 + (stereo ? 0 : 1); }
    static Route fromId (int id) { return { juce::jmax (0, id - 1) / 2, ((id - 1) & 1) == 0 }; }
    juce::String text() const
    {
        return stereo ? juce::String (first + 1) + "-" + juce::String (first + 2) : juce::String (first + 1);
    }
};

struct Lane
{
    juce::String label;
    juce::File file;
    float gain = 1.0f, pan = 0.0f;
    bool mute = false, solo = false;
    Route out;
};

struct LocalSong
{
    juce::String songId, setId, title, setLabel, key;
    juce::File folder;
    std::vector<Lane> tracks;                    // как скачано с сайта
    std::vector<double> beats, downbeats;
    std::vector<Chord> chords;
    double bpm = 0, at = 0;
    bool own = false;                            // своя песня из файлов компьютера
    juce::String id() const { return songId + "/" + setId; }
};

// Что можно скачать с сайта: набор дорожек (12 дорожек, минус и голос)
// или одна версия целиком
struct RemoteItem
{
    juce::String songId, setId, title, setLabel;
    int kind = 0;                                // 0 -- целиком, 1 -- дорожки, 2 -- минус и голос
    juce::String analysisPath;                   // откуда брать доли, темп и аккорды
    juce::StringArray labels, urls, names;
    double at = 0;
    juce::String id() const { return songId + "/" + setId; }
};

struct RemoteSong
{
    juce::String id, title, key;
    double at = 0, bpm = 0;
    bool fav = false;
    std::vector<RemoteItem> sets;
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
    static void writeInfo (const juce::File& folder, const RemoteItem& item, double songAt, const juce::var& analysis);
    bool removeSong (const LocalSong& song) const;

    // Своя песня из файлов компьютера: файлы копируются к программе
    // (флешку можно вынуть), темп -- «Темп…»
    bool makeOwnSong (const juce::Array<juce::File>& files, LocalSong& song, juce::String& error) const;
    // Файл с компьютера -- в набор (копия рядом с остальными дорожками)
    static juce::File copyIn (const LocalSong& song, const juce::File& file);
    // Ровная сетка долей: темп, первая сильная доля, долей в такте
    static void setTempo (LocalSong& song, double bpm, double first, int perBar);

    // Мультитрек песни: дорожки, громкость, выходы
    static std::vector<Lane> loadSession (const LocalSong& song);
    static void saveSession (const LocalSong& song, const std::vector<Lane>& lanes);

    // Сет-лист: ключи песен (songId/setId) по порядку
    juce::StringArray loadSetlist() const;
    void saveSetlist (const juce::StringArray& ids) const;

    // Ответ /api/app/library -> песни сайта с наборами
    static std::vector<RemoteSong> parseLibrary (const juce::var& library);
};
