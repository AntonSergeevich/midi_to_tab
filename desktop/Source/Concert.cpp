#include "Concert.h"

using namespace ui;

juce::String StageItem::meta() const
{
    juce::StringArray parts;
    if (key.isNotEmpty())
        parts.add (key);
    if (bpm > 0)
        parts.add (juce::String (juce::roundToInt (bpm)) + " BPM");
    if (seconds > 0)
        parts.add (clock (seconds));
    return parts.joinIntoString (u8 (" · "));
}

static juce::String afterText (int after, int gap)
{
    switch (after)
    {
        case Concert::autoNext: return u8 ("сама через ") + juce::String (gap) + u8 (" с");
        case Concert::rightAway: return u8 ("сразу дальше");
        default: return u8 ("стоп");
    }
}

// ---------------------------------------------------------------- дорожка одним нажатием

class ConcertView::Chip : public juce::Button
{
public:
    Chip() : juce::Button ({}) {}
    juce::Colour colour;
    bool on = true;                              // звучит

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (on ? colour.withAlpha (over ? 0.2f : 0.13f) : (over ? panelHi.brighter (0.05f) : panelHi));
        if (down)
            g.setColour (panelHi.darker (0.1f));
        g.fillRoundedRectangle (r, 12);
        if (on)
        {
            g.setColour (colour.withAlpha (0.5f));
            g.drawRoundedRectangle (r, 12, 1.2f);
        }
        auto inner = r.reduced (12, 0);
        g.setColour (on ? colour : muted.withAlpha (0.5f));
        g.fillRoundedRectangle (inner.removeFromLeft (10).withSizeKeepingCentre (10, 10), 3);
        inner.removeFromLeft (10);
        g.setFont (juce::FontOptions (11.5f));
        g.setColour (on ? ui::text.withAlpha (0.8f) : bad);
        auto state = on ? u8 ("звучит") : u8 ("заглушена");
        g.drawText (state, inner.removeFromRight (70), juce::Justification::centredRight);
        g.setColour (on ? ui::text : muted);
        g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
        g.drawText (getButtonText(), inner, juce::Justification::centredLeft, true);
    }
};

// ---------------------------------------------------------------- концерт

ConcertView::ConcertView (Engine& e) : engine (e)
{
    stopBtn.setTooltip (u8 ("Стоп и в начало — Enter"));
    stopBtn.iconSize = 30;
    stopBtn.onClick = [this] { if (onStop) onStop(); };
    playBtn.round = playBtn.primary = true;
    playBtn.iconSize = 44;
    playBtn.setTooltip (u8 ("Играть / пауза — пробел"));
    playBtn.onClick = [this] { if (onPlay) onPlay(); };
    nextBtn.outlined = true;
    nextBtn.iconSize = 30;
    nextBtn.setTooltip (u8 ("Следующая песня — PageDown или педаль"));
    nextBtn.onClick = [this] { if (onNext) onNext(); };
    prevBtn.iconSize = 26;
    prevBtn.setTooltip (u8 ("Предыдущая песня — PageUp"));
    prevBtn.onClick = [this] { if (onPrev) onPrev(); };
    for (auto* b : { &stopBtn, &prevBtn, &playBtn, &nextBtn })
        addAndMakeVisible (b);
    auto names = Concert::afterNames();
    for (int k = 0; k < names.size(); ++k)
    {
        auto* b = afterBtns.add (new juce::TextButton (names[k]));
        b->setTooltip (u8 ("Что делать, когда эта песня кончится"));
        b->onClick = [this, k] { if (onAfter) onAfter (k); };
        addAndMakeVisible (b);
    }
    metroChip = std::make_unique<Chip>();
    metroChip->setButtonText (u8 ("Метроном"));
    metroChip->setTooltip (u8 ("Щелчки в мониторы — M"));
    metroChip->onClick = [this] { if (onMetro) onMetro(); };
    addAndMakeVisible (*metroChip);
}

ConcertView::~ConcertView() = default;

void ConcertView::setLocked (bool yes)
{
    locked = yes;
    // заблокировано -- случайный щелчок по экрану ничего не сделает;
    // клавиши и педаль работают
    for (auto* c : getChildren())
        c->setEnabled (! yes);
    repaint();
}

void ConcertView::refresh()
{
    chips.clear();
    if (lanes != nullptr)
        for (int i = 0; i < (int) lanes->size(); ++i)
        {
            auto* c = chips.add (new Chip());
            c->setButtonText ((*lanes)[(size_t) i].label);
            c->colour = laneColour ((*lanes)[(size_t) i].color, i);
            c->on = ! (*lanes)[(size_t) i].mute;
            c->setTooltip (u8 ("Нажать — заглушить или включить дорожку"));
            c->onClick = [this, i] { if (onMute) onMute (i); };
            c->setEnabled (! locked);
            c->setMouseClickGrabsKeyboardFocus (false);
            c->setWantsKeyboardFocus (false);
            addAndMakeVisible (c);
        }
    metroChip->colour = accent;
    auto next = nextIndex();
    prevBtn.setEnabled (! locked && now > 0);
    if (juce::isPositiveAndBelow (next, (int) items.size()))
    {
        auto& it = items[(size_t) next];
        nextBtn.setButtonText (it.title);
        nextBtn.sub = (queued >= 0 ? u8 ("Выбрана следующей · PageDown · ") : u8 ("Следующая · PageDown · ")) + (it.ready > 0.99f ? u8 ("в памяти") : it.local ? u8 ("загружается") : u8 ("не скачана"));
        nextBtn.setEnabled (! locked);
    }
    else
    {
        nextBtn.setButtonText (items.empty() ? u8 ("Сет-лист пуст") : u8 ("Конец концерта"));
        nextBtn.sub = items.empty() ? u8 ("Подготовка концерта — вверху") : u8 ("Последняя. На бис — щёлкните песню слева");
        nextBtn.setEnabled (false);
    }
    // последние песни -- чтобы текущая была на виду
    listFirst = juce::jmax (0, juce::jmin (now - 2, (int) items.size() - visibleCards()));
    resized();
    repaint();
}

