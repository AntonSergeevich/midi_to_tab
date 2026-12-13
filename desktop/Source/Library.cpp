#include "Library.h"

using namespace ui;

static constexpr int zone = 30;                  // ширина кнопки-значка в строке

Library::Library()
{
    for (auto* b : { &libTab, &setTab })
    {
        b->setClickingTogglesState (true);
        b->setRadioGroupId (7);
        addAndMakeVisible (b);
    }
    libTab.setButtonText (u8 ("Песни"));
    setTab.setButtonText (u8 ("Сет-лист"));
    libTab.setToggleState (true, juce::dontSendNotification);
    libTab.onClick = [this] { showSetlist (false); };
    setTab.onClick = [this] { showSetlist (true); };

    search.setTextToShowWhenEmpty (u8 ("Поиск по названию"), muted);
    search.setJustification (juce::Justification::centredLeft);
    search.setIndents (8, 0);
    search.setFont (juce::FontOptions (14.5f));
    search.onTextChange = [this] { rebuild(); };
    addAndMakeVisible (search);
    onlyLocal.setButtonText (u8 ("скачанные"));
    onlyLocal.setTooltip (u8 ("Только песни, скачанные на компьютер"));
    filter.setTooltip (u8 ("Все песни, избранное (★) или ваш плейлист с сайта"));
    filter.onChange = [this] {
        auto id = filter.getSelectedId();
        filterKey = id == 2 ? juce::String ("fav") : id >= 10 && id - 10 < (int) playlists.size() ? "pl:" + playlists[(size_t) id - 10].id : juce::String ("all");
        resized();
        rebuild();
    };
    addAndMakeVisible (filter);
    setPlaylists ({});
    onlyLocal.onClick = [this] { rebuild(); };
    addAndMakeVisible (onlyLocal);

    syncBtn.setButtonText (u8 ("⟳ С сайта"));
    syncBtn.setTooltip (u8 ("Обновить список треков с сайта"));
    syncBtn.onClick = [this] { if (onSync) onSync(); };
    ownBtn.setButtonText (u8 ("+ Свои файлы"));
    ownBtn.setTooltip (u8 ("Песня из файлов на компьютере: WAV, MP3, FLAC — каждый на свою дорожку"));
    ownBtn.onClick = [this] { if (onOwnFiles) onOwnFiles(); };
    addOpenBtn.setButtonText (u8 ("+ Открытую песню в сет-лист"));
    addOpenBtn.onClick = [this] {
        if (current.isNotEmpty() && onAddToSetlist)
            onAddToSetlist (current);
    };
    allToSetBtn.setTooltip (u8 ("Все песни этого списка — в конец сет-листа (что уже там — не повторяется)"));
    allToSetBtn.onClick = [this] {
        if (onAddManyToSetlist)
            onAddManyToSetlist (filtered (filterKey));
    };
    for (auto* b : { &syncBtn, &ownBtn, &addOpenBtn, &allToSetBtn })
        addAndMakeVisible (b);

    list.setRowHeight (50);
    list.setColour (juce::ListBox::backgroundColourId, panel);
    addAndMakeVisible (list);
    empty.setJustificationType (juce::Justification::centred);
    empty.setColour (juce::Label::textColourId, muted);
    empty.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (empty);
    showSetlist (false);
}

void Library::setConnected (bool yes)
{
    connected = yes;
    rebuild();
}

void Library::paint (juce::Graphics& g)
{
    g.fillAll (bg);
}

void Library::restyle()
{
    list.setColour (juce::ListBox::backgroundColourId, bg);
    empty.setColour (juce::Label::textColourId, muted);
    search.setTextToShowWhenEmpty (u8 ("Найти песню"), muted);
    search.setColour (juce::TextEditor::backgroundColourId, panel);
    search.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    for (auto* b : { &libTab, &setTab })
    {
        b->setColour (juce::TextButton::buttonColourId, panel);
        b->setColour (juce::TextButton::buttonOnColourId, accent);
        b->setColour (juce::TextButton::textColourOnId, ink);
        b->setColour (juce::TextButton::textColourOffId, muted);
    }
    for (auto* b : { &syncBtn, &ownBtn, &addOpenBtn, &allToSetBtn })
        b->setColour (juce::TextButton::buttonColourId, panel);
    list.repaint();
    repaint();
}

