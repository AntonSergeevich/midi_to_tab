#pragma once
#include "Ui.h"
#include "Engine.h"
#include "Library.h"

// Песня концерта -- как её показать: название, тон и темп, длина, готова ли
struct StageItem
{
    juce::String id, title, version, key;
    double bpm = 0, seconds = 0;
    bool local = false;
    float ready = 0;                             // доля дорожек уже в памяти
    int after = Concert::stop;
    juce::String meta() const;                   // «Am · 120 BPM · 3:58»
};

// Режим «Концерт»: крупно и без лишнего. Слева -- сет-лист (сыграна,
// играет, следующая), в центре -- песня, аккорд сейчас и следующий, доли,
// сколько осталось, большие кнопки и «Следующая» с названием. Справа --
// дорожки одним нажатием (заглушить/включить) и метроном.
class ConcertView : public juce::Component
{
public:
    explicit ConcertView (Engine& engine);
    ~ConcertView() override;

    std::vector<StageItem> items;
    int now = -1;                                // открытая песня -- номер в items
    int queued = -1;                             // выбрана следующей вне порядка (на бис), -1 -- по порядку
    int nextIndex() const { return queued >= 0 ? queued : now + 1; }
    const LocalSong* song = nullptr;
    const std::vector<Lane>* lanes = nullptr;
    const Concert* concert = nullptr;
    double countdown = -1;                       // > 0 -- следующая начнётся сама через столько секунд

    std::function<void (int)> onCue, onMute, onAfter;
    std::function<void()> onPlay, onStop, onNext, onPrev, onMetro;
    std::function<bool()> metroOn;

    void refresh();                              // песни, дорожки или тема поменялись
    void tick();                                 // ~30 раз в секунду
    void setLocked (bool yes);
    bool isLocked() const { return locked; }

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    class Chip;
    Engine& engine;
    bool locked = false;
    ui::IconButton stopBtn { ui::Icon::stop }, playBtn { ui::Icon::play }, nextBtn { ui::Icon::next }, prevBtn { ui::Icon::prev };
    juce::OwnedArray<juce::TextButton> afterBtns;
    juce::OwnedArray<Chip> chips;
    std::unique_ptr<Chip> metroChip;
    juce::Rectangle<int> listArea, stageArea, mixArea, chordArea, progressArea, afterArea;
    juce::String shownChord, shownNext;
    int shownBeat = -1, shownBar = -1, listFirst = 0;
    double shownPos = -1;

    int cardAt (juce::Point<int> p) const;
    int visibleCards() const;
    juce::Rectangle<int> cardBounds (int i) const;
    void chordsAt (double pos, juce::String& chord, juce::String& next, int& beatsToNext, juce::StringArray& later) const;
    void barAt (double pos, int& bar, int& beat) const;
};

// Окно «Подготовка концерта»: песни по порядку, что после каждой, пауза,
// отсчёт; всё загружается в память заранее -- видно, что готово.
class PrepareConcert : public juce::Component, private juce::Timer
{
public:
    PrepareConcert (Library& library, Concert& concert, juce::StringArray& order);
    ~PrepareConcert() override;

    std::function<StageItem (const juce::String&)> describe;
    std::function<juce::Array<juce::File> (const juce::String&)> filesOf;
    std::function<void (const juce::String&)> onDownload;
    std::function<void()> onChanged, onStart;

    void paint (juce::Graphics&) override;
    void resized() override;
    void rebuild();

private:
    class Source;
    class Order;
    Library& library;
    Concert& concert;
    juce::StringArray& order;
    juce::Label title, intro, nameL, report;
    juce::TextEditor name;
    std::unique_ptr<Source> source;
    std::unique_ptr<Order> rows;
    juce::Viewport sourceView, rowsView;
    juce::ToggleButton autoAll, countIn;
    juce::ComboBox gap, sourceFilter;
    juce::TextButton addAllBtn;
    juce::TextButton checkBtn;
    ui::IconButton startBtn { ui::Icon::play, juce::String::fromUTF8 ("Начать концерт") };
    juce::Rectangle<int> statsArea, loadArea;

    void timerCallback() override;
    void changed();
    void check();
};
