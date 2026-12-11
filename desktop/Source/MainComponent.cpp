#include "MainComponent.h"

using namespace ui;

// Кнопки и ручки не забирают клавиатуру: пробел всегда -- играть/стоп
static void keepKeys (juce::Component& c)
{
    for (auto* child : c.getChildren())
    {
        if (dynamic_cast<juce::Button*> (child) != nullptr || dynamic_cast<juce::Slider*> (child) != nullptr
            || dynamic_cast<juce::ComboBox*> (child) != nullptr)
        {
            child->setMouseClickGrabsKeyboardFocus (false);
            child->setWantsKeyboardFocus (false);
        }
        keepKeys (*child);
    }
}

// ---------------------------------------------------------------- звуковая карта

class AudioPanel : public juce::Component, private juce::ChangeListener
{
public:
    explicit AudioPanel (Engine& e) : engine (e), devices (e.devices)
    {
        for (auto* l : { &typeLabel, &deviceLabel, &rateLabel, &bufferLabel, &testLabel, &note })
        {
            l->setColour (juce::Label::textColourId, muted);
            addAndMakeVisible (l);
        }
        typeLabel.setText (u8 ("Драйвер"), juce::dontSendNotification);
        deviceLabel.setText (u8 ("Карта"), juce::dontSendNotification);
        rateLabel.setText (u8 ("Частота"), juce::dontSendNotification);
        bufferLabel.setText (u8 ("Буфер"), juce::dontSendNotification);
        testLabel.setText (u8 ("Проверить выход — три щелчка:"), juce::dontSendNotification);
        note.setJustificationType (juce::Justification::topLeft);
        note.setText (u8 ("Задержка меньше всего с «Windows Audio (Exclusive Mode)» или ASIO, если он есть у карты. "
                          "Щелчки и заикания — увеличьте буфер. Все выходы карты включаются сами: "
                          "выход для метронома и каждой дорожки выбирается в окне программы."),
                      juce::dontSendNotification);
        for (auto* c : { &typeBox, &deviceBox, &rateBox, &bufferBox })
            addAndMakeVisible (c);
        typeBox.onChange = [this] {
            auto& types = devices.getAvailableDeviceTypes();
            auto i = typeBox.getSelectedId() - 1;
            if (juce::isPositiveAndBelow (i, types.size()))
                devices.setCurrentAudioDeviceType (types[i]->getTypeName(), true);
        };
        deviceBox.onChange = [this] {
            auto setup = devices.getAudioDeviceSetup();
            setup.outputDeviceName = deviceBox.getText();
            setup.inputDeviceName = {};
            setup.useDefaultOutputChannels = true;
            apply (setup);
        };
        rateBox.onChange = [this] {
            auto setup = devices.getAudioDeviceSetup();
            setup.sampleRate = rateBox.getSelectedId();
            apply (setup);
        };
        bufferBox.onChange = [this] {
            auto setup = devices.getAudioDeviceSetup();
            setup.bufferSize = bufferBox.getSelectedId();
            apply (setup);
        };
        addAndMakeVisible (tests);
        devices.addChangeListener (this);
        refresh();
        setSize (560, 460);
    }

    ~AudioPanel() override { devices.removeChangeListener (this); }

    void resized() override
    {
        auto r = getLocalBounds().reduced (18);
        std::pair<juce::Label*, juce::ComboBox*> pairs[] = { { &typeLabel, &typeBox }, { &deviceLabel, &deviceBox },
                                                             { &rateLabel, &rateBox }, { &bufferLabel, &bufferBox } };
        for (auto [label, box] : pairs)
        {
            auto row = r.removeFromTop (30);
            label->setBounds (row.removeFromLeft (90));
            box->setBounds (row);
            r.removeFromTop (8);
        }
        r.removeFromTop (6);
        testLabel.setBounds (r.removeFromTop (24));
        auto t = r.removeFromTop (juce::jmin (150, 34 * ((testButtons.size() + 5) / 6)));
        tests.setBounds (t);
        int x = 0, y = 0;
        for (auto* b : testButtons)
        {
            if (x + 80 > t.getWidth())
            {
                x = 0;
                y += 34;
            }
            b->setBounds (x, y, 76, 30);
            x += 80;
        }
        r.removeFromTop (10);
        note.setBounds (r);
    }

private:
    Engine& engine;
    juce::AudioDeviceManager& devices;
    juce::Label typeLabel, deviceLabel, rateLabel, bufferLabel, testLabel, note;
    juce::ComboBox typeBox, deviceBox, rateBox, bufferBox;
    juce::Component tests;
    juce::OwnedArray<juce::TextButton> testButtons;

    void apply (juce::AudioDeviceManager::AudioDeviceSetup setup)
    {
        auto err = devices.setAudioDeviceSetup (setup, true);
        if (err.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, u8 ("Звуковая карта"), err);
    }

    void changeListenerCallback (juce::ChangeBroadcaster*) override { refresh(); }

    void refresh()
    {
        auto& types = devices.getAvailableDeviceTypes();
        typeBox.clear (juce::dontSendNotification);
        for (int i = 0; i < types.size(); ++i)
        {
            typeBox.addItem (types[i]->getTypeName(), i + 1);
            if (types[i]->getTypeName() == devices.getCurrentAudioDeviceType())
                typeBox.setSelectedId (i + 1, juce::dontSendNotification);
        }
        deviceBox.clear (juce::dontSendNotification);
        auto* type = devices.getCurrentDeviceTypeObject();
        auto* device = devices.getCurrentAudioDevice();
        if (type != nullptr)
        {
            type->scanForDevices();
            auto names = type->getDeviceNames (false);
            for (int i = 0; i < names.size(); ++i)
            {
                deviceBox.addItem (names[i], i + 1);
                if (device != nullptr && names[i] == device->getName())
                    deviceBox.setSelectedId (i + 1, juce::dontSendNotification);
            }
        }
        rateBox.clear (juce::dontSendNotification);
        bufferBox.clear (juce::dontSendNotification);
        testButtons.clear();
        if (device != nullptr)
        {
            testLabel.setText (u8 ("Проверить выход — три щелчка:"), juce::dontSendNotification);
            for (auto rate : device->getAvailableSampleRates())
                rateBox.addItem (juce::String ((int) rate) + u8 (" Гц"), (int) rate);
            rateBox.setSelectedId ((int) device->getCurrentSampleRate(), juce::dontSendNotification);
            auto rate = device->getCurrentSampleRate();
            for (auto size : device->getAvailableBufferSizes())
                bufferBox.addItem (juce::String (size) + u8 (" сэмплов — ") + juce::String (size * 1000.0 / rate, 1) + u8 (" мс"), size);
            bufferBox.setSelectedId (device->getCurrentBufferSizeSamples(), juce::dontSendNotification);
            auto n = engine.outputCount();
            std::vector<Route> routes;
            for (int c = 0; c + 1 < n; c += 2)
                routes.push_back ({ c, true });
            for (int c = 0; c < n; ++c)
                routes.push_back ({ c, false });
            for (auto r : routes)
            {
                auto* b = testButtons.add (new juce::TextButton (r.text()));
                b->setTooltip (u8 ("Три щелчка на выход ") + r.text());
                b->onClick = [this, r] { engine.testRoute (r); };
                tests.addAndMakeVisible (b);
            }
        }
        else
            testLabel.setText (u8 ("Карта не запустилась — выберите другую или другой драйвер"), juce::dontSendNotification);
        resized();
    }
};