void Library::resized()
{
    auto r = getLocalBounds();
    auto tabs = r.removeFromTop (32);
    libTab.setBounds (tabs.removeFromLeft (tabs.getWidth() / 2).reduced (2, 0));
    setTab.setBounds (tabs.reduced (2, 0));
    r.removeFromTop (8);
    if (setlistMode)
    {
        addOpenBtn.setBounds (r.removeFromBottom (34).reduced (2, 0));
        r.removeFromBottom (6);
    }
    else
    {
        search.setBounds (r.removeFromTop (30));
        r.removeFromTop (4);
        auto f = r.removeFromTop (28);
        onlyLocal.setBounds (f.removeFromRight (112));
        filter.setBounds (f.reduced (0, 1).withTrimmedRight (6));
        allToSetBtn.setVisible (filterKey != "all");
        if (filterKey != "all")
        {
            allToSetBtn.setButtonText (filterKey == "fav" ? u8 ("+ Всё избранное в сет-лист") : u8 ("+ Весь плейлист в сет-лист"));
            allToSetBtn.setBounds (r.removeFromBottom (34).reduced (2, 0));
            r.removeFromBottom (6);
        }
        auto b = r.removeFromBottom (34);
        syncBtn.setBounds (b.removeFromLeft (b.getWidth() / 2).reduced (2, 0));
        ownBtn.setBounds (b.reduced (2, 0));
        r.removeFromBottom (6);
    }
    list.setBounds (r);
    empty.setBounds (r.reduced (16));
}

void Library::showSetlist (bool yes)
{
    setlistMode = yes;
    setTab.setToggleState (yes, juce::dontSendNotification);
    libTab.setToggleState (! yes, juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*> { &search, &onlyLocal, &filter, &syncBtn, &ownBtn })
        c->setVisible (! yes);
    allToSetBtn.setVisible (! yes && filterKey != "all");
    addOpenBtn.setVisible (yes);
    resized();
    rebuild();
}

void Library::setSongs (std::vector<SongEntry> songs)
{
    // раскрытые песни остаются раскрытыми
    std::set<juce::String> open;
    for (auto& s : all)
        if (s.expanded)
            open.insert (s.id);
    all = std::move (songs);
    for (auto& s : all)
        s.expanded = open.count (s.id) > 0
                     || std::any_of (s.sets.begin(), s.sets.end(), [this] (auto& e) { return e.id == current || e.progress >= 0; });
    rebuild();
}

const SetEntry* Library::find (const juce::String& id) const
{
    for (auto& s : all)
        for (auto& e : s.sets)
            if (e.id == id)
                return &e;
    return nullptr;
}

SetEntry* Library::find (const juce::String& id)
{
    for (auto& s : all)
        for (auto& e : s.sets)
            if (e.id == id)
                return &e;
    return nullptr;
}

void Library::setProgress (const juce::String& id, float p)
{
    if (auto* e = find (id))
        e->progress = p;
    list.repaint();
}

void Library::setCurrent (const juce::String& id)
{
    current = id;
    for (auto& s : all)
        if (std::any_of (s.sets.begin(), s.sets.end(), [&id] (auto& e) { return e.id == id; }))
            s.expanded = true;
    rebuild();
}