void ConcertView::tick()
{
    auto pos = engine.position();
    playBtn.icon = engine.isPlaying() ? Icon::pause : Icon::play;
    playBtn.repaint();
    juce::String chord, next;
    juce::StringArray later;
    int toNext = 0, bar = 0, beat = 0;
    chordsAt (pos, chord, next, toNext, later);
    barAt (pos, bar, beat);
    if (chips.size() > 0 && lanes != nullptr)
        for (int i = 0; i < chips.size() && i < (int) lanes->size(); ++i)
            if (chips[i]->on == (*lanes)[(size_t) i].mute)
            {
                chips[i]->on = ! (*lanes)[(size_t) i].mute;
                chips[i]->repaint();
            }
    if (metroOn != nullptr && metroChip->on != metroOn())
    {
        metroChip->on = metroOn();
        metroChip->repaint();
    }
    if (concert != nullptr && now >= 0 && now < (int) items.size())
        for (int k = 0; k < afterBtns.size(); ++k)
        {
            auto sel = items[(size_t) now].after == k;
            afterBtns[k]->setColour (juce::TextButton::buttonColourId, sel ? accent : panelHi);
            afterBtns[k]->setColour (juce::TextButton::textColourOffId, sel ? ink : text);
        }
    if (chord != shownChord || next != shownNext || beat != shownBeat || bar != shownBar)
    {
        shownChord = chord;
        shownNext = next;
        shownBeat = beat;
        shownBar = bar;
        repaint (chordArea);
    }
    if (std::abs (pos - shownPos) > 0.2 || countdown > 0)
    {
        shownPos = pos;
        repaint (progressArea);
        repaint (afterArea);
    }
}

void ConcertView::chordsAt (double pos, juce::String& chord, juce::String& next, int& beatsToNext, juce::StringArray& later) const
{
    if (song == nullptr)
        return;
    auto& c = song->chords;
    auto it = std::upper_bound (c.begin(), c.end(), pos + 0.05, [] (double t, const Chord& x) { return t < x.start; });
    if (it != c.begin() && (it - 1)->end > pos)
        chord = (it - 1)->name;
    for (; it != c.end(); ++it)
        if (it->name != chord)
        {
            if (next.isEmpty())
            {
                next = it->name;
                auto& b = song->beats;
                beatsToNext = (int) (std::lower_bound (b.begin(), b.end(), it->start - 0.05) - std::lower_bound (b.begin(), b.end(), pos));
            }
            else if (later.isEmpty() || later[later.size() - 1] != it->name)
                later.add (it->name);
            if (later.size() >= 3)
                break;
        }
}

void ConcertView::barAt (double pos, int& bar, int& beat) const
{
    bar = beat = 0;
    if (song == nullptr || song->downbeats.empty())
        return;
    auto& d = song->downbeats;
    auto it = std::upper_bound (d.begin(), d.end(), pos + 0.02);
    if (it == d.begin())
        return;
    bar = (int) (it - d.begin());
    auto& b = song->beats;
    auto from = std::lower_bound (b.begin(), b.end(), *(it - 1) - 0.02);
    auto to = std::upper_bound (b.begin(), b.end(), pos + 0.02);
    beat = (int) juce::jmax<long> (1, (long) (to - from));
}

juce::Rectangle<int> ConcertView::cardBounds (int i) const
{
    auto y = listArea.getY() + 40 + (i - listFirst) * 82;
    return { listArea.getX() + 14, y, listArea.getWidth() - 28, 60 };
}

int ConcertView::cardAt (juce::Point<int> p) const
{
    for (int i = listFirst; i < (int) items.size(); ++i)
    {
        auto b = cardBounds (i);
        if (b.getBottom() > listArea.getBottom() - 44)
            break;
        if (b.contains (p))
            return i;
    }
    return -1;
}

void ConcertView::mouseDown (const juce::MouseEvent& e)
{
    if (locked)
        return;
    auto i = cardAt (e.getPosition());
    if (i >= 0 && onCue)
        onCue (i);
}

void ConcertView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    // длинный концерт: сыгранные песни -- колесом вверх (на бис)
    if (! listArea.contains (e.getPosition()) || std::abs (w.deltaY) < 1.0e-4f)
        return;
    auto most = juce::jmax (0, (int) items.size() - visibleCards());
    listFirst = juce::jlimit (0, most, listFirst + (w.deltaY > 0 ? -1 : 1));
    repaint();
}

int ConcertView::visibleCards() const
{
    return juce::jmax (1, (listArea.getHeight() - 40 - 60 - 44) / 82 + 1);
}

void ConcertView::resized()
{
    auto r = getLocalBounds();
    listArea = r.removeFromLeft (juce::jlimit (250, 340, getWidth() / 4));
    mixArea = r.removeFromRight (236);
    stageArea = r.reduced (32, 24);
    auto s = stageArea;
    s.removeFromTop (96);                        // название
    s.removeFromTop (18);
    chordArea = s.removeFromTop (juce::jlimit (150, 230, s.getHeight() - 290));
    s.removeFromTop (18);
    progressArea = s.removeFromTop (54);
    auto buttons = s.removeFromBottom (120);
    s.removeFromBottom (14);
    afterArea = s.removeFromBottom (42);
    auto ab = afterArea.withTrimmedLeft (110);
    for (auto* b : afterBtns)
    {
        auto w = juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (14.0f), b->getButtonText()) + 30;
        b->setBounds (ab.removeFromLeft (w).reduced (2, 3));
    }
    stopBtn.setBounds (buttons.removeFromLeft (84).withSizeKeepingCentre (84, 84));
    buttons.removeFromLeft (12);
    prevBtn.setBounds (buttons.removeFromLeft (64).withSizeKeepingCentre (64, 64));
    buttons.removeFromLeft (12);
    playBtn.setBounds (buttons.removeFromLeft (120));
    buttons.removeFromLeft (16);
    auto nextW = juce::jmin (440, buttons.getWidth());
    nextBtn.setBounds (buttons.removeFromRight (nextW).withSizeKeepingCentre (nextW, 84));

    auto m = mixArea.reduced (16).withTrimmedTop (34);
    auto outputsBox = m.removeFromBottom (110);
    juce::ignoreUnused (outputsBox);
    for (auto* c : chips)
    {
        c->setVisible (m.getHeight() >= 46 + 46);
        c->setBounds (m.removeFromTop (44));
        m.removeFromTop (8);
    }
    metroChip->setBounds (m.removeFromTop (44));
}