// ---------------------------------------------------------------- окно

MainComponent::MainComponent()
{
    setLookAndFeel (&look);
    juce::LookAndFeel::setDefaultLookAndFeel (&look);
    juce::PropertiesFile::Options o;
    o.applicationName = "NASLUX Stage";
    o.filenameSuffix = ".settings";
    o.folderName = "NASLUX Stage";
    o.osxLibrarySubFolder = "Application Support";
    props.setStorageParameters (o);

    api.token = store.loadToken();
    auto saved = settings().getXmlValue ("audio");
    auto err = engine.devices.initialise (0, 64, saved.get(), true);
    if (err.isNotEmpty())
        say (u8 ("Звук: ") + err, true);
    engine.devices.addChangeListener (this);
    ensureAllOutputs();

    auto label = [] (juce::Label& l, float size, juce::Colour c, bool bold = false) {
        l.setFont (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain));
        l.setColour (juce::Label::textColourId, c);
    };
    logo.setText ("NASLUX Stage", juce::dontSendNotification);
    label (logo, 19.0f, accent, true);
    label (songTitle, 17.0f, text, true);
    label (setPos, 13.0f, muted);
    label (timeLabel, 26.0f, text, true);
    label (barLabel, 14.0f, muted);
    label (chordNow, 30.0f, accent, true);
    label (chordNext, 17.0f, muted);
    label (status, 13.5f, muted);
    label (metroLabel, 13.0f, muted);
    label (masterLabel, 13.0f, muted);
    timeLabel.setJustificationType (juce::Justification::centred);
    barLabel.setJustificationType (juce::Justification::centred);
    chordNow.setJustificationType (juce::Justification::centredRight);
    chordNow.setTooltip (u8 ("Аккорд сейчас"));
    chordNext.setTooltip (u8 ("Следующий аккорд"));
    metroLabel.setText (u8 ("щелчки"), juce::dontSendNotification);
    masterLabel.setText (u8 ("музыка"), juce::dontSendNotification);
    masterLabel.setJustificationType (juce::Justification::centredLeft);

    // верх
    accountBtn.onClick = [this] { connect(); };
    audioBtn.setButtonText (u8 ("Звуковая карта…"));
    audioBtn.onClick = [this] { showAudioSettings(); };
    hideLibBtn.setButtonText (u8 ("☰"));
    hideLibBtn.setTooltip (u8 ("Спрятать или показать список песен (больше места дорожкам)"));
    hideLibBtn.onClick = [this] { libraryShown = ! libraryShown; resized(); };

    // транспорт
    toStartBtn.setButtonText (u8 ("⏮"));
    toStartBtn.setTooltip (u8 ("В начало (или в начало петли) — Home"));
    toStartBtn.onClick = [this] {
        engine.setPosition (engine.loopOn ? engine.loopStart() : 0.0);
    };
    playBtn.setButtonText (u8 ("▶"));
    playBtn.setTooltip (u8 ("Играть / пауза — пробел"));
    playBtn.setColour (juce::TextButton::buttonColourId, accent);
    playBtn.setColour (juce::TextButton::textColourOffId, juce::Colour (0xff2a1800));
    playBtn.onClick = [this] { togglePlay(); };
    stopBtn.setButtonText (u8 ("■"));
    stopBtn.setTooltip (u8 ("Стоп и в начало — Enter"));
    stopBtn.onClick = [this] { stopToStart(); };
    loopBtn.setButtonText (u8 ("⟲ Петля"));
    loopBtn.setClickingTogglesState (true);
    loopBtn.setTooltip (u8 ("Повторять кусок — L. Кусок задаётся протяжкой по линейке тактов"));
    loopBtn.onClick = [this] { toggleLoop(); };
    tempoBtn.setTooltip (u8 ("Темп и такт для метронома: поправить, если сайт ошибся, или задать своим файлам"));
    tempoBtn.onClick = [this] { showTempo(); };
    prevBtn.setButtonText (u8 ("◀ Пред."));
    nextBtn.setButtonText (u8 ("След. ▶"));
    prevBtn.setTooltip (u8 ("Предыдущая песня сет-листа — PageUp"));
    nextBtn.setTooltip (u8 ("Следующая песня сет-листа — PageDown"));
    prevBtn.onClick = [this] { stepSetlist (-1); };
    nextBtn.onClick = [this] { stepSetlist (1); };
    masterVol.setSliderStyle (juce::Slider::LinearHorizontal);
    masterVol.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    masterVol.setRange (0.0, 1.5, 0.01);
    masterVol.setDoubleClickReturnValue (true, 1.0);
    masterVol.setPopupDisplayEnabled (true, true, nullptr);
    masterVol.textFromValueFunction = [] (double v) { return v < 0.001 ? u8 ("тишина") : juce::String (juce::Decibels::gainToDecibels (v), 1) + u8 (" дБ"); };
    masterVol.setTooltip (u8 ("Общая громкость музыки (метроном — отдельно)"));
    masterVol.setValue (settings().getDoubleValue ("master", 1.0), juce::dontSendNotification);
    engine.master = (float) masterVol.getValue();
    masterVol.onValueChange = [this] { engine.master = (float) masterVol.getValue(); settings().setValue ("master", masterVol.getValue()); };

    // метроном
    metroBtn.setButtonText (u8 ("Метроном"));
    metroBtn.setClickingTogglesState (true);
    metroBtn.setTooltip (u8 ("Щелчки по долям песни — M"));
    metroBtn.setToggleState (settings().getBoolValue ("metro", false), juce::dontSendNotification);
    engine.metroOn = metroBtn.getToggleState();
    metroBtn.onClick = [this] {
        engine.metroOn = metroBtn.getToggleState();
        settings().setValue ("metro", metroBtn.getToggleState());
        if (metroBtn.getToggleState() && current.isNotEmpty() && ! engine.hasBeats())
            say (u8 ("У этой песни нет долей — задайте темп кнопкой с BPM"), true);
    };
    accentBtn.setButtonText (u8 ("Акцент"));
    accentBtn.setClickingTogglesState (true);
    accentBtn.setTooltip (u8 ("Первая доля такта — выше"));
    accentBtn.setToggleState (settings().getBoolValue ("accent", true), juce::dontSendNotification);
    engine.metroAccent = accentBtn.getToggleState();
    accentBtn.onClick = [this] { engine.metroAccent = accentBtn.getToggleState(); settings().setValue ("accent", accentBtn.getToggleState()); };
    countBox.addItem (u8 ("Без отсчёта"), 1);
    countBox.addItem (u8 ("Отсчёт: 1 такт"), 2);
    countBox.addItem (u8 ("Отсчёт: 2 такта"), 3);
    countBox.setTooltip (u8 ("Щелчки перед музыкой — успеть вступить"));
    countBox.setSelectedId (settings().getIntValue ("countBars", 0) + 1, juce::dontSendNotification);
    engine.countBars = countBox.getSelectedId() - 1;
    countBox.onChange = [this] { engine.countBars = countBox.getSelectedId() - 1; settings().setValue ("countBars", engine.countBars.load()); };
    auto sounds = Engine::soundNames();
    for (int i = 0; i < sounds.size(); ++i)
        soundBox.addItem (sounds[i], i + 1);
    soundBox.setTooltip (u8 ("Звук метронома"));
    soundBox.setSelectedId (settings().getIntValue ("metroSound", 0) + 1, juce::dontSendNotification);
    engine.metroSound = soundBox.getSelectedId() - 1;
    soundBox.onChange = [this] {
        engine.metroSound = soundBox.getSelectedId() - 1;
        settings().setValue ("metroSound", engine.metroSound.load());
        engine.testRoute (engine.metroRoute());
    };
    metroVol.setSliderStyle (juce::Slider::LinearHorizontal);
    metroVol.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    metroVol.setRange (0.0, 1.5, 0.01);
    metroVol.setDoubleClickReturnValue (true, 0.8);
    metroVol.setValue (settings().getDoubleValue ("metroVol", 0.8), juce::dontSendNotification);
    engine.metroGain = (float) metroVol.getValue();
    metroVol.setTooltip (u8 ("Громкость метронома"));
    metroVol.onValueChange = [this] { engine.metroGain = (float) metroVol.getValue(); settings().setValue ("metroVol", metroVol.getValue()); };
    metroOut.setTooltip (u8 ("Куда идёт метроном — например, выходы 3-4 для ушных мониторов"));
    engine.setMetroRoute (Route::fromId (settings().getIntValue ("metroRoute", 1)));
    metroOut.onChange = [this] {
        engine.setMetroRoute (Route::fromId (metroOut.getSelectedId()));
        settings().setValue ("metroRoute", metroOut.getSelectedId());
        engine.testRoute (engine.metroRoute());
        say (u8 ("Метроном → выход ") + engine.metroRoute().text() + u8 (". Три щелчка — проверка, туда ли."));
    };


    for (auto* c : std::initializer_list<juce::Component*> {
             &logo, &songTitle, &setPos, &accountBtn, &audioBtn, &hideLibBtn, &toStartBtn, &playBtn, &stopBtn,
             &loopBtn, &tempoBtn, &prevBtn, &nextBtn, &timeLabel, &barLabel, &chordNow, &chordNext, &masterVol,
             &masterLabel, &metroBtn, &accentBtn, &countBox, &soundBox, &metroOut, &metroVol, &metroLabel, &status,
             &library, &board })
        addAndMakeVisible (c);
    masterLabel.toFront (false);                 // поверх угла мультитрека
    masterVol.toFront (false);

    // песни
    library.onOpen = [this] (const juce::String& id) { open (id); };
    library.onDownload = [this] (const juce::String& id) { download (id, false); };
    library.onRemove = [this] (const juce::String& id) { removeLocal (id); };
    library.onAddToSetlist = [this] (const juce::String& id) { addToSetlist (id); };
    library.onAddToSession = [this] (const juce::String& id) {
        if (auto* e = library.find (id); e != nullptr && e->local)
        {
            LocalSong s;
            if (Store::readSong (e->song.folder, s))
                addLanes (s.tracks);
        }
    };
    library.onSync = [this] { sync(); };
    library.onFavorite = [this] (const juce::String& id, bool on) { setFavorite (id, on); };
    library.onOwnFiles = [this] { ownFiles(); };
    library.onSetlistChanged = [this] { store.saveSetlist (library.setlist); updateTitle(); };
    library.setlist = store.loadSetlist();

    // мультитрек
    board.onStructure = [this] { applyLanes(); };
    board.onParams = [this] (int i) {
        if (juce::isPositiveAndBelow (i, (int) board.lanes.size()))
            engine.setParams (i, board.lanes[(size_t) i]);
        sessionDirty = true;
    };
    board.onSaveOnly = [this] { sessionDirty = true; };
    board.onSay = [this] (const juce::String& t, bool isBad) { say (t, isBad); };
    board.onAddLane = [this] { addLaneMenu(); };
    board.onSeek = [this] (double t) { engine.setPosition (t); };

    refreshOutputs();
    rebuildLibrary();
    library.setConnected (api.token.isNotEmpty());
    updateTitle();
    say (api.token.isEmpty() ? u8 ("Подключите программу к сайту: на naslux.ru Аккаунт → «Подключить программу», затем «Подключить» здесь")
                             : u8 ("Двойной щелчок по варианту песни — открыть (или скачать и открыть). Пробел — играть/пауза."));
    // последняя открытая песня -- сразу открыта (репетиция продолжается)
    if (auto* last = library.find (settings().getValue ("last")); last != nullptr && last->local)
        open (last->id);
    if (api.token.isNotEmpty())
        sync();
    keepKeys (*this);
    setWantsKeyboardFocus (true);
    setSize (1280, 780);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    saveSession();
    pool.removeAllJobs (true, 4000);
    engine.devices.removeChangeListener (this);
    juce::Desktop::setScreenSaverEnabled (true);
    juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
    setLookAndFeel (nullptr);
}

