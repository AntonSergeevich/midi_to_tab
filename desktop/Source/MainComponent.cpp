#include "MainComponent.h"

static const juce::Colour bg (0xff131316), panel (0xff1f1f26), panelHi (0xff272730), line (0xff2e2e38),
    accent (0xffe5a852), muted (0xffa6a3ae), text (0xffece8e1), bad (0xffffb4ab), good (0xff34d399);

static juce::String u8 (const char* s) { return juce::String::fromUTF8 (s); }

static juce::String clock (double s)
{
    auto t = (int) s;
    return juce::String (t / 60) + ":" + juce::String (t % 60).paddedLeft ('0', 2);
}

// ---------------------------------------------------------------- дорожка

class MainComponent::TrackRow : public juce::Component, private juce::Timer
{
public:
    TrackRow (Engine::Track& t, const juce::StringArray& pairs, std::function<void()> changed)
        : track (t), onChange (std::move (changed))
    {
        name.setText (t.name, juce::dontSendNotification);
        name.setColour (juce::Label::textColourId, text);
        addAndMakeVisible (name);
        for (auto* b : { &muteBtn, &soloBtn })
        {
            b->setClickingTogglesState (true);
            addAndMakeVisible (b);
        }
        muteBtn.setButtonText ("M");
        soloBtn.setButtonText ("S");
        muteBtn.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffc0563f));
        soloBtn.setColour (juce::TextButton::buttonOnColourId, accent);
        soloBtn.setColour (juce::TextButton::textColourOnId, juce::Colour (0xff15161c));
        muteBtn.onClick = [this] { track.mute = muteBtn.getToggleState(); };
        soloBtn.onClick = [this] { track.solo = soloBtn.getToggleState(); };
        vol.setSliderStyle (juce::Slider::LinearHorizontal);
        vol.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        vol.setRange (0.0, 1.5, 0.01);
        vol.setValue (t.gain.load(), juce::dontSendNotification);
        vol.setDoubleClickReturnValue (true, 1.0);
        vol.onValueChange = [this] { track.gain = (float) vol.getValue(); };
        addAndMakeVisible (vol);
        out.setTooltip (u8 ("Выход звуковой карты для этой дорожки"));
        setPairs (pairs);
        out.onChange = [this] { track.outPair = out.getSelectedId() - 1; if (onChange) onChange(); };
        addAndMakeVisible (out);
        startTimerHz (25);
    }

    void setPairs (const juce::StringArray& pairs)
    {
        out.clear (juce::dontSendNotification);
        for (int i = 0; i < pairs.size(); ++i)
            out.addItem (u8 ("выход ") + pairs[i], i + 1);
        out.setSelectedId (juce::jlimit (1, pairs.size(), track.outPair.load() + 1), juce::dontSendNotification);
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (panel);
        g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (0, 2), 8.0f);
        auto meter = getLocalBounds().reduced (10, 0).removeFromBottom (5).toFloat().withTrimmedBottom (2);
        g.setColour (line);
        g.fillRoundedRectangle (meter, 1.5f);
        g.setColour (level > 0.98f ? bad : good);
        g.fillRoundedRectangle (meter.withWidth (meter.getWidth() * juce::jmin (1.0f, level)), 1.5f);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (10, 8).withTrimmedBottom (4);
        name.setBounds (r.removeFromLeft (juce::jmax (120, r.getWidth() / 4)));
        muteBtn.setBounds (r.removeFromLeft (34).reduced (2));
        soloBtn.setBounds (r.removeFromLeft (34).reduced (2));
        out.setBounds (r.removeFromRight (120).reduced (2));
        vol.setBounds (r.reduced (8, 0));
    }

    Engine::Track& track;

private:
    juce::Label name;
    juce::TextButton muteBtn, soloBtn;
    juce::Slider vol;
    juce::ComboBox out;
    std::function<void()> onChange;
    float level = 0;

    void timerCallback() override
    {
        auto now = track.level.load();
        track.level = now * 0.7f;
        if (std::abs (now - level) > 0.01f)
        {
            level = now;
            repaint();
        }
    }
};

// ---------------------------------------------------------------- окно