void ConcertView::paint (juce::Graphics& g)
{
    g.fillAll (bg);
    // ----- сет-лист
    g.setColour (line);
    g.drawVerticalLine (listArea.getRight() - 1, 0, (float) getHeight());
    g.drawVerticalLine (mixArea.getX(), 0, (float) getHeight());
    auto head = listArea.reduced (18, 0).withHeight (40).withY (listArea.getY() + 4);
    g.setColour (text);
    g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    g.drawText (u8 ("Сет-лист"), head, juce::Justification::centredLeft);
    double total = 0;
    for (auto& it : items)
        total += it.seconds;
    g.setColour (muted);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText (juce::String ((int) items.size()) + u8 (" песен · ") + juce::String (juce::roundToInt (total / 60)) + u8 (" мин"),
                head, juce::Justification::centredRight);
    for (int i = listFirst; i < (int) items.size(); ++i)
    {
        auto b = cardBounds (i);
        if (b.getBottom() > listArea.getBottom() - 44)
            break;
        auto& it = items[(size_t) i];
        auto state = i == now ? 1 : i == nextIndex() ? 2 : i < now ? 0 : 3;
        auto box = b.toFloat();
        if (state == 1)
        {
            g.setColour (accent.withAlpha (0.13f));
            g.fillRoundedRectangle (box, 12);
            g.setColour (accent);
            g.drawRoundedRectangle (box.reduced (1), 12, 2);
        }
        else if (state == 2)
        {
            g.setColour (panelHi);
            g.fillRoundedRectangle (box, 12);
        }
        auto inner = b.reduced (12, 8);
        g.setColour (muted);
        g.setFont (juce::FontOptions (13.0f));
        g.drawText (juce::String (i + 1), inner.removeFromLeft (22), juce::Justification::centredRight);
        inner.removeFromLeft (12);
        auto tag = state == 0 ? u8 ("✓ сыграна") : state == 1 ? u8 ("▶ играет") : state == 2 ? u8 ("следующая")
                 : it.ready > 0.99f ? u8 ("в памяти") : it.local ? u8 ("загрузка ") + juce::String (juce::roundToInt (it.ready * 100)) + "%"
                                    : u8 ("не скачана");
        auto tagColour = state == 1 ? accent : state == 0 ? muted : it.ready > 0.99f || state == 2 ? good : it.local ? accent : bad;
        g.setColour (tagColour);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText (tag, inner.removeFromRight (84), juce::Justification::centredRight);
        g.setColour (state == 0 ? muted : text);
        g.setFont (juce::FontOptions (14.0f, state == 0 ? juce::Font::plain : juce::Font::bold));
        g.drawText (it.title, inner.removeFromTop (inner.getHeight() / 2 + 2), juce::Justification::bottomLeft, true);
        g.setColour (muted);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText (it.meta(), inner, juce::Justification::topLeft, true);
        // переход к следующей
        if (i + 1 < (int) items.size() && concert != nullptr)
        {
            auto gapRow = juce::Rectangle<int> (b.getX() + 34, b.getBottom() + 2, b.getWidth() - 46, 18);
            auto label = afterText (it.after, concert->gap);
            auto tw = juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (11.5f), label) + 16;
            g.setColour (line);
            auto mid = (float) gapRow.getCentreY();
            g.drawHorizontalLine ((int) mid, (float) gapRow.getX(), (float) gapRow.getCentreX() - tw / 2.0f);
            g.drawHorizontalLine ((int) mid, (float) gapRow.getCentreX() + tw / 2.0f, (float) gapRow.getRight());
            g.setColour (muted);
            g.setFont (juce::FontOptions (11.5f));
            g.drawText (label, gapRow, juce::Justification::centred);
        }
    }
    if (! items.empty())
    {
        g.setColour (muted.withAlpha (0.8f));
        g.setFont (juce::FontOptions (12.0f));
        g.drawFittedText (u8 ("Щелчок по песне: на стопе — открыть её, во время игры — сыграть следующей (и на бис). "
                              "Колесо — к сыгранным."),
                          listArea.reduced (18, 10).removeFromBottom (34), juce::Justification::centredLeft, 2);
    }
    if (items.empty())
    {
        g.setColour (muted);
        g.setFont (juce::FontOptions (14.0f));
        g.drawFittedText (u8 ("Сет-лист пуст.\nВверху — «Подготовка концерта»:\nпесни по порядку, и все дорожки\nзаранее в памяти."),
                          listArea.reduced (24).withTrimmedTop (50).withHeight (120), juce::Justification::centredTop, 5);
    }

    // ----- песня
    auto s = stageArea;
    auto titleRow = s.removeFromTop (96);
    auto chipsRow = titleRow.removeFromRight (260);
    g.setColour (muted);
    g.setFont (juce::FontOptions (15.0f));
    g.drawText (now >= 0 ? u8 ("Песня ") + juce::String (now + 1) + u8 (" из ") + juce::String ((int) items.size())
                         : u8 ("Песня не из сет-листа"),
                titleRow.removeFromTop (24), juce::Justification::centredLeft);
    g.setColour (text);
    g.setFont (juce::FontOptions (48.0f, juce::Font::bold));
    g.drawFittedText (song != nullptr && song->title.isNotEmpty() ? song->title : u8 ("Песня не открыта"), titleRow,
                      juce::Justification::centredLeft, 1, 0.6f);
    if (song != nullptr)
    {
        juce::StringArray tags;
        if (song->key.isNotEmpty())
            tags.add (song->key);
        if (song->bpm > 0)
            tags.add (juce::String (juce::roundToInt (song->bpm)) + " BPM");
        auto x = chipsRow.getRight();
        for (int k = tags.size(); --k >= 0;)
        {
            // с запасом: шрифт Windows шире, чем мерили (тональность обрезалась)
            auto w = juce::jmax (k == 0 && song->key.isNotEmpty() ? 76 : 96,
                                 juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (16.0f, juce::Font::bold), tags[k]) + 36);
            auto chip = juce::Rectangle<int> (x - w, chipsRow.getBottom() - 46, w, 36);
            g.setColour (panel);
            g.fillRoundedRectangle (chip.toFloat(), 10);
            g.setColour (text);
            g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
            g.drawFittedText (tags[k], chip.reduced (8, 0), juce::Justification::centred, 1, 0.8f);
            x -= w + 8;
        }
    }

    // ----- аккорды и доли
    auto pos = engine.position();
    juce::String chord, next;
    juce::StringArray later;
    int toNext = 0, bar = 0, beat = 0;
    chordsAt (pos, chord, next, toNext, later);
    barAt (pos, bar, beat);
    auto ca = chordArea;
    auto beatsCard = ca.removeFromRight (200);
    ca.removeFromRight (16);
    auto nowCard = ca.removeFromLeft (ca.getWidth() * 14 / 24);
    ca.removeFromLeft (16);
    auto nextCard = ca;
    for (auto c : { nowCard, nextCard, beatsCard })
    {
        g.setColour (panel);
        g.fillRoundedRectangle (c.toFloat(), 20);
    }
    auto n = nowCard.reduced (26, 18);
    g.setColour (muted);
    g.setFont (juce::FontOptions (14.0f));
    g.drawText (u8 ("Сейчас"), n.removeFromTop (20), juce::Justification::topLeft);
    g.setColour (chord.isNotEmpty() ? accent : muted);
    g.setFont (juce::FontOptions (chord.isNotEmpty() ? (float) juce::jmin (140, n.getHeight()) : 40.0f, juce::Font::bold));
    g.drawFittedText (chord.isNotEmpty() ? chord : u8 ("без аккорда"), n, juce::Justification::centredLeft, 1, 0.5f);
    auto x = nextCard.reduced (26, 18);
    g.setColour (muted);
    g.setFont (juce::FontOptions (14.0f));
    g.drawText (next.isNotEmpty() && toNext > 0 ? u8 ("Дальше · через ") + juce::String (toNext) + (toNext == 1 ? u8 (" долю") : toNext < 5 ? u8 (" доли") : u8 (" долей"))
                                                : u8 ("Дальше"),
                x.removeFromTop (20), juce::Justification::topLeft);
    auto laterRow = x.removeFromBottom (26);
    g.setColour (text.withAlpha (0.8f));
    g.setFont (juce::FontOptions ((float) juce::jmin (96, x.getHeight()), juce::Font::bold));
    g.drawFittedText (next.isNotEmpty() ? next : juce::String (u8 ("—")), x, juce::Justification::centredLeft, 1, 0.5f);
    if (! later.isEmpty())
    {
        g.setColour (muted);
        g.setFont (juce::FontOptions (17.0f));
        g.drawText (u8 ("потом ") + later.joinIntoString (u8 (" · ")), laterRow, juce::Justification::centredLeft, true);
    }
    auto bc = beatsCard.reduced (16);
    g.setColour (muted);
    g.setFont (juce::FontOptions (14.0f));
    g.drawText (u8 ("Доля"), bc.removeFromTop (22), juce::Justification::centred);
    auto per = juce::jlimit (2, 7, engine.beatsPerBar());
    auto dot = juce::jmin (28, (bc.getWidth() - (per - 1) * 8) / per);
    auto dots = bc.withSizeKeepingCentre (per * dot + (per - 1) * 8, dot);
    for (int k = 1; k <= per; ++k)
    {
        auto d = dots.removeFromLeft (dot).toFloat();
        dots.removeFromLeft (8);
        g.setColour (k == beat && engine.isPlaying() ? (k == 1 ? accent : text) : line);
        g.fillEllipse (d);
    }
    g.setColour (text);
    g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    g.drawText (bar > 0 ? u8 ("такт ") + juce::String (bar) : juce::String(), bc.removeFromBottom (34), juce::Justification::centred);

    // ----- время
    auto p = progressArea;
    auto len = engine.length();
    auto track = p.removeFromTop (6).toFloat();
    g.setColour (panelHi);
    g.fillRoundedRectangle (track, 3);
    g.setColour (accent);
    g.fillRoundedRectangle (track.withWidth (len > 0 ? track.getWidth() * (float) juce::jlimit (0.0, 1.0, pos / len) : 0.0f), 3);
    p.removeFromTop (8);
    g.setFont (juce::FontOptions (30.0f, juce::Font::bold));
    g.setColour (text);
    g.drawText (engine.isCounting() ? u8 ("отсчёт…") : clock (pos), p, juce::Justification::centredLeft);
    g.setColour (muted);
    g.drawText (u8 ("−") + clock (juce::jmax (0.0, len - pos)), p, juce::Justification::centredRight);

    // ----- после песни
    g.setColour (muted);
    g.setFont (juce::FontOptions (14.0f));
    g.drawText (u8 ("После песни"), afterArea.withWidth (104), juce::Justification::centredLeft);
    if (countdown > 0)
    {
        g.setColour (accent);
        g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
        g.drawText (u8 ("Следующая — через ") + juce::String ((int) std::ceil (countdown)) + u8 (" с · Esc — подождать"),
                    afterArea, juce::Justification::centredRight);
    }

    // ----- дорожки
    auto mx = mixArea.reduced (16);
    g.setColour (panel);
    g.fillRect (mixArea.withTrimmedLeft (1));
    g.setColour (text);
    g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
    g.drawText (u8 ("Дорожки"), mx.removeFromTop (24), juce::Justification::centredLeft);
    auto outs = mx.removeFromBottom (110).toFloat();
    g.setColour (panelHi);
    g.fillRoundedRectangle (outs, 12);
    auto o = outs.reduced (12, 10).toNearestInt();
    g.setColour (text);
    g.setFont (juce::FontOptions (13.0f, juce::Font::bold));
    g.drawText (u8 ("Выходы"), o.removeFromTop (20), juce::Justification::centredLeft);
    g.setColour (muted);
    g.setFont (juce::FontOptions (12.0f));
    std::map<juce::String, int> perOut;
    if (lanes != nullptr)
        for (auto& l : *lanes)
            ++perOut[l.out.text()];
    for (auto& [out, count] : perOut)
    {
        if (o.getHeight() < 36)
            break;
        g.drawText (juce::String (count) + (count == 1 ? u8 (" дорожка") : count < 5 ? u8 (" дорожки") : u8 (" дорожек")) + u8 (" → ") + out,
                    o.removeFromTop (18), juce::Justification::centredLeft);
    }
    g.drawText (u8 ("Метроном → ") + engine.metroRoute().text(), o.removeFromTop (18), juce::Justification::centredLeft);

    if (locked)
    {
        g.setColour (accent.withAlpha (0.8f));
        g.setFont (juce::FontOptions (12.0f));
        g.drawText (u8 ("Экран заблокирован: работают пробел, PageDown/PageUp, Enter и педаль"), stageArea.withHeight (20),
                    juce::Justification::centredRight);
    }
}