void Library::setPlaylists (std::vector<Playlist> lists)
{
    playlists = std::move (lists);
    filter.clear (juce::dontSendNotification);
    filter.addItem (u8 ("Все песни"), 1);
    filter.addItem (u8 ("★ Избранное"), 2);
    if (! playlists.empty())
        filter.addSectionHeading (u8 ("Мои плейлисты"));
    for (size_t i = 0; i < playlists.size(); ++i)
        filter.addItem (u8 ("♫ ") + playlists[i].name + "  (" + juce::String (playlists[i].songs.size()) + ")", 10 + (int) i);
    // выбранный плейлист остаётся выбранным, если он ещё есть
    auto id = 1;
    if (filterKey == "fav")
        id = 2;
    for (size_t i = 0; i < playlists.size(); ++i)
        if (filterKey == "pl:" + playlists[i].id)
            id = 10 + (int) i;
    if (id == 1)
        filterKey = "all";
    filter.setSelectedId (id, juce::dontSendNotification);
    rebuild();
}

juce::String Library::bestSet (const SongEntry& song, const juce::String& file) const
{
    if (file.isNotEmpty())
        for (auto& e : song.sets)
            if (e.item.names.contains (file) || e.item.urls.joinIntoString ("|").contains (file))
                return e.id;
    for (auto& e : song.sets)
        if (e.local && e.kind == 1)
            return e.id;
    for (auto& e : song.sets)
        if (e.local)
            return e.id;
    return song.sets.empty() ? juce::String() : song.sets.front().id;
}

juce::StringArray Library::filtered (const juce::String& key) const
{
    juce::StringArray ids;
    for (auto& p : playlists)
        if (key == "pl:" + p.id)
        {
            for (int i = 0; i < p.songs.size(); ++i)
                for (auto& s : all)
                    if (s.id == p.songs[i])
                        ids.addIfNotAlreadyThere (bestSet (s, p.files[i]));
            ids.removeEmptyStrings();
            return ids;
        }
    for (auto& s : all)
        if (key != "fav" || s.fav)
            ids.addIfNotAlreadyThere (bestSet (s));
    ids.removeEmptyStrings();
    return ids;
}

void Library::refresh()
{
    rebuild();
}

void Library::rebuild()
{
    rows.clear();
    if (setlistMode)
    {
        for (int i = 0; i < setlist.size(); ++i)
            rows.push_back ({ i, -2 });
        empty.setText (setlist.isEmpty() ? u8 ("Сет-лист пуст.\n\nОткройте песню и нажмите «+ Открытую песню в сет-лист» — "
                                               "или правый щелчок по песне в «Песнях».\n\nНа концерте: PageDown — следующая песня.")
                                         : juce::String(),
                       juce::dontSendNotification);
    }
    else
    {
        auto q = search.getText().trim().toLowerCase();
        // порядок: плейлист -- как на сайте, иначе новые сверху
        std::vector<int> order;
        const Playlist* pl = nullptr;
        for (auto& p : playlists)
            if (filterKey == "pl:" + p.id)
                pl = &p;
        if (pl != nullptr)
        {
            for (auto& id : pl->songs)
                for (int i = 0; i < (int) all.size(); ++i)
                    if (all[(size_t) i].id == id)
                        order.push_back (i);
        }
        else
            for (int i = 0; i < (int) all.size(); ++i)
                if (filterKey != "fav" || all[(size_t) i].fav)
                    order.push_back (i);
        for (auto i : order)
        {
            auto& s = all[(size_t) i];
            if (q.isNotEmpty() && ! s.title.toLowerCase().contains (q))
                continue;
            if (onlyLocal.getToggleState() && s.localCount() == 0)
                continue;
            rows.push_back ({ i, -1 });
            if (s.expanded || q.isNotEmpty())
                for (int k = 0; k < (int) s.sets.size(); ++k)
                    if (! onlyLocal.getToggleState() || s.sets[(size_t) k].local)
                        rows.push_back ({ i, k });
        }
        empty.setText (! rows.empty() ? juce::String()
                       : filterKey == "fav" ? u8 ("В избранном пусто.\nНажмите ☆ у песни — она появится здесь.")
                       : filterKey != "all" ? u8 ("В этом плейлисте нет песен, готовых для программы.\nПлейлисты собираются на сайте: Мои треки → ♫.")
                       : all.empty() ? (connected ? u8 ("На сайте пока нет готовых треков.\nСделайте трек в Студии или добавьте «+ Свои файлы».")
                                                  : u8 ("Подключите программу к сайту (кнопка вверху) —\nздесь появятся ваши треки.\n\n"
                                                        "Или добавьте песню из своих файлов: «+ Свои файлы»."))
                       : u8 ("Ничего не нашлось"),
                       juce::dontSendNotification);
    }
    list.updateContent();
    list.repaint();
}

