#pragma once
#include <map>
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

// Кусок на дорожке: какой файл, где на ленте его 0:00 (offset) и какая
// часть файла звучит (trimStart..trimEnd, секунды файла)
struct ClipSpec
{
    juce::File file;
    double offset = 0, trimStart = 0, trimEnd = 0;
    double start() const { return offset + trimStart; }
    double end() const { return offset + trimEnd; }
    bool operator== (const ClipSpec& o) const
    {
        return file == o.file && std::abs (offset - o.offset) < 1e-6 && std::abs (trimStart - o.trimStart) < 1e-6
               && std::abs (trimEnd - o.trimEnd) < 1e-6;
    }
    bool operator!= (const ClipSpec& o) const { return ! (*this == o); }
};

// Обработка дорожки: готовая настройка (как «Эффекты» на сайте) и ручки
struct FxSpec
{
    int preset = 0;                              // 0 нет, 1 чистый голос, 2 студия, 3 зал, 4 радио, 5 мягкий инструмент
    float low = 0, mid = 0, high = 0;            // дБ: низ 120 Гц, середина 1 кГц, верх 8 кГц
    float reverb = 0;                            // 0..1
    bool comp = false;
    bool active() const
    {
        return preset != 0 || std::abs (low) > 0.05f || std::abs (mid) > 0.05f || std::abs (high) > 0.05f
               || reverb > 0.005f || comp;
    }
    bool operator== (const FxSpec& o) const
    {
        using juce::exactlyEqual;
        return preset == o.preset && exactlyEqual (low, o.low) && exactlyEqual (mid, o.mid) && exactlyEqual (high, o.high)
               && exactlyEqual (reverb, o.reverb) && comp == o.comp;
    }
    static juce::StringArray presetNames()
    {
        return { juce::String::fromUTF8 ("Без обработки"), juce::String::fromUTF8 ("Чистый голос"),
                 juce::String::fromUTF8 ("Студия"), juce::String::fromUTF8 ("Зал"),
                 juce::String::fromUTF8 ("Радио"), juce::String::fromUTF8 ("Мягкий инструмент") };
    }
};

struct Lane
{
    juce::int64 uid = 0;                         // чтобы звук узнавал дорожку после правок
    juce::String label;
    juce::File file;                             // исходный файл (для «как скачано»)
    float gain = 1.0f, pan = 0.0f;
    bool mute = false, solo = false;
    Route out;
    int height = 76;
    int color = -1;                              // цвет из палитры темы; -1 -- по номеру дорожки
    std::vector<ClipSpec> clips;                 // пусто и cut == false -- весь файл с 0:00
    bool cut = false;                            // куски уже заданы: пусто -- значит, всё удалили
    FxSpec fx;
    static juce::int64 newUid() { return juce::Random::getSystemRandom().nextInt64() & 0x7fffffffffffLL; }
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

struct Playlist
{
    juce::String id, name;
    juce::StringArray songs;                     // id песен по порядку (повторы убраны)
    juce::StringArray files;                     // какая версия песни в плейлисте
};

struct RemoteSong
{
    juce::String id, title, key;
    double at = 0, bpm = 0;
    bool fav = false;
    std::vector<RemoteItem> sets;
};

// Концерт: песни -- это сет-лист (по порядку), а здесь -- что делать после
// каждой песни, пауза между песнями и отсчёт перед песней
struct Concert
{
    enum After { stop = 0, autoNext = 1, rightAway = 2 };
    juce::String name;
    std::map<juce::String, int> after;           // ключ песни -> After
    int gap = 8;                                 // секунд до следующей при autoNext
    bool countIn = false;                        // такт щелчков перед каждой песней
    int afterOf (const juce::String& id) const
    {
        auto it = after.find (id);
        return it != after.end() ? it->second : stop;
    }
    static juce::StringArray afterNames()
    {
        return { juce::String::fromUTF8 ("Стоп"), juce::String::fromUTF8 ("Следующая сама"),
                 juce::String::fromUTF8 ("Сразу дальше") };
    }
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

    // Избранное своих песен (песни сайта -- звёздочка на сайте)
    juce::StringArray loadFavorites() const;
    void saveFavorites (const juce::StringArray& ids) const;

    // Сет-лист: ключи песен (songId/setId) по порядку
    juce::StringArray loadSetlist() const;
    void saveSetlist (const juce::StringArray& ids) const;
    Concert loadConcert() const;
    void saveConcert (const Concert& c) const;

    // Ответ /api/app/library -> песни сайта с наборами
    static std::vector<RemoteSong> parseLibrary (const juce::var& library);
    static std::vector<Playlist> parsePlaylists (const juce::var& library);
};