// ---------------------------------------------------------------- подготовка: откуда брать

class PrepareConcert::Source : public juce::Component
{
public:
    explicit Source (PrepareConcert& p) : owner (p) {}
    struct Row { juce::String id, title, meta; bool local; };
    std::vector<Row> list;

    juce::String key = "all";                    // all, fav, pl:<id>

    void rebuild()
    {
        list.clear();
        // плейлист -- его песни по порядку; избранное -- только ★
        std::vector<const SongEntry*> songs;
        const Playlist* pl = nullptr;
        for (auto& p : owner.library.lists())
            if (key == "pl:" + p.id)
                pl = &p;
        if (pl != nullptr)
        {
            for (auto& id : pl->songs)
                for (auto& s : owner.library.songs())
                    if (s.id == id)
                        songs.push_back (&s);
        }
        else
            for (auto& s : owner.library.songs())
                if (key != "fav" || s.fav)
                    songs.push_back (&s);
        for (auto* s : songs)
            for (auto& e : s->sets)
                list.push_back ({ e.id, s->title, e.label, e.local });
        setSize (getWidth(), juce::jmax (40, (int) list.size() * 58));
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        for (int i = 0; i < (int) list.size(); ++i)
        {
            auto& r = list[(size_t) i];
            auto b = juce::Rectangle<int> (0, i * 58, getWidth(), 52);
            auto in = owner.order.contains (r.id);
            g.setColour (panelHi);
            g.fillRoundedRectangle (b.toFloat(), 10);
            auto plus = b.removeFromRight (44).withSizeKeepingCentre (32, 32);
            g.setColour (in ? line : accent.withAlpha (0.16f));
            g.fillRoundedRectangle (plus.toFloat(), 8);
            g.setColour (in ? muted : accent);
            g.setFont (juce::FontOptions (in ? 14.0f : 20.0f));
            g.drawText (in ? juce::String (u8 ("✓")) : juce::String ("+"), plus, juce::Justification::centred);
            auto t = b.reduced (10, 7);
            g.setColour (text);
            g.setFont (juce::FontOptions (13.5f, juce::Font::bold));
            g.drawText (r.title, t.removeFromTop (19), juce::Justification::centredLeft, true);
            g.setColour (muted);
            g.setFont (juce::FontOptions (12.0f));
            g.drawText (r.meta + (r.local ? juce::String() : u8 (" · скачать")), t, juce::Justification::centredLeft, true);
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        auto i = e.y / 58;
        if (! juce::isPositiveAndBelow (i, (int) list.size()) || e.mouseWasDraggedSinceMouseDown())
            return;
        auto id = list[(size_t) i].id;
        if (owner.order.contains (id))
            return;
        owner.order.add (id);
        if (! list[(size_t) i].local && owner.onDownload)
            owner.onDownload (id);
        owner.changed();
    }

    void mouseDoubleClick (const juce::MouseEvent&) override {}

private:
    PrepareConcert& owner;
};

// ---------------------------------------------------------------- подготовка: порядок

class PrepareConcert::Order : public juce::Component
{
public:
    explicit Order (PrepareConcert& p) : owner (p) {}
    static constexpr int rowH = 58, gapH = 8;
    std::vector<StageItem> items;
    juce::OwnedArray<juce::ComboBox> afters;
    int dragFrom = -1, dragTo = -1;