int Library::getNumRows()
{
    return (int) rows.size();
}

void Library::paintListBoxItem (int index, juce::Graphics& g, int w, int h, bool selected)
{
    if (! juce::isPositiveAndBelow (index, (int) rows.size()))
        return;
    auto row = rows[(size_t) index];
    if (selected)
        g.fillAll (panelHi);

    auto icon = [&g, h] (int x, const juce::String& t, juce::Colour c) {
        g.setColour (c);
        g.setFont (juce::FontOptions (15.0f));
        g.drawText (t, x, 0, zone, h, juce::Justification::centred);
    };

    if (row.set == -2)                           // сет-лист
    {
        auto id = setlist[row.song];
        auto* e = find (id);
        auto isCurrent = id == current;
        if (isCurrent)
        {
            g.setColour (accent);
            g.fillRect (0, 6, 3, h - 12);
        }
        g.setColour (muted);
        g.setFont (juce::FontOptions (14.0f));
        g.drawText (juce::String (row.song + 1), 8, 0, 26, h, juce::Justification::centredRight);
        g.setColour (e != nullptr && e->local ? text : muted);
        g.setFont (juce::FontOptions (15.0f, isCurrent ? juce::Font::bold : juce::Font::plain));
        g.drawText (e != nullptr ? e->title : u8 ("(песня удалена с компьютера)"), 42, 3, w - 42 - zone * 3, h / 2,
                    juce::Justification::bottomLeft, true);
        g.setFont (juce::FontOptions (12.0f));
        g.setColour (muted);
        g.drawText (e != nullptr ? e->label : juce::String(), 42, h / 2 + 1, w - 42 - zone * 3, h / 2 - 4,
                    juce::Justification::topLeft, true);
        icon (w - zone * 3, u8 ("↑"), muted);
        icon (w - zone * 2, u8 ("↓"), muted);
        icon (w - zone, u8 ("×"), muted);
    }
    else if (row.set == -1)                      // песня
    {
        auto& s = all[(size_t) row.song];
        g.setColour (muted);
        g.setFont (juce::FontOptions (16.0f));
        g.drawText (s.expanded ? u8 ("▾") : u8 ("▸"), 4, 0, 18, h, juce::Justification::centred);
        g.setColour (text);
        g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
        g.drawText (s.title, 26, 4, w - 26 - 90 - zone, h / 2 - 2, juce::Justification::bottomLeft, true);
        icon (w - 86 - zone, s.fav ? u8 ("★") : u8 ("☆"), s.fav ? accent : muted);
        juce::StringArray facts;
        if (s.at > 0)
            facts.add (juce::Time ((juce::int64) (s.at * 1000.0)).formatted ("%d.%m.%Y"));
        if (s.bpm > 0)
            facts.add (juce::String (s.bpm, 0) + " BPM");
        if (s.key.isNotEmpty())
            facts.add (s.key);
        g.setFont (juce::FontOptions (12.0f));
        g.setColour (muted);
        g.drawText (facts.joinIntoString (u8 (" · ")), 26, h / 2 + 3, w - 26 - 90 - zone, h / 2 - 6, juce::Justification::topLeft, true);
        auto local = s.localCount();
        g.setColour (local > 0 ? good : muted);
        g.drawText (local > 0 ? u8 ("скачано ") + juce::String (local) : juce::String (s.sets.size()) + u8 (" вар."),
                    w - 86, 0, 78, h, juce::Justification::centredRight);
    }
    else                                         // набор песни
    {
        auto& e = all[(size_t) row.song].sets[(size_t) row.set];
        if (e.id == current)
        {
            g.setColour (accent);
            g.fillRect (18, 6, 3, h - 12);
        }
        g.setColour (e.local ? text : muted);
        g.setFont (juce::FontOptions (14.0f));
        g.drawText (e.label, 30, 0, w - 30 - zone * 3, h, juce::Justification::centredLeft, true);
        if (e.progress >= 0)
        {
            auto bar = juce::Rectangle<float> ((float) w - zone * 3 + 4, h / 2.0f - 3, zone * 3 - 12.0f, 6.0f);
            g.setColour (line);
            g.fillRoundedRectangle (bar, 3.0f);
            g.setColour (accent);
            g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * juce::jlimit (0.03f, 1.0f, e.progress)), 3.0f);
        }
        else if (e.local)
        {
            icon (w - zone * 2, u8 ("✓"), good);
            icon (w - zone, u8 ("×"), muted);
        }
        else
        {
            g.setColour (accent);
            g.setFont (juce::FontOptions (13.0f));
            g.drawText (u8 ("⬇ скачать"), w - zone * 3, 0, zone * 3 - 6, h, juce::Justification::centredRight);
        }
    }
    g.setColour (line);
    g.drawHorizontalLine (h - 1, row.set >= 0 ? 30.0f : 8.0f, (float) w - 8.0f);
}