void MainComponent::say (const juce::String& t, bool isBad)
{
    status.setText (t, juce::dontSendNotification);
    status.setColour (juce::Label::textColourId, isBad ? bad : muted);
}

void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (bg);
    auto r = getLocalBounds().reduced (12).withTrimmedTop (46).withTrimmedBottom (30);
    if (libraryShown)
        r.removeFromLeft (libraryWidth() + 12);
    g.setColour (panel);
    g.fillRoundedRectangle (r.removeFromTop (112).toFloat(), 10.0f);
}

void MainComponent::resized()
{
    auto r = getLocalBounds().reduced (12);
    auto top = r.removeFromTop (36);
    hideLibBtn.setBounds (top.removeFromLeft (36).reduced (2));
    top.removeFromLeft (8);
    logo.setBounds (top.removeFromLeft (150));
    accountBtn.setBounds (top.removeFromRight (130).reduced (3));
    audioBtn.setBounds (top.removeFromRight (160).reduced (3));
    top.removeFromRight (12);
    nextBtn.setBounds (top.removeFromRight (84).reduced (2, 3));
    prevBtn.setBounds (top.removeFromRight (84).reduced (2, 3));
    setPos.setBounds (top.removeFromRight (130));
    setPos.setJustificationType (juce::Justification::centredRight);
    songTitle.setBounds (top);
    r.removeFromTop (10);

    auto bottom = r.removeFromBottom (26);
    status.setBounds (bottom);
    r.removeFromBottom (4);

    library.setVisible (libraryShown);
    if (libraryShown)
    {
        library.setBounds (r.removeFromLeft (libraryWidth()));
        r.removeFromLeft (12);
    }

    auto transport = r.removeFromTop (112).reduced (12, 10);
    auto row1 = transport.removeFromTop (48);
    toStartBtn.setBounds (row1.removeFromLeft (44).reduced (2));
    playBtn.setBounds (row1.removeFromLeft (68).reduced (2));
    stopBtn.setBounds (row1.removeFromLeft (44).reduced (2));
    row1.removeFromLeft (8);
    loopBtn.setBounds (row1.removeFromLeft (92).reduced (2, 6));
    row1.removeFromLeft (8);
    auto timeBox = row1.removeFromLeft (170);
    timeLabel.setBounds (timeBox.removeFromTop (30));
    barLabel.setBounds (timeBox);
    tempoBtn.setBounds (row1.removeFromRight (120).reduced (2, 6));
    row1.removeFromRight (10);
    auto chords = row1;
    chordNow.setBounds (chords.removeFromLeft (juce::jmin (120, chords.getWidth() / 2)));
    chordNext.setBounds (chords.withTrimmedLeft (8));

    transport.removeFromTop (8);
    auto row2 = transport;
    metroBtn.setBounds (row2.removeFromLeft (96).reduced (2));
    countBox.setBounds (row2.removeFromLeft (136).reduced (2));
    soundBox.setBounds (row2.removeFromLeft (98).reduced (2));
    metroOut.setBounds (row2.removeFromLeft (166).reduced (2));
    accentBtn.setBounds (row2.removeFromLeft (74).reduced (2));
    metroLabel.setBounds (row2.removeFromLeft (58).withTrimmedLeft (4));
    metroVol.setBounds (row2.removeFromLeft (juce::jmin (150, row2.getWidth())).reduced (4, 0));

    r.removeFromTop (10);
    board.setBounds (r);
    // общая громкость музыки -- в углу над дорожками
    masterLabel.setBounds (r.getX() + 8, r.getY() + 10, 56, 26);
    masterVol.setBounds (r.getX() + 64, r.getY() + 10, Board::headerWidth - 64 - 90, 26);
    accountBtn.setButtonText (api.token.isEmpty() ? u8 ("Подключить") : u8 ("Отключить"));
}