    void rebuild()
    {
        items.clear();
        afters.clear();
        for (int i = 0; i < owner.order.size(); ++i)
        {
            auto id = owner.order[i];
            items.push_back (owner.describe != nullptr ? owner.describe (id) : StageItem());
            auto* box = afters.add (new juce::ComboBox());
            auto names = Concert::afterNames();
            for (int k = 0; k < names.size(); ++k)
                box->addItem (k == Concert::autoNext ? u8 ("Сама через ") + juce::String (owner.concert.gap) + u8 (" с") : names[k], k + 1);
            box->setSelectedId (owner.concert.afterOf (id) + 1, juce::dontSendNotification);
            box->setTooltip (u8 ("Что делать, когда песня кончится"));
            box->onChange = [this, box, id] {
                owner.concert.after[id] = box->getSelectedId() - 1;
                // список строится заново -- не из обработчика самого списка
                juce::Component::SafePointer<PrepareConcert> safe (&owner);
                juce::MessageManager::callAsync ([safe] { if (safe != nullptr) safe->changed(); });
            };
            addAndMakeVisible (box);
        }
        setSize (getWidth(), juce::jmax (60, (int) items.size() * (rowH + gapH) + 4));
        resized();
        repaint();
    }

    juce::Rectangle<int> rowBounds (int i) const { return { 0, i * (rowH + gapH), getWidth(), rowH }; }
    int afterX() const { return getWidth() - 34 - 96 - 10 - 136; }

    void resized() override
    {
        for (int i = 0; i < afters.size(); ++i)
            afters[i]->setBounds (afterX(), rowBounds (i).getY() + 13, 136, 32);
    }