void Library::listBoxItemClicked (int index, const juce::MouseEvent& e)
{
    if (! juce::isPositiveAndBelow (index, (int) rows.size()))
        return;
    if (e.mods.isPopupMenu())
    {
        menuFor (index);
        return;
    }
    auto row = rows[(size_t) index];
    auto w = list.getVisibleRowWidth();
    auto x = e.x;
    if (row.set == -2)
    {
        auto i = row.song;
        if (x >= w - zone * 3 && x < w - zone * 2 && i > 0)
            setlist.move (i, i - 1);
        else if (x >= w - zone * 2 && x < w - zone && i + 1 < setlist.size())
            setlist.move (i, i + 1);
        else if (x >= w - zone)
            setlist.remove (i);
        else
            return;
        if (onSetlistChanged)
            onSetlistChanged();
        rebuild();
        return;
    }
    if (row.set == -1)
    {
        auto& s = all[(size_t) row.song];
        if (x >= w - 86 - zone && x < w - 86)
        {
            if (onFavorite)
                onFavorite (s.id, ! s.fav);
            return;
        }
        s.expanded = ! s.expanded;
        rebuild();
        list.selectRow (index);
        return;
    }
    auto& entry = all[(size_t) row.song].sets[(size_t) row.set];
    auto id = entry.id;
    if (entry.progress >= 0)
        return;
    if (entry.local && x >= w - zone)
    {
        if (onRemove)
            onRemove (id);
    }
    else if (! entry.local && x >= w - zone * 3)
    {
        if (onDownload)
            onDownload (id);
    }
}

void Library::listBoxItemDoubleClicked (int index, const juce::MouseEvent&)
{
    if (! juce::isPositiveAndBelow (index, (int) rows.size()))
        return;
    auto row = rows[(size_t) index];
    if (row.set == -2)
    {
        if (onOpen)
            onOpen (setlist[row.song]);
    }
    else if (row.set >= 0 && onOpen)
        onOpen (all[(size_t) row.song].sets[(size_t) row.set].id);
}

void Library::returnKeyPressed (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) rows.size()))
        return;
    auto row = rows[(size_t) index];
    if (row.set == -1)
    {
        all[(size_t) row.song].expanded = ! all[(size_t) row.song].expanded;
        rebuild();
    }
    else if (onOpen)
        onOpen (row.set == -2 ? setlist[row.song] : all[(size_t) row.song].sets[(size_t) row.set].id);
}