MainComponent::MainComponent()
{
    juce::PropertiesFile::Options o;
    o.applicationName = "NASLUX Stage";
    o.filenameSuffix = ".settings";
    o.folderName = "NASLUX Stage";
    o.osxLibrarySubFolder = "Application Support";
    props.setStorageParameters (o);

    api.token = store.loadToken();
    auto saved = settings().getXmlValue ("audio");
    auto err = engine.devices.initialise (0, 2, saved.get(), true);
    if (err.isNotEmpty())
        say (u8 ("Звук: ") + err, true);
    engine.devices.addChangeListener (this);
    engine.metroPair = settings().getIntValue ("metroPair", 0);
    engine.metroGain = (float) settings().getDoubleValue ("metroVol", 0.8);

    auto style = [] (juce::Label& l, float size, juce::Colour c) {
        l.setFont (juce::FontOptions (size));
        l.setColour (juce::Label::textColourId, c);
    };
    title.setText ("NASLUX Stage", juce::dontSendNotification);
    style (title, 20.0f, accent);
    style (status, 14.0f, muted);
    style (songTitle, 18.0f, text);
    style (timeLabel, 15.0f, text);
    timeLabel.setJustificationType (juce::Justification::centredRight);
    for (auto* c : std::initializer_list<juce::Component*> { &title, &status, &songTitle, &timeLabel, &connectBtn,
                                                             &syncBtn, &audioBtn, &getBtn, &removeBtn, &playBtn,
                                                             &metroBtn, &countBtn, &metroVol, &posSlider, &metroOut,
                                                             &songList, &trackView })
        addAndMakeVisible (c);

    connectBtn.onClick = [this] { connect(); };
    syncBtn.setButtonText (u8 ("Обновить с сайта"));
    syncBtn.onClick = [this] { sync(); };
    audioBtn.setButtonText (u8 ("Звуковая карта…"));
    audioBtn.onClick = [this] { showAudioSettings(); };
    getBtn.setButtonText (u8 ("Скачать"));
    getBtn.onClick = [this] { download (songList.getSelectedRow(), false); };
    removeBtn.setButtonText (u8 ("Удалить с компьютера"));
    removeBtn.onClick = [this] { removeLocal (songList.getSelectedRow()); };
    playBtn.setButtonText (u8 ("▶  Играть"));
    playBtn.onClick = [this] { togglePlay(); };
    playBtn.setColour (juce::TextButton::buttonColourId, accent);
    playBtn.setColour (juce::TextButton::textColourOffId, juce::Colour (0xff2a1800));

    metroBtn.setButtonText (u8 ("Метроном"));
    metroBtn.setToggleState (settings().getBoolValue ("metro", false), juce::dontSendNotification);
    engine.metroOn = metroBtn.getToggleState();
    metroBtn.onClick = [this] {
        engine.metroOn = metroBtn.getToggleState();
        settings().setValue ("metro", metroBtn.getToggleState());
        if (metroBtn.getToggleState() && ! engine.hasBeats() && current.isNotEmpty())
            say (u8 ("Для этой песни нет долей — скачайте её заново, когда сайт посчитает темп"), true);
    };
    countBtn.setButtonText (u8 ("Отсчёт"));
    countBtn.setToggleState (settings().getBoolValue ("countIn", false), juce::dontSendNotification);
    engine.countIn = countBtn.getToggleState();
    countBtn.onClick = [this] { engine.countIn = countBtn.getToggleState(); settings().setValue ("countIn", countBtn.getToggleState()); };
    metroVol.setSliderStyle (juce::Slider::LinearHorizontal);
    metroVol.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    metroVol.setRange (0.0, 1.5, 0.01);
    metroVol.setValue (engine.metroGain.load(), juce::dontSendNotification);
    metroVol.setTooltip (u8 ("Громкость метронома"));
    metroVol.onValueChange = [this] {
        engine.metroGain = (float) metroVol.getValue();
        settings().setValue ("metroVol", metroVol.getValue());
    };
    metroOut.setTooltip (u8 ("Выход метронома — например, ушные мониторы"));
    metroOut.onChange = [this] {
        engine.metroPair = metroOut.getSelectedId() - 1;
        settings().setValue ("metroPair", engine.metroPair.load());
    };
    posSlider.setSliderStyle (juce::Slider::LinearBar);
    posSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    posSlider.setRange (0.0, 1.0);
    posSlider.onDragStart = [this] { dragging = true; };
    posSlider.onDragEnd = [this] { dragging = false; engine.setPosition (posSlider.getValue()); };
    posSlider.setColour (juce::Slider::trackColourId, accent.withAlpha (0.5f));

    songList.setRowHeight (46);
    songList.setColour (juce::ListBox::backgroundColourId, panel);
    trackView.setViewedComponent (&trackHolder, false);
    trackView.setScrollBarsShown (true, false);

    getLookAndFeel().setColour (juce::ResizableWindow::backgroundColourId, bg);
    getLookAndFeel().setColour (juce::TextButton::buttonColourId, panelHi);
    getLookAndFeel().setColour (juce::ComboBox::backgroundColourId, panelHi);
    getLookAndFeel().setColour (juce::Slider::thumbColourId, accent);

    refreshOutputs();
    rebuildRows();
    say (api.token.isEmpty() ? u8 ("Подключите программу: на сайте Аккаунт → «Подключить программу», затем «Подключить» здесь")
                             : u8 ("Двойной щелчок по песне — открыть (или скачать и открыть). Пробел — играть/стоп."));
    if (api.token.isNotEmpty())
        sync();
    setWantsKeyboardFocus (true);
    setSize (1180, 720);
    startTimerHz (20);
}