bool MainComponent::keyPressed (const juce::KeyPress& key)
{
    auto code = key.getKeyCode();
    auto ctrl = key.getModifiers().isCommandDown();
    auto ch = key.getTextCharacter();
    auto is = [code, ch] (char latin, juce::juce_wchar ru) {
        return code == latin || code == juce::CharacterFunctions::toLowerCase ((juce::juce_wchar) latin) || ch == ru
               || ch == juce::CharacterFunctions::toUpperCase (ru);
    };
    if (ctrl && is ('Z', U'я'))
        key.getModifiers().isShiftDown() ? board.redo() : board.undo();
    else if (ctrl && is ('Y', U'н'))
        board.redo();
    else if (ctrl && is ('C', U'с'))
        board.copy();
    else if (ctrl && is ('X', U'ч'))
        board.cutOut();
    else if (ctrl && is ('V', U'м'))
        board.paste();
    else if (ctrl && is ('D', U'в'))
        board.duplicate();
    else if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey)
        board.deleteSelected();
    else if (code == juce::KeyPress::escapeKey)
        board.deselect();
    else if (! ctrl && is ('S', U'ы'))
        board.split();
    else if (code == juce::KeyPress::spaceKey)
        togglePlay();
    else if (code == juce::KeyPress::homeKey)
        engine.setPosition (engine.loopOn ? engine.loopStart() : 0.0);
    else if (code == juce::KeyPress::returnKey)
        stopToStart();
    else if (code == juce::KeyPress::leftKey)
        jumpBars (-1);
    else if (code == juce::KeyPress::rightKey)
        jumpBars (1);
    else if (code == juce::KeyPress::pageDownKey)
        stepSetlist (1);
    else if (code == juce::KeyPress::pageUpKey)
        stepSetlist (-1);
    else if (key.getTextCharacter() == 'l' || key.getTextCharacter() == 'L' || key.getTextCharacter() == U'д' || key.getTextCharacter() == U'Д')
    {
        loopBtn.setToggleState (! loopBtn.getToggleState(), juce::dontSendNotification);
        toggleLoop();
    }
    else if (key.getTextCharacter() == 'm' || key.getTextCharacter() == 'M' || key.getTextCharacter() == U'ь' || key.getTextCharacter() == U'Ь')
        metroBtn.triggerClick();
    else if (key.getModifiers().isCtrlDown() && (code == '=' || code == '+'))
        board.zoom (0.5);
    else if (key.getModifiers().isCtrlDown() && code == '-')
        board.zoom (2.0);
    else if (key.getModifiers().isCtrlDown() && code == '0')
        board.zoomAll();
    else
        return false;
    return true;
}

// ---------------------------------------------------------------- список песен

