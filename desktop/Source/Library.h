#pragma once
#include <set>
#include "Ui.h"

// Левая панель: песни по одной строке (новые сверху), под песней -- что из
// неё есть: трек целиком, 12 дорожек, минус и голос. Скачать, открыть,
// удалить с компьютера, в сет-лист. Вторая вкладка -- сет-лист концерта.
struct SetEntry
{
    juce::String id, label, title;
    int kind = 0;                                // 0 целиком, 1 дорожки, 2 минус и голос, 3 свои файлы
    bool local = false, remote = false;
    LocalSong song;
    RemoteItem item;
    float progress = -1.0f;                      // >= 0 -- качается
};

struct SongEntry
{
    juce::String id, title, key;
    double at = 0, bpm = 0;
    bool fav = false, expanded = false;
    std::vector<SetEntry> sets;
    int localCount() const
    {
        return (int) std::count_if (sets.begin(), sets.end(), [] (auto& s) { return s.local; });
    }
};

class Library : public juce::Component, private juce::ListBoxModel
{
public:
    Library();

    std::function<void (const juce::String&)> onOpen, onDownload, onRemove, onAddToSetlist, onAddToSession;
    std::function<void()> onSync, onOwnFiles, onSetlistChanged;
    std::function<void (const juce::StringArray&)> onAddManyToSetlist;
    std::function<void (const juce::String& songId, bool on)> onFavorite;

    void setSongs (std::vector<SongEntry> songs);
    std::vector<SongEntry>& songs() { return all; }
    const SetEntry* find (const juce::String& setId) const;
    SetEntry* find (const juce::String& setId);
    void setProgress (const juce::String& setId, float p);
    void setCurrent (const juce::String& setId);
    void setConnected (bool yes);

    juce::StringArray setlist;                   // ключи наборов по порядку
    void setPlaylists (std::vector<Playlist> lists);
    void showSetlist (bool yes);
    void refresh();
    void restyle();

    // какой вариант песни брать в сет-лист: из плейлиста -- тот, что в нём;
    // иначе скачанные 12 дорожек, любой скачанный, первый
    juce::String bestSet (const SongEntry& song, const juce::String& file = {}) const;
    // песни фильтра (все / избранное / плейлист) -- варианты для сет-листа по порядку
    juce::StringArray filtered (const juce::String& key) const;
    const std::vector<Playlist>& lists() const { return playlists; }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct Row
    {
        int song = -1, set = -1;                 // set < 0 -- строка песни
    };
    std::vector<SongEntry> all;
    std::vector<Row> rows;
    juce::String current;
    bool setlistMode = false, connected = false;

    juce::TextButton libTab, setTab, syncBtn, ownBtn, addOpenBtn, allToSetBtn;
    juce::TextEditor search;
    juce::ToggleButton onlyLocal;
    juce::ComboBox filter;                       // все / избранное / плейлист с сайта
    std::vector<Playlist> playlists;
    juce::String filterKey = "all";              // all, fav, pl:<id>
    juce::ListBox list { "library", this };
    juce::Label empty;

    void rebuild();
    void menuFor (int row);

    int getNumRows() override;
    void paintListBoxItem (int row, juce::Graphics&, int w, int h, bool selected) override;
    void listBoxItemClicked (int row, const juce::MouseEvent&) override;
    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override;
    void deleteKeyPressed (int row) override;
    void returnKeyPressed (int row) override;
};
