#pragma once
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include "Api.h"
#include "Engine.h"
#include "Store.h"

// Окно: слева -- песни (на компьютере и на сайте), справа -- мультитрек
// выбранной: громкость, M/S, выход для каждой дорожки и метроном.
class MainComponent : public juce::Component,
                      private juce::ListBoxModel,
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
    struct Row
    {
        juce::String key, title, setLabel;
        bool local = false, remote = false;
        LocalSong song;
        RemoteItem item;
        float progress = -1.0f;                   // >= 0 -- качается
    };

    class TrackRow;

    Store store;
    Api api;
    Engine engine;
    juce::ApplicationProperties props;
    juce::ThreadPool pool { 1 };
    std::vector<Row> rows;
    juce::String current;                         // ключ открытой песни
    std::vector<std::unique_ptr<TrackRow>> trackRows;
    bool dragging = false;

    juce::Label title, status, songTitle, timeLabel;
    juce::TextButton connectBtn, syncBtn, audioBtn, getBtn, removeBtn, playBtn;
    juce::ToggleButton metroBtn, countBtn;
    juce::Slider metroVol, posSlider;
    juce::ComboBox metroOut;
    juce::ListBox songList { "songs", this };
    juce::Viewport trackView;
    juce::Component trackHolder;

    // ListBoxModel
    int getNumRows() override { return (int) rows.size(); }
    void paintListBoxItem (int row, juce::Graphics&, int w, int h, bool selected) override;
    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override;
    void selectedRowsChanged (int) override;

    void timerCallback() override;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    void say (const juce::String& text, bool bad = false);
    void rebuildRows();
    void connect();
    void sync();
    void download (int row, bool openAfter);
    void open (int row);
    void removeLocal (int row);
    void removeConfirmed (const juce::String& key, const LocalSong& song);
    void togglePlay();
    void showAudioSettings();
    void refreshOutputs();
    void saveOuts();
    juce::PropertiesFile& settings() { return *props.getUserSettings(); }
};