void MainComponent::rebuildLibrary()
{
    std::map<juce::String, float> progress;
    for (auto& s : library.songs())
        for (auto& e : s.sets)
            if (e.progress >= 0)
                progress[e.id] = e.progress;

    std::vector<SongEntry> songs;
    std::map<juce::String, size_t> byId;
    auto data = juce::JSON::parse (store.root.getChildFile ("library.json"));
    auto favs = store.loadFavorites();           // избранное своих песен (сайт о них не знает)
    for (auto& r : Store::parseLibrary (data))
    {
        SongEntry s;
        s.id = r.id;
        s.title = r.title;
        s.key = r.key;
        s.at = r.at;
        s.bpm = r.bpm;
        s.fav = r.fav;
        for (auto& item : r.sets)
        {
            SetEntry e;
            e.id = item.id();
            e.label = item.setLabel;
            e.title = item.title;
            e.kind = item.kind;
            e.remote = true;
            e.item = item;
            s.sets.push_back (e);
        }
        byId[s.id] = songs.size();
        songs.push_back (s);
    }
    for (auto& local : store.localSongs())
    {
        auto it = byId.find (local.songId);
        if (it == byId.end())
        {
            // своя песня или уже удалена на сайте -- всё равно играет
            SongEntry s;
            s.id = local.songId;
            s.title = local.title;
            s.key = local.key;
            s.at = local.at;
            s.bpm = local.bpm;
            s.fav = favs.contains (s.id);
            byId[s.id] = songs.size();
            songs.push_back (s);
            it = byId.find (local.songId);
        }
        auto& s = songs[it->second];
        auto found = std::find_if (s.sets.begin(), s.sets.end(), [&local] (auto& e) { return e.id == local.id(); });
        if (found == s.sets.end())
        {
            SetEntry e;
            e.id = local.id();
            e.label = local.setLabel;
            e.title = local.title;
            e.kind = local.own ? 3 : 1;
            s.sets.push_back (e);
            found = s.sets.end() - 1;
        }
        found->local = true;
        found->song = local;
        if (s.bpm <= 0)
            s.bpm = local.bpm;
    }
    for (auto& s : songs)
        for (auto& e : s.sets)
            if (progress.count (e.id))
                e.progress = progress[e.id];
    std::stable_sort (songs.begin(), songs.end(), [] (auto& a, auto& b) { return a.at > b.at; });
    library.setSongs (std::move (songs));
    library.setPlaylists (Store::parsePlaylists (data));
    library.setCurrent (current);
    updateTitle();
}

// ---------------------------------------------------------------- сайт