    void paint (juce::Graphics& g) override
    {
        auto keyX = afterX() - 10 - 72, lenX = keyX - 8 - 44;
        for (int i = 0; i < (int) items.size(); ++i)
        {
            auto& it = items[(size_t) i];
            auto b = rowBounds (i);
            g.setColour (dragFrom == i ? panelHi.brighter (0.06f) : panelHi);
            g.fillRoundedRectangle (b.toFloat(), 12);
            // ⠿
            g.setColour (muted.withAlpha (0.6f));
            for (int row = 0; row < 3; ++row)
                for (int col = 0; col < 2; ++col)
                    g.fillEllipse ((float) b.getX() + 12 + col * 5, (float) b.getCentreY() - 8 + row * 6, 2.5f, 2.5f);
            g.setColour (muted);
            g.setFont (juce::FontOptions (13.0f));
            g.drawText (juce::String (i + 1), b.getX() + 26, b.getY(), 24, rowH, juce::Justification::centredRight);
            auto t = juce::Rectangle<int> (b.getX() + 62, b.getY() + 9, lenX - 72 - b.getX(), rowH - 18);
            g.setColour (text);
            g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
            g.drawText (it.title, t.removeFromTop (20), juce::Justification::centredLeft, true);
            g.setColour (muted);
            g.setFont (juce::FontOptions (12.0f));
            g.drawText (it.version, t, juce::Justification::centredLeft, true);
            g.setColour (text);
            g.setFont (juce::FontOptions (13.0f));
            g.drawText (it.seconds > 0 ? clock (it.seconds) : juce::String (u8 ("—")), lenX, b.getY(), 46, rowH, juce::Justification::centredLeft);
            juce::String kb = it.key;
            if (it.bpm > 0)
                kb << (kb.isNotEmpty() ? u8 (" · ") : "") << juce::roundToInt (it.bpm);
            g.drawText (kb, keyX, b.getY(), 72, rowH, juce::Justification::centredLeft, true);
            // загрузка
            auto load = juce::Rectangle<int> (afterX() + 146, b.getY() + 14, 96, rowH - 28);
            auto state = ! it.local ? u8 ("нужно скачать") : it.ready > 0.99f ? u8 ("в памяти") : u8 ("загружается");
            auto c = ! it.local ? bad : it.ready > 0.99f ? good : accent;
            g.setColour (c);
            g.setFont (juce::FontOptions (12.0f));
            g.drawText (state, load.removeFromTop (16), juce::Justification::centredLeft);
            auto bar = load.removeFromTop (6).withY (load.getY() + 2).toFloat().withHeight (4);
            g.setColour (line);
            g.fillRoundedRectangle (bar, 2);
            g.setColour (c);
            g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * (it.local ? it.ready : 0.0f)), 2);
            // ×
            g.setColour (muted);
            g.setFont (juce::FontOptions (17.0f));
            g.drawText (u8 ("×"), removeArea (i), juce::Justification::centred);
        }
        if (dragFrom >= 0 && dragTo >= 0)
        {
            g.setColour (accent);
            g.fillRect (0, dragTo * (rowH + gapH) - gapH / 2 - 2, getWidth(), 3);
        }
        if (items.empty())
        {
            g.setColour (muted);
            g.setFont (juce::FontOptions (15.0f));
            g.drawFittedText (u8 ("Добавьте песни слева кнопкой «+» — по порядку концерта.\nПорядок меняется перетаскиванием за ⠿."),
                              getLocalBounds().withHeight (80), juce::Justification::centred, 3);
        }
    }

    juce::Rectangle<int> removeArea (int i) const { return rowBounds (i).removeFromRight (34); }

    void mouseDown (const juce::MouseEvent& e) override
    {
        auto i = e.y / (rowH + gapH);
        if (! juce::isPositiveAndBelow (i, (int) items.size()))
            return;
        if (removeArea (i).contains (e.getPosition()))
        {
            owner.order.remove (i);
            owner.changed();
            return;
        }
        if (e.x < 60)
            dragFrom = i;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragFrom < 0)
            return;
        dragTo = juce::jlimit (0, (int) items.size(), (e.y + (rowH + gapH) / 2) / (rowH + gapH));
        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (dragFrom >= 0 && dragTo >= 0 && dragTo != dragFrom && dragTo != dragFrom + 1)
        {
            auto id = owner.order[dragFrom];
            owner.order.remove (dragFrom);
            owner.order.insert (dragTo > dragFrom ? dragTo - 1 : dragTo, id);
            dragFrom = dragTo = -1;
            owner.changed();
            return;
        }
        dragFrom = dragTo = -1;
        repaint();
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        setMouseCursor (e.x < 60 && e.y % (rowH + gapH) < rowH ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
    }

private:
    PrepareConcert& owner;
};

// ---------------------------------------------------------------- подготовка концерта

