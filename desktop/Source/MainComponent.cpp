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

    setTheme (settings().getIntValue ("theme", 0));
    look.refresh();

    timeLabel.setJustificationType (juce::Justification::centredLeft);
    barLabel.setJustificationType (juce::Justification::centredLeft);
    chordNow.setJustificationType (juce::Justification::centredLeft);
    chordNext.setJustificationType (juce::Justification::centredLeft);
    chordNow.setTooltip (u8 ("Аккорд сейчас"));
    chordNext.setTooltip (u8 ("Следующий аккорд"));
    metroLabel.setText (u8 ("Громкость щелчков"), juce::dontSendNotification);
    masterLabel.setText (u8 ("Музыка"), juce::dontSendNotification);
    masterLabel.setJustificationType (juce::Justification::centredRight);
    metroTitle.setText (u8 ("Метроном"), juce::dontSendNotification);

    // верх
    accountBtn.onClick = [this] { connect(); };
    hideLibBtn.setButtonText (u8 ("☰"));
    hideLibBtn.setTooltip (u8 ("Спрятать или показать список песен (больше места дорожкам)"));
    hideLibBtn.onClick = [this] { libraryShown = ! libraryShown; resized(); };
    rehearsalBtn.setButtonText (u8 ("Репетиция"));
    concertBtn.setButtonText (u8 ("Концерт"));
    rehearsalBtn.setTooltip (u8 ("Песни, дорожки, монтаж, петля"));
    concertBtn.setTooltip (u8 ("Сцена: крупно, сет-лист, следующая песня одной кнопкой"));
    for (auto* b : { &rehearsalBtn, &concertBtn })
    {
        b->setRadioGroupId (71);
        b->setClickingTogglesState (true);
    }
    rehearsalBtn.setToggleState (true, juce::dontSendNotification);
    rehearsalBtn.onClick = [this] { setMode (false); };
    concertBtn.onClick = [this] { setMode (true); };
    prepareBtn.setButtonText (u8 ("Подготовка концерта"));
    prepareBtn.setTooltip (u8 ("Песни по порядку, что после каждой, пауза — и всё заранее в памяти"));
    prepareBtn.onClick = [this] { showPrepare(); };
    lockBtn.setClickingTogglesState (true);
    lockBtn.setTooltip (u8 ("Блокировка экрана от случайных нажатий на сцене. Пробел, PageDown, Enter и педаль работают"));
    lockBtn.onClick = [this] { setLocked (lockBtn.getToggleState()); };
    audioPill.setTooltip (u8 ("Звуковая карта: драйвер, задержка, загрузка процессора, пропуски звука. Нажмите — настройки"));
    audioPill.onClick = [this] { showAudioSettings(); };
    memoryPill.setTooltip (u8 ("Сколько песен сет-листа уже в памяти — смена песни за долю секунды"));
    memoryPill.onClick = [this] { showPrepare(); };
    for (int k = 0; k < 3; ++k)
    {
        auto* d = themeDots.add (new ThemeDot (k));
        d->setTooltip (u8 ("Тема «") + u8 (themes[k].name) + u8 ("»"));
        d->onClick = [this, k] { applyTheme (k); };
        addAndMakeVisible (d);
    }
    prevBtn.setTooltip (u8 ("Предыдущая песня сет-листа — PageUp"));
    nextBtn.setTooltip (u8 ("Следующая песня сет-листа — PageDown"));
    setPos.onClick = [this] { showPrepare(); };
    prevBtn.onClick = [this] { stepSetlist (-1); };
    nextBtn.onClick = [this] { stepSetlist (1); };
    nextBtn.iconSize = 16;

    // транспорт
    toStartBtn.setTooltip (u8 ("В начало (или в начало петли) — Home"));
    toStartBtn.onClick = [this] {
        engine.setPosition (engine.loopOn ? engine.loopStart() : 0.0);
    };
    playBtn.round = playBtn.primary = true;
    playBtn.iconSize = 24;
    playBtn.setTooltip (u8 ("Играть / пауза — пробел"));
    playBtn.onClick = [this] { togglePlay(); };
    stopBtn.setTooltip (u8 ("Стоп и в начало — Enter"));
    stopBtn.iconSize = 16;
    toStartBtn.iconSize = 18;
    stopBtn.onClick = [this] { stopToStart(); };
    loopBtn.setClickingTogglesState (true);
    loopBtn.iconSize = 16;
    loopBtn.setTooltip (u8 ("Повторять кусок — L. Кусок задаётся протяжкой по линейке тактов"));
    loopBtn.onClick = [this] { toggleLoop(); };
    tempoBtn.setTooltip (u8 ("Темп и такт для метронома: поправить, если сайт ошибся, или задать своим файлам"));
    tempoBtn.onClick = [this] { showTempo(); };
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
    metroBtn.setClickingTogglesState (true);
    metroBtn.iconSize = 16;
    metroBtn.setTooltip (u8 ("Щелчки по долям песни — M"));
    metroBtn.setToggleState (settings().getBoolValue ("metro", false), juce::dontSendNotification);
    engine.metroOn = metroBtn.getToggleState();
    metroBtn.onClick = [this] {
        engine.metroOn = metroBtn.getToggleState();
        settings().setValue ("metro", metroBtn.getToggleState());
        if (metroBtn.getToggleState() && current.isNotEmpty() && ! engine.hasBeats())
            say (u8 ("У этой песни нет долей — задайте темп кнопкой с BPM"), true);
    };
    metroMore.iconSize = 14;
    metroMore.setTooltip (u8 ("Метроном: отсчёт, звук, выход (ушные мониторы), громкость"));
    metroMore.onClick = [this] { showMetro(); };
    accentBtn.setButtonText (u8 ("Акцент на первой доле"));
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
        soundBox.addItem (u8 ("Звук: ") + sounds[i], i + 1);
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
        updateTitle();
        say (u8 ("Метроном → выход ") + engine.metroRoute().text() + u8 (". Три щелчка — проверка, туда ли."));
    };
    for (auto* c : std::initializer_list<juce::Component*> { &metroTitle, &countBox, &soundBox, &metroOut, &accentBtn, &metroLabel, &metroVol })
        metroPanel.addAndMakeVisible (c);
    metroPanel.setSize (300, 262);
    {
        auto r = juce::Rectangle<int> (0, 0, 300, 262).reduced (16, 14);
        metroTitle.setBounds (r.removeFromTop (24));
        r.removeFromTop (6);
        for (auto* c : std::initializer_list<juce::Component*> { &countBox, &soundBox, &metroOut, &accentBtn })
        {
            c->setBounds (r.removeFromTop (32));
            r.removeFromTop (8);
        }
        metroLabel.setBounds (r.removeFromTop (20));
        metroVol.setBounds (r.removeFromTop (24));
    }

    // концерт
    concert = store.loadConcert();
    concertView.concert = &concert;
    concertView.lanes = &board.lanes;
    concertView.song = &song;
    concertView.onPlay = [this] { autoStartAt = 0; togglePlay(); };
    concertView.onStop = [this] { autoStartAt = 0; stopToStart(); };
    concertView.onNext = [this] { stepSetlist (1); };
    concertView.onPrev = [this] { stepSetlist (-1); };
    concertView.onCue = [this] (int i) {
        auto& list = library.setlist;
        if (! juce::isPositiveAndBelow (i, list.size()))
            return;
        if (engine.isPlaying())
        {
            // во время игры не прерываем: щёлкнутая песня -- следующая (и сыгранная тоже: на бис)
            if (list[i] == current)
                return;
            auto again = queuedId == list[i];
            queuedId = again ? juce::String() : list[i];
            refreshConcert();
            say (again ? u8 ("Следующая — снова по порядку")
                       : u8 ("Следующей будет «") + concertView.items[(size_t) i].title + u8 ("» — PageDown или кнопка справа внизу. Щёлкнуть ещё раз — отменить."));
            return;
        }
        queuedId = {};
        cueConcert (i, false);
    };
    concertView.onAfter = [this] (int k) {
        if (current.isEmpty())
            return;
        concert.after[current] = k;
        store.saveConcert (concert);
        refreshConcert();
    };
    concertView.onMute = [this] (int i) {
        if (! juce::isPositiveAndBelow (i, (int) board.lanes.size()))
            return;
        board.lanes[(size_t) i].mute = ! board.lanes[(size_t) i].mute;
        board.laneChanged (i, nullptr);
        board.rebuildLanesLook();
    };
    concertView.onMetro = [this] { metroBtn.triggerClick(); };
    concertView.metroOn = [this] { return metroBtn.getToggleState(); };

    for (auto* c : std::initializer_list<juce::Component*> {
             &songTitle, &songMeta, &setPos, &concertName, &accountBtn, &hideLibBtn, &rehearsalBtn, &concertBtn, &prepareBtn,
             &prevBtn, &nextBtn, &lockBtn, &audioPill, &memoryPill, &toStartBtn, &playBtn, &stopBtn, &loopBtn, &tempoBtn,
             &timeLabel, &barLabel, &chordNow, &chordNext, &masterVol, &masterLabel, &metroBtn, &metroMore, &status,
             &library, &board, &concertView, &versionBtn })
        addAndMakeVisible (c);
    concertView.setVisible (false);
    addChildComponent (updateBtn);
    versionBtn.setButtonText (u8 ("Версия ") + JUCE_APPLICATION_VERSION_STRING + u8 (" · проверить обновления"));
    versionBtn.setTooltip (u8 ("Программа сама проверяет обновления при запуске. Новая версия ставится при выходе или кнопкой «Обновить»."));
    versionBtn.onClick = [this] { checkUpdates (true); };
    updateBtn.onClick = [this] { installUpdate (true); };
    updater::cleanup (juce::File::getSpecialLocation (juce::File::currentExecutableFile));
    nextUpdateCheck = juce::Time::getMillisecondCounterHiRes() + 8000;
    restyle();

    // песни
    library.onOpen = [this] (const juce::String& id) { open (id); };
    library.onDownload = [this] (const juce::String& id) { download (id, false); };
    library.onRemove = [this] (const juce::String& id) { removeLocal (id); };
    library.onAddToSetlist = [this] (const juce::String& id) { addToSetlist (id); };
    library.onAddManyToSetlist = [this] (const juce::StringArray& ids) {
        int added = 0, toLoad = 0;
        for (auto& id : ids)
            if (! library.setlist.contains (id))
            {
                library.setlist.add (id);
                ++added;
                if (auto* e = library.find (id); e != nullptr && ! e->local)
                {
                    ++toLoad;
                    download (id, false);            // концерту нужны файлы на компьютере
                }
            }
        store.saveSetlist (library.setlist);
        library.refresh();
        updateTitle();
        preload();
        refreshConcert();
        say (added == 0 ? u8 ("Все эти песни уже в сет-листе")
                        : u8 ("В сет-лист добавлено: ") + juce::String (added) + (toLoad > 0 ? u8 (", скачиваются: ") + juce::String (toLoad) : juce::String())
                              + u8 (". Порядок и что после песни — «Подготовка концерта»."));
    };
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
    library.onSetlistChanged = [this] { store.saveSetlist (library.setlist); updateTitle(); preload(); refreshConcert(); };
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
    preload();
    refreshConcert();
    keepKeys (*this);
    setWantsKeyboardFocus (true);
    setSize (1280, 780);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    if (metroBox != nullptr)
        delete metroBox.getComponent();          // панель метронома -- наша, не окна
    saveSession();
    updatePool.removeAllJobs (true, 3000);
    // скачанная версия ставится при выходе -- следующий запуск уже новый
    if (updateReady)
        installUpdate (false);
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
    g.setColour (line);
    g.drawHorizontalLine (56, 0, (float) getWidth());
    g.drawHorizontalLine (getHeight() - 26, 0, (float) getWidth());
    // логотип
    g.setFont (juce::FontOptions (17.0f, juce::Font::bold));
    g.setColour (text);
    auto naslux = juce::String ("NASLUX ");
    auto w = juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (17.0f, juce::Font::bold), naslux);
    g.drawText (naslux, logoArea, juce::Justification::centredLeft);
    g.setColour (accent);
    g.drawText ("Stage", logoArea.withTrimmedLeft (w), juce::Justification::centredLeft);
    // переключатель режима -- общая подложка
    g.setColour (panel);
    g.fillRoundedRectangle (modeArea.toFloat(), 10);
    if (! concertMode)
    {
        if (libraryShown)
            g.drawVerticalLine (library.getRight() + 5, 57, (float) getHeight() - 26);
        g.setColour (line);
        g.drawHorizontalLine (board.getY() - 1, (float) board.getX(), (float) getWidth());
        // аккорды в транспорте -- между чертами
        g.drawVerticalLine (chordNow.getX() - 12, (float) chordNow.getY() + 4, (float) chordNow.getBottom() - 4);
        g.drawVerticalLine (chordNext.getRight() + 8, (float) chordNow.getY() + 4, (float) chordNow.getBottom() - 4);
        // сет-лист: предыдущая / номер / следующая -- одной плашкой
        g.setColour (panel);
        g.fillRoundedRectangle (prevBtn.getBounds().getUnion (nextBtn.getBounds()).expanded (3).toFloat(), 10);
    }
}