MainComponent::~MainComponent()
{
    pool.removeAllJobs (true, 4000);
    engine.devices.removeChangeListener (this);
    juce::Desktop::setScreenSaverEnabled (true);
}

void MainComponent::say (const juce::String& t, bool isBad)
{
    status.setText (t, juce::dontSendNotification);
    status.setColour (juce::Label::textColourId, isBad ? bad : muted);
}

void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (bg);
}

void MainComponent::resized()
{
    auto r = getLocalBounds().reduced (14);
    auto top = r.removeFromTop (36);
    title.setBounds (top.removeFromLeft (160));
    audioBtn.setBounds (top.removeFromRight (150).reduced (3));
    syncBtn.setBounds (top.removeFromRight (150).reduced (3));
    connectBtn.setBounds (top.removeFromRight (130).reduced (3));
    status.setBounds (top);
    r.removeFromTop (10);

    auto left = r.removeFromLeft (juce::jmin (380, r.getWidth() / 3));
    auto buttons = left.removeFromBottom (40);
    getBtn.setBounds (buttons.removeFromLeft (buttons.getWidth() / 2).reduced (3));
    removeBtn.setBounds (buttons.reduced (3));
    songList.setBounds (left.withTrimmedBottom (6));
    r.removeFromLeft (14);

    songTitle.setBounds (r.removeFromTop (30));
    auto transport = r.removeFromTop (44);
    playBtn.setBounds (transport.removeFromLeft (130).reduced (3));
    timeLabel.setBounds (transport.removeFromRight (110));
    posSlider.setBounds (transport.reduced (8, 12));
    auto metro = r.removeFromTop (40);
    metroBtn.setBounds (metro.removeFromLeft (110));
    countBtn.setBounds (metro.removeFromLeft (90));
    metroOut.setBounds (metro.removeFromRight (150).reduced (3));
    metroVol.setBounds (metro.reduced (6, 0));
    r.removeFromTop (8);
    trackView.setBounds (r);
    auto w = trackView.getWidth() - trackView.getScrollBarThickness();
    trackHolder.setSize (w, (int) trackRows.size() * 54);
    for (size_t i = 0; i < trackRows.size(); ++i)
        trackRows[i]->setBounds (0, (int) i * 54, w, 54);
    connectBtn.setButtonText (api.token.isEmpty() ? u8 ("Подключить") : u8 ("Отключить"));
}

bool MainComponent::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::spaceKey)
    {
        togglePlay();
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- список песен

void MainComponent::rebuildRows()
{
    auto selected = songList.getSelectedRow();
    auto selectedKey = juce::isPositiveAndBelow (selected, (int) rows.size()) ? rows[(size_t) selected].key : juce::String();
    std::map<juce::String, Row> byKey;
    std::map<juce::String, float> progress;
    for (auto& r : rows)
        if (r.progress >= 0)
            progress[r.key] = r.progress;
    auto library = juce::JSON::parse (store.root.getChildFile ("library.json"));
    for (auto& item : Store::parseLibrary (library))
    {
        auto& row = byKey[item.key()];
        row.key = item.key();
        row.title = item.title;
        row.setLabel = item.setLabel;
        row.remote = true;
        row.item = item;
    }
    for (auto& song : store.localSongs())
    {
        auto& row = byKey[song.key()];
        row.key = song.key();
        if (row.title.isEmpty())
        {
            row.title = song.title;
            row.setLabel = song.setLabel;
        }
        row.local = true;
        row.song = song;
    }
    rows.clear();
    for (auto& [k, row] : byKey)
    {
        if (progress.count (k))
            row.progress = progress[k];
        rows.push_back (row);
    }
    // скачанные -- сверху, дальше по названию
    std::stable_sort (rows.begin(), rows.end(), [] (const Row& a, const Row& b) {
        if (a.local != b.local)
            return a.local;
        return a.title.compareNatural (b.title) < 0;
    });
    songList.updateContent();
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].key == selectedKey)
            songList.selectRow ((int) i, true, true);
    songList.repaint();
}