void Library::deleteKeyPressed (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) rows.size()))
        return;
    auto row = rows[(size_t) index];
    if (row.set == -2)
    {
        setlist.remove (row.song);
        if (onSetlistChanged)
            onSetlistChanged();
        rebuild();
    }
    else if (row.set >= 0 && all[(size_t) row.song].sets[(size_t) row.set].local && onRemove)
        onRemove (all[(size_t) row.song].sets[(size_t) row.set].id);
}

void Library::menuFor (int index)
{
    auto row = rows[(size_t) index];
    list.selectRow (index);
    juce::PopupMenu m;
    if (row.set == -2)
    {
        auto id = setlist[row.song];
        m.addItem (u8 ("Открыть"), [this, id] { if (onOpen) onOpen (id); });
        m.addItem (u8 ("Убрать из сет-листа"), [this, i = row.song] {
            setlist.remove (i);
            if (onSetlistChanged)
                onSetlistChanged();
            rebuild();
        });
        m.showMenuAsync (juce::PopupMenu::Options().withMousePosition());
        return;
    }
    if (row.set == -1)
    {
        auto& s = all[(size_t) row.song];
        // в сет-лист -- прямо со строки песни (из избранного и плейлиста тоже)
        juce::String file;
        for (auto& p : playlists)
            if (filterKey == "pl:" + p.id && p.songs.indexOf (s.id) >= 0)
                file = p.files[p.songs.indexOf (s.id)];
        auto best = bestSet (s, file);
        if (best.isNotEmpty())
        {
            auto* e = find (best);
            auto there = setlist.contains (best);
            m.addItem ((there ? u8 ("Уже в сет-листе") : u8 ("+ В сет-лист")) + (e != nullptr && s.sets.size() > 1 ? u8 (" (") + e->label + ")" : juce::String()),
                       ! there, false, [this, best] { if (onAddToSetlist) onAddToSetlist (best); });
            if (s.sets.size() > 1)
            {
                juce::PopupMenu other;
                for (auto& v : s.sets)
                    other.addItem (v.label, ! setlist.contains (v.id), false, [this, id = v.id] { if (onAddToSetlist) onAddToSetlist (id); });
                m.addSubMenu (u8 ("В сет-лист другой вариант"), other);
            }
            m.addSeparator();
        }
        m.addItem (s.fav ? u8 ("Убрать из избранного") : u8 ("★ В избранное"), [this, id = s.id, on = ! s.fav] {
            if (onFavorite)
                onFavorite (id, on);
        });
        m.addSeparator();
        for (auto& e : s.sets)
            m.addItem ((e.local ? u8 ("Открыть: ") : u8 ("Скачать и открыть: ")) + e.label,
                       [this, id = e.id] { if (onOpen) onOpen (id); });
        m.showMenuAsync (juce::PopupMenu::Options().withMousePosition());
        return;
    }
    auto& e = all[(size_t) row.song].sets[(size_t) row.set];
    auto id = e.id;
    m.addItem (e.local ? u8 ("Открыть") : u8 ("Скачать и открыть"), e.progress < 0, false,
               [this, id] { if (onOpen) onOpen (id); });
    m.addItem (u8 ("В сет-лист"), [this, id] { if (onAddToSetlist) onAddToSetlist (id); });
    m.addItem (u8 ("Добавить эти дорожки в открытую песню"), e.local && current.isNotEmpty() && id != current, false,
               [this, id] { if (onAddToSession) onAddToSession (id); });
    m.addSeparator();
    if (e.remote)
        m.addItem (e.local ? u8 ("Скачать заново") : u8 ("Скачать"), e.progress < 0, false,
                   [this, id] { if (onDownload) onDownload (id); });
    m.addItem (u8 ("Удалить с компьютера"), e.local, false, [this, id] { if (onRemove) onRemove (id); });
    m.showMenuAsync (juce::PopupMenu::Options().withMousePosition());
}
