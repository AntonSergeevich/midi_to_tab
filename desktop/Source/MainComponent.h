#pragma once
#include <optional>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include "Api.h"
#include "Board.h"
#include "Concert.h"
#include "Engine.h"
#include "Library.h"
#include "Store.h"
#include "Ui.h"
#include "Updater.h"

// Окно: слева -- песни и сет-лист, сверху -- транспорт (играть, петля,
// такт, аккорд сейчас и следующий) и метроном, ниже -- мультитрек.
class MainComponent : public juce::Component,
                      private juce::Timer,
                      private juce::ChangeListener
{
public:
    MainComponent();
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    ui::Look look;
    Store store;
    Api api;
    Engine engine;
    juce::ApplicationProperties props;
    juce::ThreadPool pool { 1 };
    juce::TooltipWindow tips { this, 600 };

    Library library;
    Board board { engine };
    LocalSong song;                              // открытая песня
    juce::String current;                        // её ключ (songId/setId)
    bool sessionDirty = false;
    std::unique_ptr<juce::FileChooser> chooser;

    // верх
    juce::Label songTitle, songMeta, concertName;
    juce::TextButton setPos;
    juce::Rectangle<int> logoArea, modeArea;
    juce::TextButton accountBtn, hideLibBtn, rehearsalBtn, concertBtn, prepareBtn;
    ui::IconButton prevBtn { ui::Icon::prev }, nextBtn { ui::Icon::next };
    ui::IconButton lockBtn { ui::Icon::lock, juce::String::fromUTF8 ("Заблокировать") };
    ui::Pill audioPill, memoryPill;
    juce::OwnedArray<ui::ThemeDot> themeDots;
    // транспорт
    ui::IconButton toStartBtn { ui::Icon::toStart }, playBtn { ui::Icon::play }, stopBtn { ui::Icon::stop };
    ui::IconButton loopBtn { ui::Icon::repeat, juce::String::fromUTF8 ("Петля") };
    juce::TextButton tempoBtn;
    juce::Label timeLabel, barLabel, chordNow, chordNext;
    juce::Slider masterVol;
    // метроном: кнопка в транспорте, настройки -- во всплывающей панели
    ui::IconButton metroBtn { ui::Icon::metro, juce::String::fromUTF8 ("Метроном") };
    ui::IconButton metroMore { ui::Icon::chevron };
    juce::Component metroPanel;
    juce::Component::SafePointer<juce::CallOutBox> metroBox;
    juce::TextButton accentBtn;
    juce::ComboBox countBox, soundBox, metroOut;
    juce::Slider metroVol;
    juce::Label metroLabel, masterLabel, metroTitle;
    // концерт
    ConcertView concertView { engine };
    Concert concert;
    bool concertMode = false, wasPlaying = false;
    juce::String queuedId;                       // выбрана следующей вне порядка (на бис)
    double autoStartAt = 0;                      // мс: когда начнётся следующая сама (0 -- нет)
    juce::uint32 lastPill = 0;
    // низ
    juce::Label status;
    bool libraryShown = true;
    // обновление программы: проверка при запуске и раз в 6 часов
    juce::TextButton versionBtn, updateBtn;
    juce::ThreadPool updatePool { 1 };
    bool updateBusy = false, updateReady = false;
    juce::String updateVersion;
    double nextUpdateCheck = 0;

    void timerCallback() override;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    void say (const juce::String& text, bool bad = false);
    void rebuildLibrary();
    void connect();
    void sync();
    void setFavorite (const juce::String& songId, bool on);
    void download (const juce::String& id, bool openAfter);
    void open (const juce::String& id);
    void removeLocal (const juce::String& id);
    void removeConfirmed (const juce::String& id);
    void addToSetlist (const juce::String& id);
    void stepSetlist (int delta);
    void ownFiles();

    void addLaneMenu();
    void addLanes (const std::vector<Lane>& lanes);
    void addFiles();
    void applyLanes();
    void resetLanes();
    void saveSession();

    void togglePlay();
    void stopToStart();
    void jumpBars (int delta);
    void toggleLoop();
    void showTempo();
    void showAudioSettings();
    void ensureAllOutputs();
    void refreshOutputs();
    void updateTitle();
    void setMode (bool concertOn);
    void setLocked (bool on);
    void applyTheme (int index);
    void restyle();
    void showMetro();
    void showPrepare();
    void songEnded();
    void cueConcert (int index, bool playNow);
    void refreshConcert();
    void preload();
    void updatePills();
    void checkUpdates (bool manual);
    void installUpdate (bool restart);
    StageItem describe (const juce::String& id);
    juce::Array<juce::File> filesOf (const juce::String& id);
    double songSeconds (const LocalSong& s);
    int libraryWidth() const { return juce::jlimit (250, 340, (getWidth() - 24) * 28 / 100); }
    juce::PropertiesFile& settings() { return *props.getUserSettings(); }
};