void MainComponent::paintListBoxItem (int index, juce::Graphics& g, int w, int h, bool selected)
{
    if (! juce::isPositiveAndBelow (index, (int) rows.size()))
        return;
    auto& row = rows[(size_t) index];
    if (selected)
        g.fillAll (panelHi);
    if (row.key == current)
    {
        g.setColour (accent);
        g.fillRect (0, 6, 3, h - 12);
    }
    g.setColour (text);
    g.setFont (juce::FontOptions (15.0f));
    g.drawText (row.title, 12, 4, w - 24, h / 2, juce::Justification::bottomLeft, true);
    g.setFont (juce::FontOptions (12.5f));
    g.setColour (muted);
    juce::String state = row.progress >= 0 ? u8 ("качаем ") + juce::String ((int) (row.progress * 100)) + "%"
                       : row.local ? u8 ("на компьютере ✓") : u8 ("на сайте — скачать");
    g.drawText (row.setLabel, 12, h / 2 + 2, w - 24, h / 2 - 6, juce::Justification::topLeft, true);
    g.setColour (row.local ? good : row.progress >= 0 ? accent : muted);
    g.drawText (state, 12, h / 2 + 2, w - 24, h / 2 - 6, juce::Justification::topRight, true);
    g.setColour (line);
    g.drawHorizontalLine (h - 1, 8.0f, (float) w - 8.0f);
}

void MainComponent::selectedRowsChanged (int row)
{
    auto ok = juce::isPositiveAndBelow (row, (int) rows.size());
    getBtn.setEnabled (ok && rows[(size_t) row].remote && rows[(size_t) row].progress < 0);
    getBtn.setButtonText (ok && rows[(size_t) row].local ? u8 ("Скачать заново") : u8 ("Скачать"));
    removeBtn.setEnabled (ok && rows[(size_t) row].local);
}

void MainComponent::listBoxItemDoubleClicked (int row, const juce::MouseEvent&)
{
    if (! juce::isPositiveAndBelow (row, (int) rows.size()))
        return;
    if (rows[(size_t) row].local)
        open (row);
    else if (rows[(size_t) row].remote && rows[(size_t) row].progress < 0)
        download (row, true);
}

// ---------------------------------------------------------------- сайт