PrepareConcert::PrepareConcert (Library& lib, Concert& c, juce::StringArray& o) : library (lib), concert (c), order (o)
{
    title.setText (u8 ("Подготовка концерта"), juce::dontSendNotification);
    title.setFont (juce::FontOptions (24.0f, juce::Font::bold));
    intro.setText (u8 ("Соберите песни по порядку — программа заранее загрузит все дорожки в память, и песни сменятся за секунду."),
                   juce::dontSendNotification);
    intro.setColour (juce::Label::textColourId, muted);
    nameL.setText (u8 ("Название"), juce::dontSendNotification);
    nameL.setColour (juce::Label::textColourId, muted);
    nameL.setFont (juce::FontOptions (12.0f));
    name.setText (concert.name, juce::dontSendNotification);
    name.setFont (juce::FontOptions (15.0f));
    name.setIndents (10, 9);
    name.onTextChange = [this] { concert.name = name.getText().trim(); if (onChanged) onChanged(); };
    for (auto* l : { &title, &intro, &nameL, &report })
        addAndMakeVisible (l);
    addAndMakeVisible (name);
    report.setColour (juce::Label::textColourId, muted);
    report.setFont (juce::FontOptions (12.5f));
    report.setJustificationType (juce::Justification::topLeft);

    source = std::make_unique<Source> (*this);
    rows = std::make_unique<Order> (*this);
    sourceView.setViewedComponent (source.get(), false);
    sourceFilter.addItem (u8 ("Все песни"), 1);
    sourceFilter.addItem (u8 ("★ Избранное"), 2);
    if (! library.lists().empty())
        sourceFilter.addSectionHeading (u8 ("Мои плейлисты"));
    for (size_t i = 0; i < library.lists().size(); ++i)
        sourceFilter.addItem (u8 ("♫ ") + library.lists()[i].name, 10 + (int) i);
    sourceFilter.setSelectedId (1, juce::dontSendNotification);
    sourceFilter.onChange = [this] {
        auto id = sourceFilter.getSelectedId();
        source->key = id == 2 ? juce::String ("fav")
                    : id >= 10 && id - 10 < (int) library.lists().size() ? "pl:" + library.lists()[(size_t) id - 10].id
                                                                          : juce::String ("all");
        addAllBtn.setButtonText (id == 2 ? u8 ("+ Всё избранное") : id >= 10 ? u8 ("+ Весь плейлист") : u8 ("+ Все песни"));
        source->rebuild();
    };
    addAllBtn.setButtonText (u8 ("+ Все песни"));
    addAllBtn.setTooltip (u8 ("Все песни списка — в конец концерта, по порядку (из плейлиста — как на сайте)"));
    addAllBtn.onClick = [this] {
        for (auto& id : library.filtered (source->key))
            if (! order.contains (id))
            {
                order.add (id);
                if (auto* e = library.find (id); e != nullptr && ! e->local && onDownload)
                    onDownload (id);
            }
        changed();
    };
    addAndMakeVisible (sourceFilter);
    addAndMakeVisible (addAllBtn);
    rowsView.setViewedComponent (rows.get(), false);
    sourceView.setScrollBarsShown (true, false);
    rowsView.setScrollBarsShown (true, false);
    addAndMakeVisible (sourceView);
    addAndMakeVisible (rowsView);

    autoAll.setButtonText (u8 ("Следующая начинается сама"));
    autoAll.setTooltip (u8 ("Для всех песен сразу. У каждой можно поменять в списке («Потом»)"));
    autoAll.onClick = [this] {
        for (auto& id : order)
            concert.after[id] = autoAll.getToggleState() ? Concert::autoNext : Concert::stop;
        changed();
    };
    for (int s : { 0, 3, 5, 8, 10, 15, 20, 30, 60 })
        gap.addItem (s == 0 ? u8 ("сразу") : u8 ("через ") + juce::String (s) + u8 (" с"), s + 1);
    gap.setSelectedId (concert.gap + 1, juce::dontSendNotification);
    if (gap.getSelectedId() == 0)
        gap.setSelectedId (9, juce::dontSendNotification);
    gap.setTooltip (u8 ("Пауза перед следующей песней, если она начинается сама"));
    gap.onChange = [this] { concert.gap = gap.getSelectedId() - 1; changed(); };
    countIn.setButtonText (u8 ("Отсчёт 1 такт перед песней"));
    countIn.setToggleState (concert.countIn, juce::dontSendNotification);
    countIn.onClick = [this] { concert.countIn = countIn.getToggleState(); changed(); };
    checkBtn.setButtonText (u8 ("Проверить все файлы"));
    checkBtn.setTooltip (u8 ("Открыть каждую дорожку каждой песни: всё ли на месте и читается"));
    checkBtn.onClick = [this] { check(); };
    startBtn.primary = true;
    startBtn.onClick = [this] { if (onStart) onStart(); };
    for (auto* comp : std::initializer_list<juce::Component*> { &autoAll, &gap, &countIn, &checkBtn, &startBtn })
        addAndMakeVisible (comp);
    setSize (1180, 720);
    startTimerHz (4);
}

PrepareConcert::~PrepareConcert()
{
    stopTimer();
    sourceView.setViewedComponent (nullptr, false);
    rowsView.setViewedComponent (nullptr, false);
}

void PrepareConcert::rebuild()
{
    source->setSize (sourceView.getWidth() - sourceView.getScrollBarThickness(), source->getHeight());
    rows->setSize (rowsView.getWidth() - rowsView.getScrollBarThickness(), rows->getHeight());
    source->rebuild();
    rows->rebuild();
    autoAll.setToggleState (! order.isEmpty() && std::all_of (order.begin(), order.end(), [this] (auto& id) {
                                return concert.afterOf (id) == Concert::autoNext;
                            }),
                            juce::dontSendNotification);
    startBtn.setEnabled (! order.isEmpty());
    repaint();
}

void PrepareConcert::changed()
{
    if (onChanged)
        onChanged();
    rebuild();
}

void PrepareConcert::timerCallback()
{
    // загрузка в память идёт фоном -- полоски растут
    bool any = false;
    for (auto& it : rows->items)
        if (it.local && it.ready < 0.999f && filesOf != nullptr)
        {
            auto r = FileCache::shared().readiness (filesOf (it.id));
            if (std::abs (r - it.ready) > 0.001f)
            {
                it.ready = r;
                any = true;
            }
        }
    if (any)
    {
        rows->repaint();
        repaint (statsArea.getUnion (loadArea));
    }
}

void PrepareConcert::check()
{
    int songs = 0, files = 0;
    juce::StringArray problems;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    for (auto& id : order)
    {
        auto it = describe != nullptr ? describe (id) : StageItem {};
        if (! it.local)
        {
            problems.add (it.title + u8 (": не скачана"));
            continue;
        }
        ++songs;
        for (auto& f : filesOf != nullptr ? filesOf (id) : juce::Array<juce::File>())
        {
            ++files;
            std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (f));
            if (r == nullptr || r->lengthInSamples <= 0)
                problems.add (it.title + u8 (": не читается ") + f.getFileName());
        }
    }
    report.setColour (juce::Label::textColourId, problems.isEmpty() ? good : bad);
    report.setText (problems.isEmpty() ? u8 ("Всё в порядке: ") + juce::String (songs) + u8 (" песен, ") + juce::String (files) + u8 (" файлов читаются.")
                                       : problems.joinIntoString ("\n"),
                    juce::dontSendNotification);
}