void MainComponent::resized()
{
    auto r = getLocalBounds();
    auto top = r.removeFromTop (56).reduced (14, 0);
    auto bottom = r.removeFromBottom (26).reduced (14, 0);
    versionBtn.setBounds (bottom.removeFromRight (juce::jmin (300, bottom.getWidth() / 3)).reduced (0, 2));
    status.setBounds (bottom);
    r.removeFromTop (1);

    auto centreY = [] (juce::Rectangle<int> a, int h) { return a.withSizeKeepingCentre (a.getWidth(), h); };
    hideLibBtn.setVisible (! concertMode);
    if (! concertMode)
    {
        hideLibBtn.setBounds (centreY (top.removeFromLeft (36), 32));
        top.removeFromLeft (10);
    }
    logoArea = top.removeFromLeft (128);
    modeArea = centreY (top.removeFromLeft (222), 38);
    {
        auto m = modeArea.reduced (3);
        rehearsalBtn.setBounds (m.removeFromLeft (m.getWidth() / 2));
        concertBtn.setBounds (m);
    }
    top.removeFromLeft (16);
    // справа налево: темы, звук, (концерт: память, блокировка, подготовка) или сет-лист и вход
    auto dots = top.removeFromRight (90);
    for (int k = 0; k < themeDots.size(); ++k)
        themeDots[k]->setBounds (centreY (dots.removeFromLeft (30), 30));
    top.removeFromRight (10);
    auto narrow = getWidth() < 1300;
    for (auto* c : std::initializer_list<juce::Component*> { &accountBtn, &prevBtn, &nextBtn, &setPos, &songTitle, &songMeta })
        c->setVisible (! concertMode);
    for (auto* c : std::initializer_list<juce::Component*> { &prepareBtn, &lockBtn, &memoryPill, &concertName })
        c->setVisible (concertMode);
    if (concertMode)
    {
        updateBtn.setVisible (false);
        audioPill.setBounds (centreY (top.removeFromRight (juce::jmin (audioPill.idealWidth(), 260)), 36));
        top.removeFromRight (8);
        memoryPill.setVisible (! narrow);
        if (! narrow)
        {
            memoryPill.setBounds (centreY (top.removeFromRight (juce::jmin (memoryPill.idealWidth(), 200)), 36));
            top.removeFromRight (8);
        }
        lockBtn.setBounds (centreY (top.removeFromRight (lockBtn.getToggleState() ? 214 : 170), 38));
        top.removeFromRight (8);
        prepareBtn.setBounds (centreY (top.removeFromRight (190), 38));
        top.removeFromRight (12);
        concertName.setBounds (top);
    }
    else
    {
        accountBtn.setBounds (centreY (top.removeFromRight (narrow ? 96 : 116), 34));
        top.removeFromRight (8);
        updateBtn.setVisible (updateReady);
        if (updateReady)
        {
            updateBtn.setBounds (centreY (top.removeFromRight (narrow ? 110 : 150), 34));
            top.removeFromRight (8);
        }
        audioPill.setBounds (centreY (top.removeFromRight (juce::jmin (audioPill.idealWidth(), narrow ? 150 : 250)), 34));
        top.removeFromRight (12);
        // сет-лист: всегда видно, какая следующая (кнопка не пропадает)
        nextBtn.setBounds (centreY (top.removeFromRight (narrow ? 150 : 200), 32));
        setPos.setBounds (centreY (top.removeFromRight (104), 32));
        prevBtn.setBounds (centreY (top.removeFromRight (36), 32));
        top.removeFromRight (14);
        songTitle.setBounds (top.withTrimmedBottom (top.getHeight() / 2).withTrimmedTop (8));
        songMeta.setBounds (top.withTrimmedTop (top.getHeight() / 2).withTrimmedBottom (8));
    }

    concertView.setVisible (concertMode);
    if (concertMode)
    {
        concertView.setBounds (r);
        for (auto* c : std::initializer_list<juce::Component*> { &library, &board, &toStartBtn, &playBtn, &stopBtn, &loopBtn, &tempoBtn,
                                                                 &timeLabel, &barLabel, &chordNow, &chordNext, &masterVol, &masterLabel,
                                                                 &metroBtn, &metroMore })
            c->setVisible (false);
        return;
    }
    for (auto* c : std::initializer_list<juce::Component*> { &board, &toStartBtn, &playBtn, &stopBtn, &loopBtn, &tempoBtn,
                                                             &timeLabel, &barLabel, &chordNow, &chordNext, &masterVol, &masterLabel,
                                                             &metroBtn, &metroMore })
        c->setVisible (true);
    library.setVisible (libraryShown);
    if (libraryShown)
    {
        library.setBounds (r.removeFromLeft (libraryWidth()).reduced (10, 10));
        r.removeFromLeft (1);
    }

    auto transport = r.removeFromTop (84).reduced (14, 0);
    auto mid = [&transport, &centreY] (int w, int h) { return centreY (transport.removeFromLeft (w), h); };
    // сначала правая часть (метроном, громкость), потом левая; узко -- короче подписи
    auto wide = transport.getWidth() > 1040, medium = transport.getWidth() > 900;
    auto vol = transport.removeFromRight (wide ? 190 : 110);
    masterLabel.setVisible (wide);
    if (wide)
        masterLabel.setBounds (centreY (vol.removeFromLeft (66), 24));
    masterVol.setBounds (centreY (vol.withTrimmedLeft (8), 24));
    transport.removeFromRight (12);
    metroMore.setButtonText (wide ? u8 ("→ ") + engine.metroRoute().text() : juce::String());
    metroMore.setBounds (centreY (transport.removeFromRight (wide ? 84 : 40), 44));
    transport.removeFromRight (4);
    metroBtn.setButtonText (medium ? u8 ("Метроном") : juce::String());
    metroBtn.setBounds (centreY (transport.removeFromRight (medium ? 134 : 44), 44));
    transport.removeFromRight (12);
    auto roomy = transport.getWidth() > 690;
    toStartBtn.setBounds (mid (44, 44));
    transport.removeFromLeft (8);
    playBtn.setBounds (mid (60, 60));
    transport.removeFromLeft (8);
    stopBtn.setBounds (mid (44, 44));
    transport.removeFromLeft (8);
    loopBtn.setButtonText (roomy ? u8 ("Петля") : juce::String());
    loopBtn.setBounds (mid (roomy ? 104 : 44, 44));
    transport.removeFromLeft (16);
    auto timeBox = mid (128, 56);
    timeLabel.setBounds (timeBox.removeFromTop (34));
    barLabel.setBounds (timeBox);
    transport.removeFromLeft (22);
    chordNow.setBounds (mid (roomy ? 86 : 64, 52));
    chordNext.setBounds (mid (roomy ? 66 : 52, 52));
    transport.removeFromLeft (18);
    tempoBtn.setVisible (transport.getWidth() >= 80);
    tempoBtn.setBounds (mid (juce::jmin (124, transport.getWidth()), 30));

    board.setBounds (r.withTrimmedTop (1));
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
    if (! concertMode && ctrl && is ('Z', U'я'))
        key.getModifiers().isShiftDown() ? board.redo() : board.undo();
    else if (! concertMode && ctrl && is ('Y', U'н'))
        board.redo();
    else if (! concertMode && ctrl && is ('C', U'с'))
        board.copy();
    else if (! concertMode && ctrl && is ('X', U'ч'))
        board.cutOut();
    else if (! concertMode && ctrl && is ('V', U'м'))
        board.paste();
    else if (! concertMode && ctrl && is ('D', U'в'))
        board.duplicate();
    else if (! concertMode && (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey))
        board.deleteSelected();
    else if (code == juce::KeyPress::escapeKey)
    {
        if (autoStartAt > 0)
        {
            autoStartAt = 0;
            concertView.countdown = -1;
            say (u8 ("Ждём: следующая не начнётся сама. Пробел — играть."));
        }
        else if (! concertMode)
            board.deselect();
    }
    else if (! concertMode && ! ctrl && is ('S', U'ы'))
        board.split();
    else if (code == juce::KeyPress::spaceKey)
    {
        autoStartAt = 0;
        concertView.countdown = -1;
        togglePlay();
    }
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
    else if (! concertMode && (key.getTextCharacter() == 'l' || key.getTextCharacter() == 'L' || key.getTextCharacter() == U'д' || key.getTextCharacter() == U'Д'))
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
    preload();
    refreshConcert();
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
                                                safe->updateTitle();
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
                safe->updateTitle();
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
                    safe->updateTitle();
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
    if (concertMode && delta > 0 && list.contains (queuedId))
        next = list.indexOf (queuedId);           // выбрана вне порядка (на бис)
    if (! juce::isPositiveAndBelow (next, list.size()))
    {
        say (delta > 0 ? u8 ("Это последняя песня сет-листа") : u8 ("Это первая песня сет-листа"));
        return;
    }
    if (concertMode)
    {
        // на сцене: играла песня -- следующая сразу играет; стояли -- готова, пробел -- играть
        cueConcert (next, engine.isPlaying());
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
    if (concertMode)
        refreshConcert();                        // экран концерта -- на новую песню
    grabKeyboardFocus();
}

void MainComponent::updateTitle()
{
    songTitle.setText (current.isEmpty() ? u8 ("Откройте песню: двойной щелчок слева") : song.title, juce::dontSendNotification);
    juce::StringArray meta;
    if (current.isNotEmpty())
    {
        meta.add (song.setLabel);
        meta.add (sessionDirty ? u8 ("не сохранено") : u8 ("сохранено"));
    }
    songMeta.setText (meta.joinIntoString (u8 (" · ")), juce::dontSendNotification);
    auto& list = library.setlist;
    auto i = list.indexOf (current);
    setPos.setButtonText (list.isEmpty() ? u8 ("Сет-лист пуст")
                                         : u8 ("Сет-лист ") + (i >= 0 ? juce::String (i + 1) : juce::String ("–")) + " / " + juce::String (list.size()));
    setPos.setTooltip (u8 ("Подготовка концерта: песни по порядку, всё заранее в памяти"));
    auto next = i < 0 ? 0 : i + 1;
    juce::String nextTitle;
    if (juce::isPositiveAndBelow (next, list.size()))
        if (auto* e = library.find (list[next]))
            nextTitle = e->title;
    prevBtn.setEnabled (i > 0);
    nextBtn.setEnabled (nextTitle.isNotEmpty());
    nextBtn.setButtonText (nextTitle.isNotEmpty() ? nextTitle : (list.isEmpty() ? u8 ("Следующая") : u8 ("Конец списка")));
    juce::String tempo = song.bpm > 0 ? juce::String (song.bpm, std::abs (song.bpm - std::round (song.bpm)) < 0.05 ? 0 : 1) + " BPM" : u8 ("темп?");
    if (song.key.isNotEmpty())
        tempo << u8 (" · ") << song.key;
    tempoBtn.setButtonText (current.isEmpty() ? u8 ("темп") : tempo);
    tempoBtn.setEnabled (current.isNotEmpty());
    accountBtn.setButtonText (api.token.isEmpty() ? u8 ("Подключить") : u8 ("Отключить"));
    concertName.setText (concert.name, juce::dontSendNotification);
    resized();
}

// ---------------------------------------------------------------- вид

void MainComponent::restyle()
{
    auto label = [] (juce::Label& l, float size, juce::Colour c, bool bold = false) {
        l.setFont (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain));
        l.setColour (juce::Label::textColourId, c);
    };
    label (songTitle, 15.0f, text, true);
    label (songMeta, 12.0f, muted);
    label (concertName, 14.0f, muted);
    label (timeLabel, 28.0f, text, true);
    label (barLabel, 12.0f, muted);
    label (chordNow, 34.0f, accent, true);
    label (chordNext, 18.0f, muted);
    label (status, 12.5f, muted);
    label (metroLabel, 12.5f, muted);
    label (masterLabel, 13.0f, muted);
    label (metroTitle, 15.0f, text, true);
    for (auto* b : { &rehearsalBtn, &concertBtn })
    {
        b->setColour (juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
        b->setColour (juce::TextButton::textColourOffId, muted);
    }
    setPos.setColour (juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    setPos.setColour (juce::TextButton::textColourOffId, text);
    hideLibBtn.setColour (juce::TextButton::buttonColourId, panel);
    accountBtn.setColour (juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    updateBtn.setColour (juce::TextButton::buttonColourId, accent);
    updateBtn.setColour (juce::TextButton::textColourOffId, ink);
    versionBtn.setColour (juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    versionBtn.setColour (juce::TextButton::textColourOffId, muted);
    for (auto* b : { &tempoBtn, &prepareBtn })
        b->setColour (juce::TextButton::buttonColourId, panelHi);
    metroPanel.setColour (juce::ResizableWindow::backgroundColourId, panel);
    library.restyle();
    board.restyle();
    concertView.refresh();
    repaint();
}

void MainComponent::applyTheme (int index)
{
    setTheme (index);
    settings().setValue ("theme", index);
    look.refresh();
    sendLookAndFeelChange();
    restyle();
    for (auto* d : themeDots)
        d->repaint();
    say (u8 ("Тема «") + u8 (themes[index].name) + u8 ("»"));
}

void MainComponent::showMetro()
{
    if (metroBox != nullptr)
        return;
    // панель -- наша: окно-выноска показывает её и не удаляет
    auto* box = new juce::CallOutBox (metroPanel, metroMore.getScreenBounds(), nullptr);
    box->setAlwaysOnTop (true);
    metroBox = box;
    box->enterModalState (true, nullptr, true);
}

void MainComponent::updatePills()
{
    auto* device = engine.devices.getCurrentAudioDevice();
    if (device == nullptr)
    {
        audioPill.dot = bad;
        audioPill.setButtonText (u8 ("Звук не запущен — нажмите"));
    }
    else
    {
        auto rate = juce::jmax (1.0, device->getCurrentSampleRate());
        auto ms = (device->getCurrentBufferSizeSamples() + device->getOutputLatencyInSamples()) * 1000.0 / rate;
        auto cpu = engine.devices.getCpuUsage();
        auto xruns = device->getXRunCount();
        juce::String t = engine.devices.getCurrentAudioDeviceType() + u8 (" · ") + juce::String (ms, 1).replace (".", ",") + u8 (" мс · CPU ")
                         + juce::String (juce::roundToInt (cpu * 100)) + "%";
        if (xruns > 0)
            t << u8 (" · пропусков ") << xruns;
        audioPill.dot = cpu > 0.8 || xruns > 0 ? accent : good;
        audioPill.setButtonText (t);
    }
    auto ids = library.setlist;
    int ready = 0, local = 0;
    for (auto& id : ids)
    {
        auto files = filesOf (id);
        if (files.isEmpty())
            continue;
        ++local;
        ready += FileCache::shared().readiness (files) > 0.99f ? 1 : 0;
    }
    memoryPill.dot = ready == local ? good : accent;
    memoryPill.setButtonText (ids.isEmpty() ? u8 ("Сет-лист пуст")
                                            : juce::String (ready) + u8 (" из ") + juce::String (ids.size()) + u8 (" песен в памяти"));
    audioPill.repaint();
    memoryPill.repaint();
}

// ---------------------------------------------------------------- концерт

juce::Array<juce::File> MainComponent::filesOf (const juce::String& id)
{
    juce::Array<juce::File> files;
    auto* e = library.find (id);
    if (e == nullptr || ! e->local)
        return files;
    for (auto& l : Store::loadSession (e->song))
    {
        if (l.clips.empty() && ! l.cut)
            files.addIfNotAlreadyThere (l.file);
        for (auto& c : l.clips)
            files.addIfNotAlreadyThere (c.file);
    }
    return files;
}

double MainComponent::songSeconds (const LocalSong& s)
{
    double len = 0;
    for (auto& l : Store::loadSession (s))
    {
        if (l.clips.empty() && ! l.cut)
            len = juce::jmax (len, engine.fileSeconds (l.file));
        for (auto& c : l.clips)
            len = juce::jmax (len, c.end());
    }
    return len;
}

StageItem MainComponent::describe (const juce::String& id)
{
    StageItem it;
    it.id = id;
    it.after = concert.afterOf (id);
    if (auto* e = library.find (id))
    {
        it.title = e->title;
        it.version = e->label;
        it.local = e->local;
        if (e->local)
        {
            it.key = e->song.key;
            it.bpm = e->song.bpm;
            it.seconds = songSeconds (e->song);
            it.ready = FileCache::shared().readiness (filesOf (id));
        }
        else if (auto s = std::find_if (library.songs().begin(), library.songs().end(), [e] (auto& x) { return x.id == e->item.songId; });
                 s != library.songs().end())
        {
            it.key = s->key;
            it.bpm = s->bpm;
        }
    }
    else
        it.title = u8 ("(песни больше нет)");
    return it;
}

void MainComponent::preload()
{
    // в память: открытая песня, следующая, потом весь сет-лист по порядку
    juce::Array<juce::File> files;
    auto& list = library.setlist;
    auto i = list.indexOf (current);
    if (current.isNotEmpty())
        files.addArray (filesOf (current));
    if (i >= 0 && i + 1 < list.size())
        files.addArray (filesOf (list[i + 1]));
    for (auto& id : list)
        files.addArray (filesOf (id));
    FileCache::shared().want (files);
}

void MainComponent::refreshConcert()
{
    auto& list = library.setlist;
    concertView.items.clear();
    for (auto& id : list)
        concertView.items.push_back (describe (id));
    concertView.now = list.indexOf (current);
    if (queuedId == current || ! list.contains (queuedId))
        queuedId = {};
    concertView.queued = list.indexOf (queuedId);
    concertView.countdown = -1;
    concertView.refresh();
    updatePills();
}

void MainComponent::cueConcert (int index, bool playNow)
{
    auto& list = library.setlist;
    if (! juce::isPositiveAndBelow (index, list.size()))
        return;
    autoStartAt = 0;
    engine.pause();
    open (list[index]);
    if (current != list[index])
        return;                                  // не скачана -- качается, откроется сама
    engine.countBars = concert.countIn ? 1 : countBox.getSelectedId() - 1;
    if (playNow)
        engine.play();
}

void MainComponent::songEnded()
{
    // песня доиграла: дальше -- как задано для неё в концерте
    auto& list = library.setlist;
    auto i = list.indexOf (current);
    if (! concertMode || i < 0)
        return;
    auto after = concert.afterOf (current);
    auto next = list.contains (queuedId) ? list.indexOf (queuedId) : i + 1;
    if (next >= list.size())
    {
        say (u8 ("Концерт окончен. Спасибо! На бис — щёлкните песню в сет-листе слева."));
        return;
    }
    cueConcert (next, after == Concert::rightAway);
    if (after == Concert::autoNext)
    {
        autoStartAt = juce::Time::getMillisecondCounterHiRes() + concert.gap * 1000.0;
        say (u8 ("Следующая начнётся сама через ") + juce::String (concert.gap) + u8 (" с. Esc — подождать, пробел — сразу."));
    }
    else if (after == Concert::stop)
        say (u8 ("Следующая готова: «") + song.title + u8 ("». Пробел — играть."));
}

void MainComponent::setMode (bool on)
{
    concertMode = on;
    concertBtn.setToggleState (on, juce::dontSendNotification);
    rehearsalBtn.setToggleState (! on, juce::dontSendNotification);
    for (auto* b : { &rehearsalBtn, &concertBtn })
    {
        b->setColour (juce::TextButton::buttonOnColourId, accent);
        b->setColour (juce::TextButton::textColourOnId, ink);
    }
    if (! on)
        engine.countBars = countBox.getSelectedId() - 1;
    if (! on && lockBtn.getToggleState())
    {
        lockBtn.setToggleState (false, juce::dontSendNotification);
        setLocked (false);
    }
    if (on)
    {
        refreshConcert();
        say (library.setlist.isEmpty() ? u8 ("Сет-лист пуст — «Подготовка концерта» вверху")
                                       : u8 ("Концерт: пробел — играть, PageDown — следующая, Enter — стоп. Блокировка — от случайных нажатий."));
    }
    resized();
    repaint();
    grabKeyboardFocus();
}

void MainComponent::setLocked (bool on)
{
    lockBtn.setToggleState (on, juce::dontSendNotification);
    lockBtn.setButtonText (on ? u8 ("Сцена заблокирована") : u8 ("Заблокировать"));
    concertView.setLocked (on);
    for (auto* c : std::initializer_list<juce::Component*> { &rehearsalBtn, &concertBtn, &prepareBtn, &memoryPill, &audioPill })
        c->setEnabled (! on);
    for (auto* d : themeDots)
        d->setEnabled (! on);
    resized();
    grabKeyboardFocus();
}

void MainComponent::showPrepare()
{
    auto* p = new PrepareConcert (library, concert, library.setlist);
    p->describe = [this] (const juce::String& id) { return describe (id); };
    p->filesOf = [this] (const juce::String& id) { return filesOf (id); };
    p->onDownload = [this] (const juce::String& id) { download (id, false); };
    p->onChanged = [this] {
        store.saveSetlist (library.setlist);
        store.saveConcert (concert);
        library.refresh();
        updateTitle();
        preload();
        refreshConcert();
    };
    juce::Component::SafePointer<MainComponent> safe (this);
    p->onStart = [safe, p] {
        if (safe == nullptr)
            return;
        if (auto* w = p->findParentComponentOfClass<juce::DialogWindow>())
            w->exitModalState (0);
        safe->setMode (true);
        if (! safe->engine.isPlaying() && ! safe->library.setlist.isEmpty() && safe->library.setlist.indexOf (safe->current) != 0)
            safe->cueConcert (0, false);
    };
    auto area = getScreenBounds();
    p->setSize (juce::jmin (1240, area.getWidth() - 40), juce::jmin (760, area.getHeight() - 40));
    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (p);
    o.dialogTitle = u8 ("Подготовка концерта");
    o.dialogBackgroundColour = panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    o.componentToCentreAround = this;
    o.launchAsync();
    p->rebuild();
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
    if (nextUpdateCheck > 0 && juce::Time::getMillisecondCounterHiRes() > nextUpdateCheck)
    {
        nextUpdateCheck = juce::Time::getMillisecondCounterHiRes() + 6.0 * 3600 * 1000;
        checkUpdates (false);
    }
    auto playing = engine.isPlaying();
    if (playBtn.icon != (playing ? Icon::pause : Icon::play))
    {
        playBtn.icon = playing ? Icon::pause : Icon::play;
        playBtn.repaint();
    }
    // во время игры ноутбук не засыпает и экран не гаснет
    juce::Desktop::setScreenSaverEnabled (! playing && autoStartAt <= 0);
    auto pos = engine.position();
    // песня доиграла сама (не пауза) -- концерт идёт дальше
    if (wasPlaying && ! playing && engine.length() > 0 && pos >= engine.length() - 0.1)
        songEnded();
    wasPlaying = playing;
    if (autoStartAt > 0)
    {
        auto left = (autoStartAt - juce::Time::getMillisecondCounterHiRes()) / 1000.0;
        concertView.countdown = left;
        if (left <= 0)
        {
            autoStartAt = 0;
            concertView.countdown = -1;
            if (! engine.isPlaying() && ! engine.tracks().empty())
                engine.play();
        }
    }
    timeLabel.setText (engine.isCounting() ? u8 ("отсчёт…") : clock (pos, true), juce::dontSendNotification);
    int beat = 0;
    auto bar = board.barAt (pos, beat);
    barLabel.setText ((bar > 0 ? u8 ("такт ") + juce::String ((int) bar) + u8 (" · доля ") + juce::String (beat) + u8 (" · ") : juce::String())
                          + u8 ("из ") + clock (engine.length()),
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
    if (concertMode)
        concertView.tick();
    else
        board.tick();
    // плашки звука и памяти -- дважды в секунду
    auto ms = juce::Time::getMillisecondCounter();
    if (ms - lastPill > 500)
    {
        lastPill = ms;
        updatePills();
        if (concertMode)
        {
            bool changed = false;
            for (auto& item : concertView.items)
                if (item.local && item.ready < 0.999f)
                {
                    auto r = FileCache::shared().readiness (filesOf (item.id));
                    changed = changed || std::abs (r - item.ready) > 0.001f;
                    item.ready = r;
                }
            if (changed)
                concertView.repaint();
        }
    }
    if (sessionDirty && ! juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown())
    {
        saveSession();
        updateTitle();
    }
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

// ------------------------------------------------------------ обновление

void MainComponent::checkUpdates (bool manual)
{
    if (updateReady)
    {
        if (manual)
            say (u8 ("Версия ") + updateVersion + u8 (" уже скачана — нажмите «Обновить» вверху или просто закройте программу"));
        return;
    }
    if (updateBusy)
        return;
    updateBusy = true;
    if (manual)
        say (u8 ("Проверяем обновления…"));
    juce::Component::SafePointer<MainComponent> self (this);
    updatePool.addJob ([self, manual]
    {
        auto done = [self] (std::function<void (MainComponent&)> f)
        {
            juce::MessageManager::callAsync ([self, f] { if (self != nullptr) { self->updateBusy = false; f (*self); } });
        };
        updater::Release r;
        juce::String error;
        if (! updater::check ("https://naslux.ru", r, error))
        {
            done ([manual, error] (MainComponent& m) { if (manual) m.say (u8 ("Не получилось проверить обновления: ") + error, true); });
            return;
        }
        if (! updater::newer (r.version, JUCE_APPLICATION_VERSION_STRING))
        {
            done ([manual] (MainComponent& m) { if (manual) m.say (u8 ("У вас последняя версия — ") + JUCE_APPLICATION_VERSION_STRING); });
            return;
        }
       #if JUCE_WINDOWS
        auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
        auto last = std::make_shared<int> (-1);
        auto ok = updater::fetch (r, updater::pendingFile (exe), error, [self, manual, last, v = r.version] (float p)
        {
            auto pct = (int) (p * 100);
            if (! manual || pct / 5 == *last / 5)
                return;
            *last = pct;
            juce::MessageManager::callAsync ([self, pct, v] { if (self != nullptr) self->say (u8 ("Скачиваем версию ") + v + " — " + juce::String (pct) + "%"); });
        });
       #else
        auto ok = false;
        error = u8 ("здесь программа не обновляется сама");
       #endif
        done ([ok, error, r] (MainComponent& m)
        {
            if (! ok)
            {
                m.say (u8 ("Есть версия ") + r.version + u8 (", но ") + error + u8 (". Скачайте с сайта: naslux.ru/desktop/download"), true);
                return;
            }
            m.updateReady = true;
            m.updateVersion = r.version;
            m.updateBtn.setButtonText (u8 ("Обновить до ") + r.version);
            m.updateBtn.setTooltip (u8 ("Новая версия скачана. Нажмите — программа перезапустится уже новой. "
                                        "Или просто работайте: обновится при выходе.")
                                    + (r.notes.isNotEmpty() ? "\n\n" + r.notes : juce::String()));
            m.restyle();
            m.resized();
            m.say (u8 ("Скачана версия ") + r.version + u8 (" — поставится при выходе, или нажмите «Обновить до ") + r.version + u8 ("» вверху"));
        });
    });
}

void MainComponent::installUpdate (bool restart)
{
    auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    juce::String error;
    if (restart && engine.isPlaying())
    {
        say (u8 ("Сначала остановите воспроизведение — потом обновим"), true);
        return;
    }
    if (! updater::install (exe, updater::pendingFile (exe), error))
    {
        updateReady = false;
        if (restart)
        {
            say (u8 ("Не получилось обновить: ") + error + u8 (". Скачайте с сайта: naslux.ru/desktop/download"), true);
            resized();
        }
        return;
    }
    updateReady = false;
    if (restart)
    {
        saveSession();
        // новая копия ждёт, пока старая закроется (одна программа за раз)
        exe.startAsProcess ("--after-update");
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }
}