void MainComponent::connect()
{
    if (api.token.isNotEmpty())
    {
        juce::Component::SafePointer<MainComponent> safe (this);
        juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, u8 ("Отключить программу?"),
                                            u8 ("Скачанные песни останутся и будут играть. Чтобы снова брать треки с сайта, понадобится новый код."),
                                            u8 ("Отключить"), u8 ("Отмена"), this,
                                            juce::ModalCallbackFunction::create ([safe] (int ok) {
                                                if (safe == nullptr || ok == 0)
                                                    return;
                                                safe->api.token = {};
                                                safe->store.saveToken ({});
                                                safe->say (u8 ("Программа отключена от сайта"));
                                                safe->resized();
                                            }));
        return;
    }
    auto* w = new juce::AlertWindow (u8 ("Подключить к сайту"),
                                     u8 ("На naslux.ru: Аккаунт → «Подключить программу». Введите код оттуда:"),
                                     juce::MessageBoxIconType::NoIcon);
    w->addTextEditor ("code", {}, u8 ("Код"));
    w->addButton (u8 ("Подключить"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (u8 ("Отмена"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create ([this, w] (int result) {
        auto code = w->getTextEditorContents ("code").trim();
        if (result != 1 || code.isEmpty())
            return;
        say (u8 ("Подключаемся…"));
        juce::Component::SafePointer<MainComponent> safe (this);
        pool.addJob ([safe, code, this] {
            juce::String error;
            auto token = api.login (code, error);
            juce::MessageManager::callAsync ([safe, token, error] {
                if (safe == nullptr)
                    return;
                if (token.isEmpty())
                {
                    safe->say (error, true);
                    return;
                }
                safe->api.token = token;
                safe->store.saveToken (token);
                safe->resized();
                safe->sync();
            });
        });
    }), true);
}

void MainComponent::sync()
{
    if (api.token.isEmpty())
    {
        connect();
        return;
    }
    say (u8 ("Берём список треков с сайта…"));
    juce::Component::SafePointer<MainComponent> safe (this);
    pool.addJob ([safe, this] {
        juce::String error;
        int code = 0;
        auto library = api.get ("/api/app/library", error, &code);
        juce::MessageManager::callAsync ([safe, library, error, code] {
            if (safe == nullptr)
                return;
            if (! library.isObject())
            {
                safe->say (code == 401 ? u8 ("Программу отключили на сайте — подключите заново") : error, true);
                if (code == 401)
                {
                    safe->api.token = {};
                    safe->store.saveToken ({});
                    safe->resized();
                }
                return;
            }
            safe->store.root.getChildFile ("library.json").replaceWithText (juce::JSON::toString (library));
            safe->rebuildRows();
            auto n = library["songs"].getArray() != nullptr ? library["songs"].getArray()->size() : 0;
            safe->say (u8 ("С сайта: ") + juce::String (n) + u8 (" треков. Двойной щелчок — скачать и открыть."));
        });
    });
}

void MainComponent::download (int index, bool openAfter)
{
    if (! juce::isPositiveAndBelow (index, (int) rows.size()) || ! rows[(size_t) index].remote)
        return;
    if (api.token.isEmpty())
    {
        connect();
        return;
    }
    auto item = rows[(size_t) index].item;
    rows[(size_t) index].progress = 0;
    songList.repaint();
    selectedRowsChanged (songList.getSelectedRow());
    auto folder = store.folderFor (item);
    juce::Component::SafePointer<MainComponent> safe (this);
    auto key = item.key();
    auto setProgress = [safe, key] (float p) {
        juce::MessageManager::callAsync ([safe, key, p] {
            if (safe == nullptr)
                return;
            for (auto& r : safe->rows)
                if (r.key == key)
                    r.progress = p;
            safe->songList.repaint();
        });
    };
    pool.addJob ([safe, item, folder, key, openAfter, setProgress, this] {
        juce::String error;
        folder.createDirectory();
        auto n = item.urls.size();
        for (int i = 0; i < n && error.isEmpty(); ++i)
        {
            auto name = item.names[i].retainCharacters ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.");
            api.download (item.urls[i], folder.getChildFile (name.isEmpty() ? juce::String ("x") : name.substring (0, 80)),
                          error, [&] (float p) { setProgress ((i + p) / (float) n * 0.9f); });
        }
        // доли и темп: сайт считает их при первом запросе -- спрашиваем, пока не готово
        juce::var analysis;
        for (int attempt = 0; attempt < 20 && error.isEmpty(); ++attempt)
        {
            juce::String soft;
            analysis = api.get (item.analysisPath, soft);
            if (analysis.isObject() && ! (bool) analysis["pending"])
                break;
            analysis = juce::var();
            juce::Thread::sleep (2000);
        }
        if (error.isEmpty())
            Store::writeInfo (folder, item, analysis);
        juce::MessageManager::callAsync ([safe, key, error, openAfter, analysis] {
            if (safe == nullptr)
                return;
            for (auto& r : safe->rows)
                if (r.key == key)
                    r.progress = -1;
            safe->rebuildRows();
            if (error.isNotEmpty())
            {
                safe->say (error, true);
                return;
            }
            safe->say (analysis.isObject() ? u8 ("Скачано — играет без интернета")
                                           : u8 ("Скачано. Доли для метронома сайт ещё считает — скачайте заново чуть позже"),
                       ! analysis.isObject());
            if (openAfter)
                for (size_t i = 0; i < safe->rows.size(); ++i)
                    if (safe->rows[i].key == key && safe->rows[i].local)
                        safe->open ((int) i);
        });
    });
}

void MainComponent::removeLocal (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) rows.size()) || ! rows[(size_t) index].local)
        return;
    auto row = rows[(size_t) index];
    juce::Component::SafePointer<MainComponent> safe (this);
    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, u8 ("Удалить с компьютера?"),
                                        row.title + " — " + row.setLabel
                                            + u8 (". На сайте песня останется, её можно скачать снова."),
                                        u8 ("Удалить"), u8 ("Отмена"), this,
                                        juce::ModalCallbackFunction::create ([safe, row] (int ok) {
                                            if (safe != nullptr && ok != 0)
                                                safe->removeConfirmed (row.key, row.song);
                                        }));
}