void PrepareConcert::resized()
{
    auto r = getLocalBounds();
    auto head = r.removeFromTop (86).reduced (24, 16);
    auto nameBox = head.removeFromRight (320);
    nameL.setBounds (nameBox.removeFromTop (18));
    name.setBounds (nameBox.removeFromTop (36));
    head.removeFromRight (16);
    title.setBounds (head.removeFromTop (32));
    intro.setBounds (head);

    auto left = r.removeFromLeft (270).reduced (14);
    left.removeFromTop (30);
    sourceFilter.setBounds (left.removeFromTop (32));
    left.removeFromTop (8);
    addAllBtn.setBounds (left.removeFromBottom (34));
    left.removeFromBottom (8);
    sourceView.setBounds (left);
    auto right = r.removeFromRight (276).reduced (14);
    right.removeFromTop (30);
    statsArea = right.removeFromTop (156);
    right.removeFromTop (10);
    loadArea = right.removeFromTop (56);
    right.removeFromTop (10);
    auto settingsBox = right.removeFromTop (118).reduced (12, 10);
    settingsBox.removeFromTop (20);
    autoAll.setBounds (settingsBox.removeFromTop (26));
    gap.setBounds (settingsBox.removeFromTop (30).withTrimmedLeft (26).withWidth (150).reduced (0, 2));
    countIn.setBounds (settingsBox.removeFromTop (26));
    right.removeFromTop (10);
    checkBtn.setBounds (right.removeFromTop (38));
    right.removeFromTop (6);
    startBtn.setBounds (right.removeFromBottom (52));
    right.removeFromBottom (8);
    report.setBounds (right);

    auto mid = r.reduced (20, 16);
    mid.removeFromTop (30);
    rowsView.setBounds (mid);
    rebuild();
}

void PrepareConcert::paint (juce::Graphics& g)
{
    g.fillAll (panel);
    g.setColour (line);
    g.drawHorizontalLine (86, 0, (float) getWidth());
    g.drawVerticalLine (270, 86, (float) getHeight());
    g.drawVerticalLine (getWidth() - 276, 86, (float) getHeight());
    g.setColour (bg.interpolatedWith (panel, 0.5f));
    g.fillRect (getWidth() - 275, 87, 275, getHeight() - 87);

    g.setColour (text);
    g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
    g.drawText (u8 ("Песни"), 14, 96, 240, 22, juce::Justification::centredLeft);
    g.drawText (u8 ("Порядок концерта"), rowsView.getX(), 96, 200, 22, juce::Justification::centredLeft);
    g.drawText (u8 ("Готовность"), getWidth() - 262, 96, 240, 22, juce::Justification::centredLeft);
    // шапка колонок
    auto ox = rowsView.getX();
    auto rw = rows->getWidth();
    auto ax = ox + rows->afterX();
    g.setColour (muted);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText (u8 ("Длина"), ax - 10 - 72 - 8 - 44, 98, 44, 20, juce::Justification::centredLeft);
    g.drawText (u8 ("Тон · темп"), ax - 10 - 72, 98, 72, 20, juce::Justification::centredLeft);
    g.drawText (u8 ("Потом"), ax, 98, 136, 20, juce::Justification::centredLeft);
    g.drawText (u8 ("Загрузка"), ox + rw - 34 - 96, 98, 96, 20, juce::Justification::centredLeft);

    // итоги
    double total = 0;
    int ready = 0, local = 0;
    for (auto& it : rows->items)
    {
        total += it.seconds;
        local += it.local ? 1 : 0;
        ready += it.local && it.ready > 0.99f ? 1 : 0;
    }
    auto withGaps = total + (double) juce::jmax (0, (int) rows->items.size() - 1) * concert.gap;
    auto gb = [] (juce::int64 b) { return juce::String ((double) b / (1024.0 * 1024 * 1024), 1).replace (".", ",") + u8 (" ГБ"); };
    auto& cache = FileCache::shared();
    struct Tile { juce::String big, small; juce::Colour c; };
    Tile tiles[] = { { juce::String ((int) rows->items.size()), u8 ("песен"), text },
                     { juce::String (juce::roundToInt (withGaps / 60)) + u8 (" мин"), u8 ("с паузами"), text },
                     { juce::String (ready), u8 ("в памяти"), good },
                     { gb (cache.bytesUsed()), u8 ("из ") + gb (cache.bytesBudget()) + u8 (" можно"), text } };
    auto s = statsArea;
    for (int k = 0; k < 4; ++k)
    {
        auto cell = juce::Rectangle<int> (s.getX() + (k % 2) * (s.getWidth() / 2 + 4), s.getY() + (k / 2) * 78, s.getWidth() / 2 - 4, 70);
        g.setColour (panel);
        g.fillRoundedRectangle (cell.toFloat(), 12);
        auto in = cell.reduced (12, 10);
        g.setColour (tiles[k].c);
        g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        g.drawText (tiles[k].big, in.removeFromTop (28), juce::Justification::centredLeft);
        g.setColour (muted);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText (tiles[k].small, in, juce::Justification::centredLeft, true);
    }
    // общая загрузка
    float sum = 0;
    for (auto& it : rows->items)
        sum += it.local ? it.ready : 0.0f;
    auto part = local > 0 ? sum / (float) local : 0.0f;
    auto la = loadArea;
    g.setColour (text);
    g.setFont (juce::FontOptions (13.5f));
    g.drawText (cache.overBudget() ? u8 ("Не всё влезло в память — остальное с диска") : u8 ("Загружаем в память"),
                la.removeFromTop (20), juce::Justification::centredLeft);
    auto bar = la.removeFromTop (8).toFloat();
    g.setColour (line);
    g.fillRoundedRectangle (bar, 4);
    g.setColour (cache.overBudget() ? accent : good);
    g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * part), 4);
    g.setColour (muted);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText (local == 0 ? u8 ("Песен на компьютере нет") : juce::String (juce::roundToInt (part * 100)) + u8 ("% — ") + juce::String (ready) + u8 (" из ") + juce::String (local) + u8 (" песен готовы"),
                la, juce::Justification::centredLeft);
    // настройки
    auto box = autoAll.getBounds().getUnion (countIn.getBounds()).expanded (12, 10).withTrimmedTop (-20).toFloat();
    g.setColour (panel);
    g.fillRoundedRectangle (box, 12);
    g.setColour (text);
    g.setFont (juce::FontOptions (13.0f, juce::Font::bold));
    g.drawText (u8 ("Для всех песен"), box.reduced (12, 8).withHeight (18), juce::Justification::centredLeft);
}