void MainComponent::connect()
{
    if (api.token.isNotEmpty())
    {
        juce::Component::SafePointer<MainComponent> safe (this);
        juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, u8 ("Отключить программу от сайта?"),
                                            u8 ("Скачанные песни останутся и будут играть. Чтобы снова брать треки с сайта, понадобится новый код."),
                                            u8 ("Отключить"), u8 ("Отмена"), this,
                                            juce::ModalCallbackFunction::create ([safe] (int ok) {
                                                if (safe == nullptr || ok == 0)
                                                    return;
                                                safe->api.token = {};
                                                safe->store.saveToken ({});
                                                safe->library.setConnected (false);
                                                safe->say (u8 ("Программа отключена от сайта"));
                                                safe->resized();
                                            }));
        return;
    }
    auto* w = new juce::AlertWindow (u8 ("Подключить к сайту"),
                                     u8 ("На naslux.ru: Аккаунт → «Подключить программу». Введите код оттуда (действует 10 минут):"),
                                     juce::MessageBoxIconType::NoIcon);
    w->addTextEditor ("code", {}, u8 ("Код"));
    w->addButton (u8 ("Подключить"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (u8 ("Отмена"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    juce::Component::SafePointer<MainComponent> safe (this);
    w->enterModalState (true, juce::ModalCallbackFunction::create ([safe, w] (int result) {
        auto code = w->getTextEditorContents ("code").trim();
        if (safe == nullptr || result != 1 || code.isEmpty())
            return;
        safe->say (u8 ("Подключаемся…"));
        auto* self = safe.getComponent();
        self->pool.addJob ([safe, code, self] {
            juce::String error;
            auto token = self->api.login (code, error);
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
                safe->library.setConnected (true);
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
        auto data = api.get ("/api/app/library", error, &code);
        juce::MessageManager::callAsync ([safe, data, error, code] {
            if (safe == nullptr)
                return;
            if (! data.isObject())
            {
                safe->say (code == 401 ? u8 ("Программу отключили на сайте — подключите заново")
                                       : error + u8 (" — играют скачанные песни"), true);
                if (code == 401)
                {
                    safe->api.token = {};
                    safe->store.saveToken ({});
                    safe->library.setConnected (false);
                    safe->resized();
                }
                return;
            }
            safe->store.root.getChildFile ("library.json").replaceWithText (juce::JSON::toString (data));
            safe->rebuildLibrary();
            auto n = data["songs"].getArray() != nullptr ? data["songs"].getArray()->size() : 0;
            safe->say (u8 ("С сайта: ") + juce::String (n) + u8 (" треков. Нажмите на песню — под ней её варианты; двойной щелчок — открыть."));
        });
    });
}

void MainComponent::setFavorite (const juce::String& songId, bool on)
{
    auto& songs = library.songs();
    auto it = std::find_if (songs.begin(), songs.end(), [&songId] (auto& s) { return s.id == songId; });
    if (it == songs.end())
        return;
    auto remote = std::any_of (it->sets.begin(), it->sets.end(), [] (auto& e) { return e.remote; });
    if (! remote)
    {
        // своя песня -- избранное хранится в программе
        auto favs = store.loadFavorites();
        if (on)
            favs.addIfNotAlreadyThere (songId);
        else
            favs.removeString (songId);
        store.saveFavorites (favs);
        rebuildLibrary();
        return;
    }
    // песня с сайта -- звёздочка ставится на сайте (видна и там, и тут)
    juce::Component::SafePointer<MainComponent> safe (this);
    pool.addJob ([safe, this, songId, on] {
        juce::String error;
        juce::StringPairArray form;
        form.set ("on", on ? "true" : "false");
        auto answer = api.post ("/api/job/" + songId + "/favorite", form, error);
        juce::MessageManager::callAsync ([safe, songId, on, answer, error] {
            if (safe == nullptr)
                return;
            if (! answer.isObject())
            {
                safe->say (u8 ("Избранное хранится на сайте, а он сейчас недоступен: ") + error, true);
                return;
            }
            // в сохранённом списке -- тоже, чтобы без интернета было видно
            auto file = safe->store.root.getChildFile ("library.json");
            auto data = juce::JSON::parse (file);
            if (auto* list = data["songs"].getArray())
                for (auto& item : *list)
                    if (item["id"].toString() == songId)
                        if (auto* obj = item.getDynamicObject())
                            obj->setProperty ("fav", (bool) answer.getProperty ("fav", on));
            file.replaceWithText (juce::JSON::toString (data));
            safe->rebuildLibrary();
            safe->say (on ? u8 ("★ В избранном — и на сайте тоже") : u8 ("Убрано из избранного"));
        });
    });
}

void MainComponent::download (const juce::String& id, bool openAfter)
{
    auto* entry = library.find (id);
    if (entry == nullptr || ! entry->remote || entry->progress >= 0)
        return;
    if (api.token.isEmpty())
    {
        connect();
        return;
    }
    auto item = entry->item;
    double songAt = 0;
    for (auto& s : library.songs())
        if (s.id == item.songId)
            songAt = s.at;
    library.setProgress (id, 0);
    say (u8 ("Скачиваем «") + item.title + u8 ("» — ") + item.setLabel + u8 ("…"));
    auto folder = store.folderFor (item);
    juce::Component::SafePointer<MainComponent> safe (this);
    auto setProgress = [safe, id] (float p) {
        juce::MessageManager::callAsync ([safe, id, p] {
            if (safe != nullptr)
                safe->library.setProgress (id, p);
        });
    };
    pool.addJob ([safe, item, folder, id, openAfter, setProgress, songAt, this] {
        juce::String error;
        folder.createDirectory();
        auto n = item.urls.size();
        for (int i = 0; i < n && error.isEmpty(); ++i)
        {
            auto name = item.names[i].retainCharacters ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.");
            api.download (item.urls[i], folder.getChildFile (name.isEmpty() ? juce::String ("x") : name.substring (0, 80)),
                          error, [&] (float p) { setProgress ((i + p) / (float) n * 0.9f); });
        }
        // доли, темп и аккорды: сайт считает их при первом запросе -- спрашиваем, пока не готово
        juce::var analysis;
        for (int attempt = 0; attempt < 30 && error.isEmpty(); ++attempt)
        {
            juce::String soft;
            analysis = api.get (item.analysisPath, soft);
            if (analysis.isObject() && ! (bool) analysis["pending"])
                break;
            analysis = juce::var();
            juce::Thread::sleep (2000);
        }
        if (error.isEmpty())
            Store::writeInfo (folder, item, songAt, analysis);
        juce::MessageManager::callAsync ([safe, id, error, openAfter, analysis] {
            if (safe == nullptr)
                return;
            safe->library.setProgress (id, -1);
            safe->rebuildLibrary();
            if (error.isNotEmpty())
            {
                safe->say (error, true);
                return;
            }
            safe->say (analysis.isObject() ? u8 ("Скачано — играет без интернета")
                                           : u8 ("Скачано. Доли и аккорды сайт ещё считает — скачайте заново чуть позже или задайте темп сами"),
                       ! analysis.isObject());
            if (openAfter)
                safe->open (id);
        });
    });
}

void MainComponent::removeLocal (const juce::String& id)
{
    auto* e = library.find (id);
    if (e == nullptr || ! e->local)
        return;
    juce::Component::SafePointer<MainComponent> safe (this);
    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, u8 ("Удалить с компьютера?"),
                                        e->title + u8 (" — ") + e->label
                                            + (e->remote ? u8 (".\nНа сайте песня останется, её можно скачать снова.")
                                                         : u8 (".\nЭто свои файлы — копии внутри программы удалятся, ваши исходные файлы останутся.")),
                                        u8 ("Удалить"), u8 ("Отмена"), this,
                                        juce::ModalCallbackFunction::create ([safe, id] (int ok) {
                                            if (safe != nullptr && ok != 0)
                                                safe->removeConfirmed (id);
                                        }));
}

void MainComponent::removeConfirmed (const juce::String& id)
{
    auto* e = library.find (id);
    if (e == nullptr)
        return;
    if (id == current)
    {
        engine.unload();
        board.setSong (nullptr);
        board.setLanes ({});
        current = {};
        song = {};
    }
    store.removeSong (e->song);
    rebuildLibrary();
    say (u8 ("Удалено с компьютера"));
}

void MainComponent::addToSetlist (const juce::String& id)
{
    if (! library.setlist.contains (id))
        library.setlist.add (id);
    store.saveSetlist (library.setlist);
    library.refresh();
    updateTitle();
    say (u8 ("В сет-листе ") + juce::String (library.setlist.size()) + u8 (" песен. PageDown — следующая."));
}

void MainComponent::stepSetlist (int delta)
{
    auto& list = library.setlist;
    if (list.isEmpty())
    {
        say (u8 ("Сет-лист пуст — добавьте песни: правый щелчок по песне → «В сет-лист»"), true);
        return;
    }
    auto i = list.indexOf (current);
    auto next = i < 0 ? 0 : i + delta;
    if (! juce::isPositiveAndBelow (next, list.size()))
    {
        say (delta > 0 ? u8 ("Это последняя песня сет-листа") : u8 ("Это первая песня сет-листа"));
        return;
    }
    open (list[next]);
}

void MainComponent::ownFiles()
{
    chooser = std::make_unique<juce::FileChooser> (u8 ("Файлы песни — каждый станет дорожкой"), juce::File(),
                                                   engine.formats.getWildcardForAllFormats());
    juce::Component::SafePointer<MainComponent> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::canSelectMultipleItems,
                          [safe] (const juce::FileChooser& fc) {
                              if (safe == nullptr || fc.getResults().isEmpty())
                                  return;
                              LocalSong s;
                              juce::String error;
                              if (! safe->store.makeOwnSong (fc.getResults(), s, error))
                              {
                                  safe->say (error.isNotEmpty() ? error : u8 ("Файлы не открылись"), true);
                                  return;
                              }
                              safe->rebuildLibrary();
                              safe->open (s.id());
                              safe->say (u8 ("Своя песня готова. Для метронома задайте темп — кнопка «темп» вверху."));
                          });
}

// ---------------------------------------------------------------- мультитрек

void MainComponent::open (const juce::String& id)
{
    auto* e = library.find (id);
    if (e == nullptr)
    {
        say (u8 ("Этой песни больше нет — ни на компьютере, ни на сайте"), true);
        return;
    }
    if (! e->local)
    {
        download (id, true);
        return;
    }
    saveSession();
    LocalSong s;
    if (! Store::readSong (e->song.folder, s))
    {
        say (u8 ("Файлы песни не нашлись — скачайте её заново"), true);
        return;
    }
    engine.pause();
    song = s;
    current = id;
    settings().setValue ("last", id);
    juce::String error;
    if (! engine.load (Store::loadSession (song), song.beats, song.downbeats, error) && error.isEmpty())
        error = u8 ("В песне не осталось дорожек — «+ Добавить дорожку» или «Вернуть дорожки как скачаны»");
    board.setSong (&song);
    board.setLanes (engine.lanes());
    board.setRegion (0, 0);
    keepKeys (board);
    loopBtn.setToggleState (false, juce::dontSendNotification);
    library.setCurrent (current);
    updateTitle();
    say (error.isNotEmpty() ? error : u8 ("Готово. Пробел — играть/пауза, ← → — по тактам, протяжка по линейке — петля."),
         error.isNotEmpty());
    grabKeyboardFocus();
}

void MainComponent::updateTitle()
{
    songTitle.setText (current.isEmpty() ? u8 ("Откройте песню: двойной щелчок слева") : song.title + u8 ("  ·  ") + song.setLabel,
                       juce::dontSendNotification);
    auto i = library.setlist.indexOf (current);
    setPos.setText (i >= 0 ? u8 ("сет-лист: ") + juce::String (i + 1) + u8 (" из ") + juce::String (library.setlist.size())
                           : juce::String(),
                    juce::dontSendNotification);
    prevBtn.setEnabled (! library.setlist.isEmpty());
    nextBtn.setEnabled (! library.setlist.isEmpty());
    juce::String tempo = song.bpm > 0 ? juce::String (song.bpm, std::abs (song.bpm - std::round (song.bpm)) < 0.05 ? 0 : 1) + " BPM" : u8 ("темп?");
    if (song.key.isNotEmpty())
        tempo << u8 (" · ") << song.key;
    tempoBtn.setButtonText (current.isEmpty() ? u8 ("темп") : tempo);
    tempoBtn.setEnabled (current.isNotEmpty());
}

void MainComponent::saveSession()
{
    if (current.isEmpty() || song.folder == juce::File())
        return;
    Store::saveSession (song, board.lanes);
    sessionDirty = false;
}

void MainComponent::applyLanes()
{
    // правка на доске -> звук (только то, что поменялось) -> диск
    juce::String error;
    engine.update (board.lanes, error);
    board.lanes = engine.lanes();
    keepKeys (board);
    sessionDirty = true;
    if (error.isNotEmpty())
        say (error, true);
}

void MainComponent::addLaneMenu()
{
    if (current.isEmpty())
    {
        say (u8 ("Сначала откройте песню"), true);
        return;
    }
    juce::PopupMenu m;
    m.addItem (u8 ("Файл с компьютера…"), [this] { addFiles(); });
    auto setMenu = [this] (const SetEntry& e) {
        juce::PopupMenu sub;
        LocalSong s;
        if (! Store::readSong (e.song.folder, s))
            return sub;
        sub.addItem (u8 ("Все дорожки (") + juce::String (s.tracks.size()) + ")", [this, s] { addLanes (s.tracks); });
        sub.addSeparator();
        for (auto& t : s.tracks)
            sub.addItem (t.label, [this, t] { addLanes ({ t }); });
        return sub;
    };
    juce::PopupMenu same, other;
    for (auto& s : library.songs())
        for (auto& e : s.sets)
            if (e.local && e.id != current)
                (s.id == song.songId ? same : other).addSubMenu ((s.id == song.songId ? juce::String() : s.title + u8 (" — ")) + e.label, setMenu (e));
    if (same.getNumItems() > 0)
    {
        m.addSeparator();
        m.addSectionHeader (u8 ("Из этой же песни"));
        for (juce::PopupMenu::MenuItemIterator it (same); it.next();)
            m.addItem (it.getItem());
    }
    if (other.getNumItems() > 0)
        m.addSubMenu (u8 ("Из другой скачанной песни"), other);
    m.addSeparator();
    m.addItem (u8 ("Вернуть дорожки как скачаны"), [this] { resetLanes(); });
    m.showMenuAsync (juce::PopupMenu::Options().withMousePosition());
}

void MainComponent::addLanes (const std::vector<Lane>& lanes)
{
    if (current.isEmpty())
        return;
    std::vector<Lane> fresh;
    for (auto lane : lanes)
    {
        // дорожка уже есть -- второй раз не добавляем
        auto& have = board.lanes;
        if (std::any_of (have.begin(), have.end(), [&lane] (auto& l) { return l.file == lane.file; }))
            continue;
        lane.uid = Lane::newUid();
        lane.clips.clear();
        lane.out = Route { 0, engine.outputCount() > 1 };
        fresh.push_back (lane);
    }
    if (fresh.empty())
    {
        say (u8 ("Эти дорожки уже есть в песне"));
        return;
    }
    auto n = (int) fresh.size();
    board.edit ([fresh] (std::vector<Lane>& l) { l.insert (l.end(), fresh.begin(), fresh.end()); },
                u8 ("Добавлено дорожек: ") + juce::String (n) + u8 (". Убрать — ↶ (Ctrl+Z)"));
}

void MainComponent::addFiles()
{
    chooser = std::make_unique<juce::FileChooser> (u8 ("Добавить дорожки"), juce::File(), engine.formats.getWildcardForAllFormats());
    juce::Component::SafePointer<MainComponent> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::canSelectMultipleItems,
                          [safe] (const juce::FileChooser& fc) {
                              if (safe == nullptr)
                                  return;
                              std::vector<Lane> lanes;
                              for (auto& f : fc.getResults())
                              {
                                  // копия -- рядом с песней: флешку можно вынуть
                                  auto copy = Store::copyIn (safe->song, f);
                                  if (copy == juce::File())
                                      continue;
                                  Lane l;
                                  l.label = f.getFileNameWithoutExtension();
                                  l.file = copy;
                                  lanes.push_back (l);
                              }
                              if (! lanes.empty())
                                  safe->addLanes (lanes);
                          });
}

void MainComponent::resetLanes()
{
    LocalSong s;
    if (! Store::readSong (song.folder, s))
        return;
    auto tracks = s.tracks;
    board.edit ([tracks] (std::vector<Lane>& l) { l = tracks; }, u8 ("Дорожки — как скачаны. Вернуть правку — ↶ (Ctrl+Z)"));
}

void MainComponent::togglePlay()
{
    if (engine.tracks().empty())
    {
        say (u8 ("Сначала откройте песню: двойной щелчок слева"), true);
        return;
    }
    if (engine.isPlaying())
        engine.pause();
    else
        engine.play();
}

void MainComponent::stopToStart()
{
    engine.pause();
    engine.setPosition (engine.loopOn ? engine.loopStart() : 0.0);
}

void MainComponent::jumpBars (int delta)
{
    auto pos = engine.position();
    auto& d = song.downbeats;
    if (d.size() < 2)
    {
        engine.setPosition (juce::jmax (0.0, pos + delta * 5.0));
        return;
    }
    // на такт вперёд или назад; назад в первые полсекунды такта -- на предыдущий
    auto it = std::upper_bound (d.begin(), d.end(), pos + 0.05);
    auto cur = it == d.begin() ? 0 : (int) (it - d.begin()) - 1;
    auto target = delta > 0 ? cur + 1 : (pos - d[(size_t) cur] < 0.5 ? cur - 1 : cur);
    engine.setPosition (target < 0 ? 0.0 : d[(size_t) juce::jmin ((int) d.size() - 1, target)]);
}

void MainComponent::toggleLoop()
{
    if (loopBtn.getToggleState() && ! board.hasRegion())
    {
        // выделения ещё нет -- 4 такта от курсора
        auto pos = engine.position();
        auto& d = song.downbeats;
        auto it = std::upper_bound (d.begin(), d.end(), pos + 0.05);
        if (d.size() > 4)
        {
            auto i = it == d.begin() ? 0 : (size_t) (it - d.begin()) - 1;
            auto end = juce::jmin (d.size() - 1, i + 4);
            board.setRegion (d[i], end > i ? d[end] : engine.length());
        }
        else
            board.setRegion (pos, juce::jmin (engine.length(), pos + 10.0));
        say (u8 ("Петля — 4 такта от курсора. Другой кусок: протяните по линейке тактов. Esc — снять."));
    }
    engine.loopOn = loopBtn.getToggleState() && board.hasRegion();
    board.viewChanged();
}

void MainComponent::showTempo()
{
    if (current.isEmpty())
        return;
    auto* w = new juce::AlertWindow (u8 ("Темп для метронома"),
                                     u8 ("Если сайт ошибся с темпом или это свои файлы — задайте темп сами. "
                                         "Сетка долей станет ровной."),
                                     juce::MessageBoxIconType::NoIcon);
    w->addTextEditor ("bpm", song.bpm > 0 ? juce::String (song.bpm, 1) : juce::String ("120"), u8 ("Темп, ударов в минуту"));
    juce::StringArray bars;
    for (int n = 2; n <= 7; ++n)
        bars.add (juce::String (n) + u8 (" доли в такте"));
    w->addComboBox ("bar", bars, u8 ("Размер"));
    w->getComboBoxComponent ("bar")->setSelectedItemIndex (juce::jlimit (0, 5, engine.beatsPerBar() - 2));
    auto pos = engine.position();
    juce::StringArray firsts;
    firsts.add (song.downbeats.empty() ? u8 ("Первая доля — в начале песни") : u8 ("Первая доля — как сейчас в разметке"));
    firsts.add (u8 ("Первая доля такта — там, где курсор (") + clock (pos, true) + ")");
    w->addComboBox ("first", firsts, u8 ("Сильная доля"));
    w->addButton (u8 ("Применить"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (u8 ("Отмена"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    juce::Component::SafePointer<MainComponent> safe (this);
    w->enterModalState (true, juce::ModalCallbackFunction::create ([safe, w, pos] (int result) {
        if (safe == nullptr || result != 1)
            return;
        auto bpm = w->getTextEditorContents ("bpm").replaceCharacter (',', '.').getDoubleValue();
        if (bpm < 20 || bpm > 400)
        {
            safe->say (u8 ("Темп — число от 20 до 400"), true);
            return;
        }
        auto perBar = w->getComboBoxComponent ("bar")->getSelectedItemIndex() + 2;
        auto atCursor = w->getComboBoxComponent ("first")->getSelectedItemIndex() == 1;
        auto& s = safe->song;
        auto first = atCursor ? pos : (s.downbeats.empty() ? 0.0 : s.downbeats.front());
        Store::setTempo (s, bpm, first, perBar);
        safe->engine.setBeats (s.beats, s.downbeats);
        safe->board.viewChanged();
        safe->updateTitle();
        safe->rebuildLibrary();
        safe->say (u8 ("Темп ") + juce::String (bpm, 1) + u8 (" — метроном идёт по новой сетке"));
    }), true);
}

void MainComponent::timerCallback()
{
    auto playing = engine.isPlaying();
    playBtn.setButtonText (playing ? u8 ("❚❚") : u8 ("▶"));
    // во время игры ноутбук не засыпает и экран не гаснет
    juce::Desktop::setScreenSaverEnabled (! playing);
    auto pos = engine.position();
    timeLabel.setText (engine.isCounting() ? u8 ("отсчёт…") : clock (pos, true) + "  /  " + clock (engine.length()),
                       juce::dontSendNotification);
    int beat = 0;
    auto bar = board.barAt (pos, beat);
    barLabel.setText (bar > 0 ? u8 ("такт ") + juce::String ((int) bar) + u8 ("  ·  доля ") + juce::String (beat) : juce::String(),
                      juce::dontSendNotification);
    // аккорд сейчас и следующий
    juce::String now, next;
    auto& c = song.chords;
    auto it = std::upper_bound (c.begin(), c.end(), pos + 0.05, [] (double t, const Chord& x) { return t < x.start; });
    if (it != c.begin() && (it - 1)->end > pos)
        now = (it - 1)->name;
    for (; it != c.end(); ++it)
        if (it->name != now)
        {
            next = it->name;
            break;
        }
    chordNow.setText (now, juce::dontSendNotification);
    chordNext.setText (next.isNotEmpty() ? u8 ("→ ") + next : juce::String(), juce::dontSendNotification);
    if (loopBtn.getToggleState() != engine.loopOn.load())
        loopBtn.setToggleState (engine.loopOn.load(), juce::dontSendNotification);
    board.tick();
    if (sessionDirty && ! juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown())
        saveSession();
}

// ---------------------------------------------------------------- звуковая карта

void MainComponent::showAudioSettings()
{
    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (new AudioPanel (engine));
    o.dialogTitle = u8 ("Звуковая карта и выходы");
    o.dialogBackgroundColour = panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = false;
    o.launchAsync();
}

void MainComponent::ensureAllOutputs()
{
    // все выходы карты -- включены: метроном и дорожки можно вывести куда угодно
    auto* device = engine.devices.getCurrentAudioDevice();
    if (device == nullptr)
        return;
    auto setup = engine.devices.getAudioDeviceSetup();
    juce::BigInteger all;
    all.setRange (0, juce::jmin (64, device->getOutputChannelNames().size()), true);
    if (setup.outputChannels != all || setup.useDefaultOutputChannels || setup.inputChannels.countNumberOfSetBits() > 0)
    {
        setup.useDefaultOutputChannels = false;
        setup.outputChannels = all;
        setup.useDefaultInputChannels = false;
        setup.inputChannels.clear();
        engine.devices.setAudioDeviceSetup (setup, true);
    }
}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster*)
{
    // выбрали другую карту -- все её выходы включить, запомнить, обновить списки
    ensureAllOutputs();
    if (auto xml = engine.devices.createStateXml())
        settings().setValue ("audio", xml.get());
    refreshOutputs();
}

void MainComponent::refreshOutputs()
{
    fillRoutes (metroOut, engine.outputNames(), engine.outputCount(), engine.metroRoute(), u8 ("метроном → "));
    engine.setMetroRoute (Route::fromId (metroOut.getSelectedId()));   // выхода больше нет -- на 1-2
    board.refreshRoutes();
    if (engine.outputCount() <= 2)
        metroOut.setTooltip (u8 ("У карты два выхода: метроном можно в левый (1), а музыку дорожек — в правый (2)"));
}