void MainComponent::removeConfirmed (const juce::String& key, const LocalSong& song)
{
    if (key == current)
    {
        engine.unload();
        trackRows.clear();
        current = {};
        songTitle.setText ({}, juce::dontSendNotification);
        resized();
    }
    store.removeSong (song);
    rebuildRows();
}

// ---------------------------------------------------------------- мультитрек

void MainComponent::open (int index)
{
    auto& row = rows[(size_t) index];
    LocalSong song;
    if (! Store::readSong (row.song.folder, song))
    {
        say (u8 ("Файлы песни не нашлись — скачайте её заново"), true);
        return;
    }
    juce::String error;
    trackRows.clear();
    if (! engine.load (song, error))
    {
        say (error.isNotEmpty() ? error : u8 ("Не получилось открыть песню"), true);
        return;
    }
    current = song.key();
    songTitle.setText (song.title + " — " + song.setLabel
                           + (song.bpm > 0 ? "   " + juce::String (song.bpm, 0) + " BPM" : juce::String()),
                       juce::dontSendNotification);
    auto outs = juce::StringArray::fromTokens (settings().getValue ("outs/" + current), ",", "");
    auto pairs = engine.pairNames();
    for (size_t i = 0; i < engine.tracks().size(); ++i)
    {
        auto& t = *engine.tracks()[i];
        t.outPair = juce::jlimit (0, pairs.size() - 1, outs[(int) i].getIntValue());
        auto row2 = std::make_unique<TrackRow> (t, pairs, [this] { saveOuts(); });
        trackHolder.addAndMakeVisible (*row2);
        trackRows.push_back (std::move (row2));
    }
    posSlider.setRange (0.0, juce::jmax (1.0, engine.length()), 0.01);
    resized();
    say (error.isNotEmpty() ? error : u8 ("Готово. Пробел — играть/стоп."), error.isNotEmpty());
    rebuildRows();
    grabKeyboardFocus();
}

void MainComponent::saveOuts()
{
    juce::StringArray outs;
    for (auto& t : engine.tracks())
        outs.add (juce::String (t->outPair.load()));
    settings().setValue ("outs/" + current, outs.joinIntoString (","));
}

void MainComponent::togglePlay()
{
    if (engine.tracks().empty())
    {
        say (u8 ("Сначала откройте песню: двойной щелчок в списке слева"), true);
        return;
    }
    if (engine.isPlaying())
        engine.stop();
    else
        engine.play();
}

void MainComponent::timerCallback()
{
    auto playing = engine.isPlaying();
    playBtn.setButtonText (playing ? u8 ("■  Стоп") : u8 ("▶  Играть"));
    // во время игры ноутбук не засыпает и экран не гаснет
    juce::Desktop::setScreenSaverEnabled (! playing);
    auto pos = engine.position();
    if (! dragging)
        posSlider.setValue (pos, juce::dontSendNotification);
    timeLabel.setText (clock (pos) + " / " + clock (engine.length()), juce::dontSendNotification);
}

// ---------------------------------------------------------------- звуковая карта

void MainComponent::showAudioSettings()
{
    auto* selector = new juce::AudioDeviceSelectorComponent (engine.devices, 0, 0, 2, 32, false, false, true, false);
    selector->setSize (560, 460);
    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (selector);
    o.dialogTitle = u8 ("Звуковая карта и выходы");
    o.dialogBackgroundColour = bg;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = false;
    o.launchAsync();
}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster*)
{
    // выбрали другую карту или выходы -- запомнить и обновить списки выходов
    if (auto xml = engine.devices.createStateXml())
        settings().setValue ("audio", xml.get());
    refreshOutputs();
}

void MainComponent::refreshOutputs()
{
    auto pairs = engine.pairNames();
    metroOut.clear (juce::dontSendNotification);
    for (int i = 0; i < pairs.size(); ++i)
        metroOut.addItem (u8 ("метроном → ") + pairs[i], i + 1);
    metroOut.setSelectedId (juce::jlimit (1, pairs.size(), engine.metroPair.load() + 1), juce::dontSendNotification);
    for (auto& row : trackRows)
        row->setPairs (pairs);
}
