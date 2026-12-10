#pragma once
#include <optional>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include "Api.h"
#include "Board.h"
#include "Engine.h"
#include "Library.h"
#include "Store.h"
#include "Ui.h"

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

    // убранная дорожка -- вернуть одной кнопкой
    std::optional<Lane> undoLane;
    int undoIndex = 0;

    // верх
    juce::Label logo, songTitle, setPos;
    juce::TextButton accountBtn, audioBtn, hideLibBtn;
    // транспорт
    juce::TextButton toStartBtn, playBtn, stopBtn, loopBtn, tempoBtn, prevBtn, nextBtn;
    juce::Label timeLabel, barLabel, chordNow, chordNext;
    juce::Slider masterVol;
    // метроном
    juce::TextButton metroBtn, accentBtn;
    juce::ComboBox countBox, soundBox, metroOut;
    juce::Slider metroVol;
    juce::Label metroLabel, masterLabel;
    // низ
    juce::Label status;
    juce::TextButton undoBtn;
    bool libraryShown = true;

    void timerCallback() override;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    void say (const juce::String& text, bool bad = false);
    void rebuildLibrary();
    void connect();
    void sync();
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
    void removeLane (int index);
    void restoreLane();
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
    int libraryWidth() const { return juce::jlimit (250, 340, (getWidth() - 24) * 28 / 100); }
    juce::PropertiesFile& settings() { return *props.getUserSettings(); }
};
