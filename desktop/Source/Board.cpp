#include "Board.h"

using namespace ui;

// ---------------------------------------------------------------- волны

// Волны дорожек считаются один раз и лежат на диске рядом с песнями:
// второе открытие -- мгновенно даже на слабом ноутбуке
class Board::Thumbs : public juce::AudioThumbnailCache
{
public:
    explicit Thumbs (juce::AudioFormatManager& f) : juce::AudioThumbnailCache (64), formats (f)
    {
        dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                  .getChildFile ("NASLUX Stage").getChildFile ("waves");
        dir.createDirectory();
    }

    juce::AudioThumbnail* get (const juce::File& file)
    {
        auto key = file.getFullPathName();
        auto& t = made[key];
        if (t == nullptr)
        {
            t = std::make_unique<juce::AudioThumbnail> (1024, formats, *this);
            t->setSource (new juce::FileInputSource (file, true));
        }
        return t.get();
    }

    void saveNewlyFinishedThumbnail (const juce::AudioThumbnailBase& thumb, juce::int64 hash) override
    {
        juce::FileOutputStream out (dir.getChildFile (juce::String::toHexString (hash)));
        if (out.openedOk())
        {
            out.setPosition (0);
            out.truncate();
            thumb.saveTo (out);
        }
    }

    bool loadNewThumb (juce::AudioThumbnailBase& thumb, juce::int64 hash) override
    {
        juce::FileInputStream in (dir.getChildFile (juce::String::toHexString (hash)));
        return in.openedOk() && thumb.loadFrom (in);
    }

private:
    juce::AudioFormatManager& formats;
    juce::File dir;
    std::map<juce::String, std::unique_ptr<juce::AudioThumbnail>> made;
};

// ---------------------------------------------------------------- линейка

class Board::Ruler : public juce::Component
{
public:
    explicit Ruler (Board& b) : board (b) { setRepaintsOnMouseActivity (false); }

    void paint (juce::Graphics& g) override
    {
        auto w = getWidth(), h = getHeight();
        g.setColour (panel);
        g.fillRect (getLocalBounds());
        auto* song = board.song;
        auto top = h / 2;
        g.setFont (juce::FontOptions (12.0f));
        if (song != nullptr && ! song->downbeats.empty())
        {
            // такты: подпись -- не чаще, чем каждые 34 пикселя
            auto& d = song->downbeats;
            int every = 1;
            if (d.size() > 1)
            {
                auto px = board.xOf (d[1], w) - board.xOf (d[0], w);
                while (px * every < 34.0f && every < 512)
                    every *= 2;
            }
            if (board.engine.hasBeats())
                for (auto b : song->beats)
                {
                    auto x = board.xOf (b, w);
                    if (x < 0 || x > w)
                        continue;
                    if (d.size() > 1 && board.xOf (d[1], w) - board.xOf (d[0], w) > 60)
                    {
                        g.setColour (line);
                        g.drawVerticalLine ((int) x, (float) top - 5, (float) top);
                    }
                }
            for (size_t i = 0; i < d.size(); ++i)
            {
                auto x = board.xOf (d[i], w);
                if (x < -40 || x > w)
                    continue;
                if (i % (size_t) every == 0)
                {
                    g.setColour (muted.withAlpha (0.8f));
                    g.drawVerticalLine ((int) x, 2.0f, (float) top);
                    g.setColour (text.withAlpha (0.85f));
                    g.drawText (juce::String ((int) i + 1), (int) x + 3, 1, 40, top - 4, juce::Justification::centredLeft);
                }
            }
        }
        else
        {
            // разметки нет -- секунды
            auto step = 1.0;
            while (board.xOf (step, w) - board.xOf (0, w) < 50 && step < 600)
                step *= 2;
            for (double t = std::floor (board.viewStart / step) * step; t < board.viewStart + board.shownLen(); t += step)
            {
                auto x = board.xOf (t, w);
                g.setColour (muted.withAlpha (0.8f));
                g.drawVerticalLine ((int) x, 2.0f, (float) top);
                g.setColour (text.withAlpha (0.85f));
                g.drawText (clock (t), (int) x + 3, 1, 50, top - 4, juce::Justification::centredLeft);
            }
        }
        // аккорды
        g.setColour (bg);
        g.fillRect (0, top, w, h - top);
        if (song != nullptr)
        {
            juce::Font font (juce::FontOptions (13.0f, juce::Font::bold));
            g.setFont (font);
            float lastRight = -1000.0f;
            for (auto& c : song->chords)
            {
                auto x0 = board.xOf (c.start, w), x1 = board.xOf (c.end, w);
                if (x1 < 0 || x0 > w)
                    continue;
                g.setColour (line);
                g.drawVerticalLine ((int) x0, (float) top + 3, (float) h - 3);
                // подпись -- если не налезает на предыдущую (мелко -- через одну)
                auto tw = juce::GlyphArrangement::getStringWidth (font, c.name) + 6.0f;
                if (x0 + 3 >= lastRight)
                {
                    g.setColour (accent);
                    g.drawText (c.name, (int) x0 + 3, top, (int) tw, h - top, juce::Justification::centredLeft, false);
                    lastRight = x0 + 3 + tw;
                }
            }
        }
        g.setColour (line);
        g.drawHorizontalLine (h - 1, 0, (float) w);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        downT = board.tOf ((float) e.x, getWidth());
        dragged = false;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (std::abs (e.getDistanceFromDragStartX()) < 5)
            return;
        dragged = true;
        auto t = juce::jlimit (0.0, board.length(), board.tOf ((float) e.x, getWidth()));
        auto a = juce::jmin (downT, t), b = juce::jmax (downT, t);
        // выделение -- по тактам, если они есть (Shift -- точно, как ведёте)
        if (! e.mods.isShiftDown())
            a = board.snap (a, false), b = board.snap (b, false);
        liveA = a, liveB = b;
        board.drag.kind = Drag::region;
        board.setRegionLive (a, b);
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        board.drag.kind = Drag::none;
        if (dragged)
        {
            board.setRegion (liveA, liveB);       // по линейке -- сразу петля, как раньше
            board.engine.loopOn = board.hasRegion();
            board.viewChanged();
        }
        else if (e.getNumberOfClicks() < 2)
            board.seekTo (juce::jlimit (0.0, board.length(), board.tOf ((float) e.x, getWidth())));
    }

    void mouseDoubleClick (const juce::MouseEvent&) override { board.deselect(); }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        board.mouseWheelMove (e.getEventRelativeTo (&board), w);
    }

private:
    Board& board;
    double downT = 0, liveA = 0, liveB = 0;
    bool dragged = false;
};

// ---------------------------------------------------------------- курсор и выделение

class Board::Overlay : public juce::Component
{
public:
    explicit Overlay (Board& b) : board (b) { setInterceptsMouseClicks (false, false); }

    void paint (juce::Graphics& g) override
    {
        auto w = getWidth(), h = getHeight();
        if (board.hasRegion())
        {
            auto x0 = board.xOf (board.regionStart(), w), x1 = board.xOf (board.regionEnd(), w);
            auto on = board.engine.loopOn.load();
            g.setColour (on ? loop : loop.withMultipliedAlpha (0.55f));
            g.fillRect (juce::Rectangle<float> (x0, 0, x1 - x0, (float) h));
            g.setColour (juce::Colour (0xff84c5ff).withAlpha (on ? 0.95f : 0.5f));
            g.drawVerticalLine ((int) x0, 0, (float) h);
            g.drawVerticalLine ((int) x1, 0, (float) h);
        }
        auto x = board.xOf (board.engine.position(), w);
        if (x >= 0 && x <= w)
        {
            g.setColour (accent);
            g.fillRect (juce::Rectangle<float> (x - 1.0f, 0, 2.0f, (float) h));
        }
        lastX = (int) x;
    }

    void cursorAt (int newX)
    {
        if (newX == lastX)
            return;
        repaint (lastX - 3, 0, 7, getHeight());
        repaint (newX - 3, 0, 7, getHeight());
        lastX = newX;
    }

    int lastX = -100;

private:
    Board& board;
};

// ---------------------------------------------------------------- эффекты дорожки

class Board::FxPanel : public juce::Component
{
public:
    FxPanel (Board& b, int i) : board (b), index (i)
    {
        auto& fx = board.lanes[(size_t) i].fx;
        title.setText (u8 ("Эффекты: ") + board.lanes[(size_t) i].label, juce::dontSendNotification);
        title.setFont (juce::FontOptions (15.0f, juce::Font::bold));
        addAndMakeVisible (title);
        auto names = FxSpec::presetNames();
        for (int k = 0; k < names.size(); ++k)
            preset.addItem (names[k], k + 1);
        preset.setSelectedId (fx.preset + 1, juce::dontSendNotification);
        preset.setTooltip (u8 ("Готовая обработка — как «Эффекты» в мультитреке сайта"));
        preset.onChange = [this] { apply(); };
        addAndMakeVisible (preset);
        struct K { juce::Slider* s; juce::Label* l; const char* name; float v; double lo, hi; };
        for (auto k : { K { &low, &lowL, "Низ", fx.low, -12, 12 }, K { &mid, &midL, "Середина", fx.mid, -12, 12 },
                        K { &high, &highL, "Верх", fx.high, -12, 12 }, K { &rev, &revL, "Эхо зала", fx.reverb, 0, 1 } })
        {
            k.l->setText (u8 (k.name), juce::dontSendNotification);
            k.l->setColour (juce::Label::textColourId, muted);
            addAndMakeVisible (k.l);
            k.s->setSliderStyle (juce::Slider::LinearHorizontal);
            k.s->setTextBoxStyle (juce::Slider::TextBoxRight, false, 64, 22);
            k.s->setRange (k.lo, k.hi, k.hi > 1 ? 0.5 : 0.01);
            k.s->setValue (k.v, juce::dontSendNotification);
            k.s->setDoubleClickReturnValue (true, 0.0);
            if (k.hi > 1)
                k.s->setTextValueSuffix (u8 (" дБ"));
            k.s->onValueChange = [this] { apply(); };
            addAndMakeVisible (k.s);
        }
        comp.setButtonText (u8 ("Компрессор — ровнее громкость"));
        comp.setToggleState (fx.comp, juce::dontSendNotification);
        comp.onClick = [this] { apply(); };
        addAndMakeVisible (comp);
        reset.setButtonText (u8 ("Без эффектов"));
        reset.onClick = [this] {
            preset.setSelectedId (1, juce::dontSendNotification);
            for (auto* s : { &low, &mid, &high, &rev })
                s->setValue (0.0, juce::dontSendNotification);
            comp.setToggleState (false, juce::dontSendNotification);
            apply();
        };
        addAndMakeVisible (reset);
        setSize (380, 290);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (14);
        title.setBounds (r.removeFromTop (24));
        r.removeFromTop (6);
        preset.setBounds (r.removeFromTop (28));
        r.removeFromTop (10);
        for (auto [s, l] : { std::pair<juce::Slider*, juce::Label*> { &low, &lowL }, { &mid, &midL }, { &high, &highL }, { &rev, &revL } })
        {
            auto row = r.removeFromTop (28);
            l->setBounds (row.removeFromLeft (90));
            s->setBounds (row);
            r.removeFromTop (4);
        }
        r.removeFromTop (4);
        comp.setBounds (r.removeFromTop (26));
        r.removeFromTop (8);
        reset.setBounds (r.removeFromTop (28).removeFromLeft (140));
    }

private:
    Board& board;
    int index;
    juce::Label title, lowL, midL, highL, revL;
    juce::ComboBox preset;
    juce::Slider low, mid, high, rev;
    juce::ToggleButton comp;
    juce::TextButton reset;

    void apply()
    {
        if (! juce::isPositiveAndBelow (index, (int) board.lanes.size()))
            return;
        auto& fx = board.lanes[(size_t) index].fx;
        fx.preset = preset.getSelectedId() - 1;
        fx.low = (float) low.getValue();
        fx.mid = (float) mid.getValue();
        fx.high = (float) high.getValue();
        fx.reverb = (float) rev.getValue();
        fx.comp = comp.getToggleState();
        board.laneChanged (index, this);
    }
};

// ---------------------------------------------------------------- дорожка

class Board::LaneRow : public juce::Component, private juce::ChangeListener
{
public:
    LaneRow (Board& b, int i) : index (i), board (b)
    {
        auto& lane = ln();
        name.setText (lane.label, juce::dontSendNotification);
        name.setColour (juce::Label::textColourId, text);
        name.setFont (juce::FontOptions (14.0f, juce::Font::bold));
        name.setMinimumHorizontalScale (0.8f);
        name.setEditable (false, true, false);
        name.setTooltip (u8 ("Двойной щелчок — переименовать, правый — меню дорожки"));
        name.onTextChange = [this] {
            auto fresh = name.getText().trim();
            auto i2 = index;
            if (fresh.isNotEmpty() && fresh != ln().label)
                board.edit ([i2, fresh] (std::vector<Lane>& l) { l[(size_t) i2].label = fresh; }, u8 ("Переименовано"));
        };
        name.addMouseListener (this, false);
        addAndMakeVisible (name);

        for (auto* btn : { &muteBtn, &soloBtn })
        {
            btn->setClickingTogglesState (true);
            btn->setColour (juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
            btn->setColour (juce::TextButton::textColourOffId, muted);
            addAndMakeVisible (btn);
        }
        muteBtn.setButtonText ("M");
        soloBtn.setButtonText ("S");
        muteBtn.setTooltip (u8 ("Заглушить дорожку"));
        soloBtn.setTooltip (u8 ("Только эта дорожка (можно несколько)"));
        muteBtn.setColour (juce::TextButton::buttonOnColourId, bad);
        muteBtn.setColour (juce::TextButton::textColourOnId, juce::Colour (0xff2b1010));
        muteBtn.setToggleState (lane.mute, juce::dontSendNotification);
        soloBtn.setToggleState (lane.solo, juce::dontSendNotification);
        muteBtn.onClick = [this] { ln().mute = muteBtn.getToggleState(); board.laneChanged (index, this); board.rebuildLanesLook(); };
        soloBtn.onClick = [this] { ln().solo = soloBtn.getToggleState(); board.laneChanged (index, this); board.rebuildLanesLook(); };

        vol.setSliderStyle (juce::Slider::LinearHorizontal);
        vol.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        vol.setRange (0.0, 1.5, 0.01);
        vol.setValue (lane.gain, juce::dontSendNotification);
        vol.setDoubleClickReturnValue (true, 1.0);
        vol.setPopupDisplayEnabled (true, true, nullptr);
        vol.textFromValueFunction = gainText;
        vol.setTooltip (u8 ("Громкость (двойной щелчок — как было)"));
        vol.onValueChange = [this] { ln().gain = (float) vol.getValue(); board.laneChanged (index, this); };
        addAndMakeVisible (vol);

        out.setTooltip (u8 ("Выход звуковой карты для этой дорожки"));
        out.onChange = [this] { ln().out = Route::fromId (out.getSelectedId()); board.laneChanged (index, this); };
        addAndMakeVisible (out);
        refreshRoutes();
        restyle();
        for (auto& c : lane.clips)
            if (auto* t = board.thumbFor (c.file); t != nullptr && std::find (watched.begin(), watched.end(), t) == watched.end())
            {
                t->addChangeListener (this);
                watched.push_back (t);
            }
        setRepaintsOnMouseActivity (false);
    }

    ~LaneRow() override
    {
        for (auto* t : watched)
            t->removeChangeListener (this);
    }

    static juce::String gainText (double v)
    {
        return v < 0.001 ? u8 ("тишина") : juce::String (juce::Decibels::gainToDecibels (v), 1) + u8 (" дБ");
    }

    Lane& ln() { return board.lanes[(size_t) index]; }
    juce::Colour colour() { return laneColour (ln().color, index); }

    // цвет дорожки и ручки -- из темы
    void restyle()
    {
        auto c = colour();
        vol.setColour (juce::Slider::trackColourId, c);
        vol.setColour (juce::Slider::thumbColourId, c);
        vol.setColour (juce::Slider::backgroundColourId, panelHi);
        out.setColour (juce::ComboBox::backgroundColourId, juce::Colours::transparentBlack);
        out.setColour (juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
        out.setColour (juce::ComboBox::textColourId, muted);
        soloBtn.setColour (juce::TextButton::buttonOnColourId, accent);
        soloBtn.setColour (juce::TextButton::textColourOnId, ink);
        name.setColour (juce::Label::textColourId, text);
        repaint();
    }

    // громкость, M/S, выход поменяли в другом месте (панель свойств)
    void syncFromLane()
    {
        auto& lane = ln();
        vol.setValue (lane.gain, juce::dontSendNotification);
        muteBtn.setToggleState (lane.mute, juce::dontSendNotification);
        soloBtn.setToggleState (lane.solo, juce::dontSendNotification);
        if (out.getSelectedId() != lane.out.toId())
            out.setSelectedId (lane.out.toId(), juce::dontSendNotification);
        name.setText (lane.label, juce::dontSendNotification);
        restyle();
    }

    void refreshRoutes()
    {
        fillRoutes (out, board.engine.outputNames(), board.engine.outputCount(), ln().out);
        auto r = Route::fromId (out.getSelectedId());
        if (r.toId() != ln().out.toId())
        {
            ln().out = r;                        // такого выхода у карты нет -- на 1-2
            if (board.onParams)
                board.onParams (index);
        }
    }

    juce::Rectangle<int> stripeArea() const { return { 0, 0, 6, getHeight() }; }
    juce::Rectangle<int> gripArea() const { return { 8, 8, 12, juce::jmin (getHeight() - 14, 24) }; }

    void resized() override
    {
        auto compact = getHeight() < 62;
        auto r = getLocalBounds().removeFromLeft (headerWidth).withTrimmedLeft (22).withTrimmedRight (16).reduced (0, 8);
        auto top = r.removeFromTop (24);
        soloBtn.setBounds (top.removeFromRight (26));
        top.removeFromRight (4);
        muteBtn.setBounds (top.removeFromRight (26));
        top.removeFromRight (4);
        name.setBounds (top.withTrimmedLeft (-4));
        for (auto* c : std::initializer_list<juce::Component*> { &vol, &out })
            c->setVisible (! compact);
        if (compact)
            return;
        r.removeFromTop (6);
        auto bottom = r.removeFromTop (24);
        out.setBounds (bottom.removeFromRight (62));
        bottom.removeFromRight (4);
        vol.setBounds (bottom);
    }

    void paint (juce::Graphics& g) override
    {
        auto& lane = ln();
        auto header = getLocalBounds().removeFromLeft (headerWidth);
        auto selected = index == board.selLane;
        g.setColour (selected ? panelHi : panel);
        g.fillRect (header);
        // полоска цвета дорожки: щелчок -- выбрать цвет
        auto c = colour();
        g.setColour (lane.mute ? c.withAlpha (0.35f) : c);
        g.fillRoundedRectangle (stripeArea().toFloat().reduced (0, 8).withTrimmedLeft (-3), 3.0f);
        // ⠿ -- взять и перетащить дорожку
        g.setColour (muted.withAlpha (0.55f));
        auto grip = gripArea().toFloat();
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 2; ++col)
                g.fillEllipse (grip.getX() + 2 + col * 5, grip.getY() + 4 + row * 6, 2.5f, 2.5f);
        if (lane.fx.active() && getHeight() >= 62)
        {
            g.setColour (accent);
            g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
            g.drawText ("FX", 6, getHeight() - 20, 16, 12, juce::Justification::centred);
        }
        // индикатор уровня: две полоски у края
        auto meter = header.removeFromRight (12).reduced (2, 8).toFloat();
        for (int ch = 0; ch < 2; ++ch)
        {
            auto bar = meter.removeFromLeft (3.5f);
            meter.removeFromLeft (1.5f);
            g.setColour (line);
            g.fillRoundedRectangle (bar, 1.5f);
            auto lv = juce::jmin (1.0f, ch == 0 ? shownL : shownR);
            g.setColour (lv > 0.98f ? bad : good);
            g.fillRoundedRectangle (bar.removeFromBottom (bar.getHeight() * lv), 1.5f);
        }
        g.setColour (line);
        g.drawVerticalLine (headerWidth - 1, 0, (float) getHeight());

        auto waves = getLocalBounds().withTrimmedLeft (headerWidth);
        g.setColour (bg);
        g.fillRect (waves);
        auto audible = ! lane.mute && (! board.anySolo() || lane.solo);
        auto& d = board.drag;
        for (int k = 0; k < (int) lane.clips.size(); ++k)
        {
            auto spec = lane.clips[(size_t) k];
            auto isPicked = board.picked (index, k);
            if (d.kind == Drag::move && d.moved && isPicked)
            {
                drawClip (g, waves, spec, false, audible, 0.25f);    // откуда взяли -- бледно
                continue;
            }
            if ((d.kind == Drag::trimStart || d.kind == Drag::trimEnd) && d.moved && d.lane == index && d.clip == k)
            {
                if (d.kind == Drag::trimStart)
                    spec.trimStart = d.edge - spec.offset;
                else
                    spec.trimEnd = d.edge - spec.offset;
            }
            drawClip (g, waves, spec, isPicked, audible, 1.0f);
        }
        // куда тянут -- ярко
        if (d.kind == Drag::move && d.moved)
            for (auto [pl, pk] : board.picks)
                if (pl + (d.target - d.lane) == index && pl < (int) board.lanes.size() && pk < (int) board.lanes[(size_t) pl].clips.size())
                {
                    auto spec = board.lanes[(size_t) pl].clips[(size_t) pk];
                    spec.offset += d.dt;
                    drawClip (g, waves, spec, true, true, 0.9f);
                }
        g.setColour (line);
        g.drawHorizontalLine (getHeight() - 1, 0, (float) getWidth());
    }

    void drawClip (juce::Graphics& g, juce::Rectangle<int> waves, const ClipSpec& spec, bool selected, bool audible, float alpha)
    {
        auto w = waves.getWidth();
        auto x0 = board.xOf (spec.start(), w), x1 = board.xOf (spec.end(), w);
        if (x1 < 0 || x0 > w)
            return;
        auto box = juce::Rectangle<float> (waves.getX() + x0, (float) waves.getY() + 4, x1 - x0, (float) waves.getHeight() - 9);
        auto visible = box.getIntersection (waves.toFloat());
        auto c = colour();
        g.setColour ((selected ? accent.withAlpha (0.14f) : c.withAlpha (0.07f)).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (box, 7.0f);
        if (auto* thumb = board.thumbFor (spec.file); thumb != nullptr && thumb->getTotalLength() > 0 && visible.getWidth() > 1)
        {
            auto tA = board.tOf (visible.getX() - waves.getX(), w), tB = board.tOf (visible.getRight() - waves.getX(), w);
            g.setColour ((audible ? c.withAlpha (0.9f) : muted.withAlpha (0.3f)).withMultipliedAlpha (alpha));
            thumb->drawChannels (g, visible.reduced (0, 4).toNearestInt(), tA - spec.offset, tB - spec.offset, 1.0f);
        }
        g.setColour ((selected ? accent : line.brighter (0.25f)).withAlpha (alpha));
        g.drawRoundedRectangle (box, 7.0f, selected ? 2.0f : 1.0f);
    }

    void updateMeters()
    {
        if (! juce::isPositiveAndBelow (index, (int) board.engine.tracks().size()))
            return;
        auto& t = *board.engine.tracks()[(size_t) index];
        auto l = t.levelL.load(), r = t.levelR.load();
        if (! board.engine.isPlaying())
            l = r = 0.0f;
        if (std::abs (l - shownL) > 0.015f || std::abs (r - shownR) > 0.015f)
        {
            shownL = l;
            shownR = r;
            repaint (headerWidth - 14, 0, 14, getHeight());
        }
    }

    // ------- мышь
    bool inResize (const juce::MouseEvent& e) const { return e.y >= getHeight() - 5; }

    void mouseMove (const juce::MouseEvent& e) override
    {
        auto ev = e.getEventRelativeTo (this);
        if (ev.eventComponent != this)
            return;
        if (inResize (ev))
            setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        else if (gripArea().contains (ev.getPosition()))
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        else if (stripeArea().contains (ev.getPosition()))
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        else if (ev.x >= headerWidth && edgeHit (ev.x) != 0)
            setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        else
            setMouseCursor (juce::MouseCursor::NormalCursor);
    }

    int edgeHit (int x)
    {
        auto w = getWidth() - headerWidth;
        for (auto& c : ln().clips)
        {
            if (std::abs (headerWidth + board.xOf (c.start(), w) - x) <= 6)
                return -1;
            if (std::abs (headerWidth + board.xOf (c.end(), w) - x) <= 6)
                return 1;
        }
        return 0;
    }

    void select()
    {
        board.selectLane (index);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        auto ev = e.getEventRelativeTo (this);
        if (ev.eventComponent == &name)              // имя: выбрать дорожку, меню
        {
            select();
            if (e.mods.isPopupMenu())
                board.laneMenu (index, -1, 0);
            return;
        }
        if (ev.eventComponent != this)
            return;
        if (inResize (ev))
            board.resizeDown (index, ev);
        else if (gripArea().contains (ev.getPosition()))
            board.gripDown (index, ev);
        else if (stripeArea().contains (ev.getPosition()))
        {
            select();
            board.colourMenu (index);
        }
        else if (ev.x < headerWidth)
        {
            select();
            if (e.mods.isPopupMenu())
                board.laneMenu (index, -1, 0);
        }
        else if (e.mods.isPopupMenu())
        {
            auto t = board.tOf ((float) (ev.x - headerWidth), getWidth() - headerWidth);
            board.selLane = index;
            board.laneMenu (index, board.clipAt (index, t), t);
        }
        else
            board.laneDown (index, ev);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (e.eventComponent != this)
            return;
        switch (board.drag.kind)
        {
            case Drag::resize: board.resizeDrag (e); break;
            case Drag::reorder: board.gripDrag (e); break;
            case Drag::none: break;
            case Drag::move:
            case Drag::trimStart:
            case Drag::trimEnd:
            case Drag::region:
            default: board.laneDrag (index, e); break;
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (e.eventComponent != this)
            return;
        switch (board.drag.kind)
        {
            case Drag::resize: board.resizeUp(); break;
            case Drag::reorder: board.gripUp (e); break;
            case Drag::none: break;
            case Drag::move:
            case Drag::trimStart:
            case Drag::trimEnd:
            case Drag::region:
            default: board.laneUp (index, e); break;
        }
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (e.eventComponent == this && e.x < headerWidth && ! gripArea().contains (e.getPosition())
            && ! stripeArea().contains (e.getPosition()))
            board.renameLane (index);
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (e.mods.isCtrlDown() || e.mods.isShiftDown() || std::abs (w.deltaX) > std::abs (w.deltaY))
            board.mouseWheelMove (e.getEventRelativeTo (&board), w);
        else
            Component::mouseWheelMove (e, w);
    }

    int index;

private:
    Board& board;
    std::vector<juce::AudioThumbnail*> watched;
    juce::Label name;
    juce::TextButton muteBtn, soloBtn;
    juce::Slider vol;
    juce::ComboBox out;
    float shownL = 0, shownR = 0;

    void changeListenerCallback (juce::ChangeBroadcaster*) override { repaint(); }
};

// ---------------------------------------------------------------- свойства дорожки

// Справа: громкость, панорама, выход, эффекты, эквалайзер, цвет, высота
// выбранной дорожки -- крупно и без меню
class Board::Inspector : public juce::Component
{
public:
    explicit Inspector (Board& b) : board (b)
    {
        title.setFont (juce::FontOptions (15.5f, juce::Font::bold));
        title.setMinimumHorizontalScale (0.8f);
        addAndMakeVisible (title);
        sub.setFont (juce::FontOptions (12.0f));
        sub.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (sub);
        struct C { juce::Label* l; const char* t; };
        for (auto c : { C { &volL, "Громкость" }, C { &panL, "Панорама" }, C { &outL, "Выход" }, C { &fxL, "Эффекты" },
                        C { &revL, "Эхо зала" }, C { &heightL, "Высота дорожки" }, C { &colourL, "Цвет" } })
        {
            c.l->setText (u8 (c.t), juce::dontSendNotification);
            c.l->setFont (juce::FontOptions (12.5f));
            addAndMakeVisible (c.l);
        }
        for (auto* v : { &volV, &panV })
        {
            v->setFont (juce::FontOptions (12.5f, juce::Font::bold));
            v->setJustificationType (juce::Justification::centredRight);
            addAndMakeVisible (v);
        }
        auto line = [this] (juce::Slider& s, double lo, double hi, double step, double dbl) {
            s.setSliderStyle (juce::Slider::LinearHorizontal);
            s.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            s.setRange (lo, hi, step);
            s.setDoubleClickReturnValue (true, dbl);
            addAndMakeVisible (s);
        };
        line (vol, 0.0, 1.5, 0.01, 1.0);
        line (pan, -1.0, 1.0, 0.01, 0.0);
        line (rev, 0.0, 1.0, 0.01, 0.0);
        line (height, 44, 220, 1, 76);
        vol.onValueChange = [this] { if (auto* l = ln()) { l->gain = (float) vol.getValue(); changed(); } };
        pan.onValueChange = [this] { if (auto* l = ln()) { l->pan = (float) pan.getValue(); changed(); } };
        rev.onValueChange = [this] { if (auto* l = ln()) { l->fx.reverb = (float) rev.getValue(); changed(); } };
        height.onValueChange = [this] {
            if (auto* l = ln())
            {
                l->height = (int) height.getValue();
                board.layoutLanes();
                if (board.onSaveOnly)
                    board.onSaveOnly();
            }
        };
        out.onChange = [this] { if (auto* l = ln()) { l->out = Route::fromId (out.getSelectedId()); changed(); } };
        addAndMakeVisible (out);
        auto names = FxSpec::presetNames();
        for (int k = 0; k < names.size(); ++k)
        {
            auto* chip = chips.add (new juce::TextButton (k == 0 ? u8 ("Нет") : names[k]));
            chip->setClickingTogglesState (false);
            chip->onClick = [this, k] { if (auto* l = ln()) { l->fx.preset = k; changed(); } };
            addAndMakeVisible (chip);
        }
        struct K { juce::Slider* s; juce::Label* l; const char* t; };
        for (auto k : { K { &low, &lowL, "Низ" }, K { &mid, &midL, "Середина" }, K { &high, &highL, "Верх" } })
        {
            k.s->setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k.s->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            k.s->setRange (-12.0, 12.0, 0.5);
            k.s->setDoubleClickReturnValue (true, 0.0);
            k.s->setPopupDisplayEnabled (true, true, nullptr);
            k.s->setTextValueSuffix (u8 (" дБ"));
            k.s->onValueChange = [this] {
                if (auto* l = ln())
                {
                    l->fx.low = (float) low.getValue();
                    l->fx.mid = (float) mid.getValue();
                    l->fx.high = (float) high.getValue();
                    changed();
                }
            };
            addAndMakeVisible (k.s);
            k.l->setText (u8 (k.t), juce::dontSendNotification);
            k.l->setFont (juce::FontOptions (11.5f));
            k.l->setJustificationType (juce::Justification::centred);
            addAndMakeVisible (k.l);
        }
        comp.setButtonText (u8 ("Компрессор — ровнее громкость"));
        comp.onClick = [this] { if (auto* l = ln()) { l->fx.comp = comp.getToggleState(); changed(); } };
        addAndMakeVisible (comp);
        renameBtn.setButtonText (u8 ("Переименовать"));
        renameBtn.onClick = [this] { board.renameLane (index); };
        removeBtn.setButtonText (u8 ("Убрать"));
        removeBtn.setTooltip (u8 ("Убрать дорожку (вернуть — Ctrl+Z)"));
        removeBtn.onClick = [this] {
            auto i2 = index;
            juce::Component::SafePointer<Board> safe (&board);
            juce::MessageManager::callAsync ([safe, i2] {
                if (safe != nullptr && juce::isPositiveAndBelow (i2, (int) safe->lanes.size()))
                    safe->edit ([i2] (std::vector<Lane>& l) { l.erase (l.begin() + i2); }, u8 ("Дорожка убрана. Вернуть — Ctrl+Z"));
            });
        };
        addAndMakeVisible (renameBtn);
        addAndMakeVisible (removeBtn);
        restyle();
        show (-1);
    }

    int index = -1;

    Lane* ln() { return juce::isPositiveAndBelow (index, (int) board.lanes.size()) ? &board.lanes[(size_t) index] : nullptr; }

    void restyle()
    {
        for (auto* l : { &volL, &panL, &outL, &fxL, &revL, &heightL, &colourL, &sub, &lowL, &midL, &highL })
            l->setColour (juce::Label::textColourId, muted);
        for (auto* l : { &title, &volV, &panV })
            l->setColour (juce::Label::textColourId, text);
        pan.setColour (juce::Slider::trackColourId, juce::Colours::transparentBlack);
        pan.setColour (juce::Slider::thumbColourId, text);
        height.setColour (juce::Slider::trackColourId, juce::Colours::transparentBlack);
        height.setColour (juce::Slider::thumbColourId, muted);
        for (auto* s : { &low, &mid, &high })
        {
            s->setColour (juce::Slider::rotarySliderFillColourId, accent);
            s->setColour (juce::Slider::rotarySliderOutlineColourId, line);
            s->setColour (juce::Slider::thumbColourId, text);
        }
        refresh();
    }

    void show (int i)
    {
        index = i;
        auto* l = ln();
        for (auto* c : getChildren())
            c->setVisible (l != nullptr);
        refresh();
        resized();
        repaint();
    }

    // значения -- из дорожки (поменяли в шапке дорожки или отменили)
    void refresh()
    {
        auto* l = ln();
        if (l == nullptr)
            return;
        title.setText (l->label, juce::dontSendNotification);
        sub.setText (u8 ("дорожка ") + juce::String (index + 1), juce::dontSendNotification);
        vol.setValue (l->gain, juce::dontSendNotification);
        pan.setValue (l->pan, juce::dontSendNotification);
        rev.setValue (l->fx.reverb, juce::dontSendNotification);
        height.setValue (l->height, juce::dontSendNotification);
        low.setValue (l->fx.low, juce::dontSendNotification);
        mid.setValue (l->fx.mid, juce::dontSendNotification);
        high.setValue (l->fx.high, juce::dontSendNotification);
        comp.setToggleState (l->fx.comp, juce::dontSendNotification);
        fillRoutes (out, board.engine.outputNames(), board.engine.outputCount(), l->out);
        auto c = laneColour (l->color, index);
        vol.setColour (juce::Slider::trackColourId, c);
        vol.setColour (juce::Slider::thumbColourId, c);
        rev.setColour (juce::Slider::trackColourId, c);
        rev.setColour (juce::Slider::thumbColourId, c);
        for (int k = 0; k < chips.size(); ++k)
        {
            auto on = l->fx.preset == k;
            chips[k]->setColour (juce::TextButton::buttonColourId, on ? accent : panelHi);
            chips[k]->setColour (juce::TextButton::textColourOffId, on ? ink : text);
        }
        volV.setText (LaneRow::gainText (l->gain), juce::dontSendNotification);
        panV.setText (std::abs (l->pan) < 0.01f ? u8 ("центр")
                                                : (l->pan < 0 ? u8 ("лево ") : u8 ("право ")) + juce::String ((int) std::abs (l->pan * 100)),
                      juce::dontSendNotification);
        repaint();
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (14).withTrimmedLeft (1);
        auto head = r.removeFromTop (26);
        sub.setBounds (head.removeFromRight (80));
        title.setBounds (head.withTrimmedLeft (18));
        r.removeFromTop (10);
        auto pair = [&r] (juce::Label& l, juce::Label* v) {
            auto row = r.removeFromTop (18);
            if (v != nullptr)
                v->setBounds (row.removeFromRight (110));
            l.setBounds (row.withTrimmedLeft (-4));
        };
        pair (volL, &volV);
        vol.setBounds (r.removeFromTop (22));
        r.removeFromTop (8);
        pair (panL, &panV);
        pan.setBounds (r.removeFromTop (22));
        r.removeFromTop (8);
        pair (outL, nullptr);
        out.setBounds (r.removeFromTop (30));
        r.removeFromTop (12);
        pair (fxL, nullptr);
        r.removeFromTop (4);
        // фишки эффектов -- в строку с переносом
        int x = r.getX(), y = r.getY();
        for (auto* chip : chips)
        {
            auto w = juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (13.0f), chip->getButtonText()) + 22;
            if (x + w > r.getRight())
            {
                x = r.getX();
                y += 32;
            }
            chip->setBounds (x, y, w, 28);
            x += w + 6;
        }
        r.setTop (y + 38);
        auto knobs = r.removeFromTop (76);
        auto kw = knobs.getWidth() / 3;
        for (auto [s, l] : { std::pair<juce::Slider*, juce::Label*> { &low, &lowL }, { &mid, &midL }, { &high, &highL } })
        {
            auto cell = knobs.removeFromLeft (kw);
            l->setBounds (cell.removeFromBottom (16));
            s->setBounds (cell.reduced (4, 0));
        }
        r.removeFromTop (8);
        pair (revL, nullptr);
        rev.setBounds (r.removeFromTop (22));
        r.removeFromTop (6);
        comp.setBounds (r.removeFromTop (26));
        r.removeFromTop (10);
        pair (colourL, nullptr);
        swatches = r.removeFromTop (26);
        r.removeFromTop (10);
        pair (heightL, nullptr);
        height.setBounds (r.removeFromTop (22));
        r.removeFromTop (12);
        auto buttons = r.removeFromTop (32);
        removeBtn.setBounds (buttons.removeFromRight (84));
        buttons.removeFromRight (6);
        renameBtn.setBounds (buttons);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (panel);
        g.setColour (line);
        g.drawVerticalLine (0, 0, (float) getHeight());
        auto* l = ln();
        if (l == nullptr)
        {
            g.setColour (muted);
            g.setFont (juce::FontOptions (13.5f));
            g.drawFittedText (u8 ("Щёлкните по дорожке слева —\nздесь появятся её громкость,\nвыход, эффекты и цвет"),
                              getLocalBounds().reduced (18), juce::Justification::centred, 4);
            return;
        }
        g.setColour (laneColour (l->color, index));
        g.fillRoundedRectangle (juce::Rectangle<float> (15, (float) title.getY() + 7, 12, 12), 3.5f);
        // образцы цвета
        for (int k = 0; k < 6; ++k)
        {
            auto box = swatch (k).toFloat();
            g.setColour (palette[k]);
            g.fillEllipse (box.reduced (3));
            if (l->color == k || (l->color < 0 && k == index % 6))
            {
                g.setColour (text);
                g.drawEllipse (box.reduced (0.5f), 1.6f);
            }
        }
    }

    juce::Rectangle<int> swatch (int k) const
    {
        return { swatches.getX() + k * 32, swatches.getY(), 26, 26 };
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int k = 0; k < 6; ++k)
            if (swatch (k).contains (e.getPosition()) && ln() != nullptr)
            {
                ln()->color = k;
                changed();
            }
    }

private:
    Board& board;
    juce::Label title, sub, volL, volV, panL, panV, outL, fxL, revL, heightL, colourL, lowL, midL, highL;
    juce::Slider vol, pan, rev, height, low, mid, high;
    juce::ComboBox out;
    juce::OwnedArray<juce::TextButton> chips;
    juce::ToggleButton comp;
    juce::TextButton renameBtn, removeBtn;
    juce::Rectangle<int> swatches;

    void changed()
    {
        board.laneChanged (index, this);
        refresh();
    }
};

// ---------------------------------------------------------------- доска

Board::Board (Engine& e) : engine (e)
{
    thumbs = std::make_unique<Thumbs> (engine.formats);
    ruler = std::make_unique<Ruler> (*this);
    overlay = std::make_unique<Overlay> (*this);
    addAndMakeVisible (*ruler);
    view.setViewedComponent (&holder, false);
    view.setScrollBarsShown (true, false);
    addAndMakeVisible (view);
    addBtn.setButtonText (u8 ("+ Дорожка — файл или из другой песни"));
    addBtn.setTooltip (u8 ("Файл с компьютера или дорожки из другой скачанной песни"));
    addBtn.onClick = [this] { if (onAddLane) onAddLane(); };
    holder.addAndMakeVisible (addBtn);

    struct Tool { ui::ToolButton* b; const char* text; const char* key; const char* tip; std::function<void()> fn; };
    for (auto& t : { Tool { &splitBtn, "Разрезать", "S", "Разрезать кусок по курсору. Дорожка не выбрана — режутся все", [this] { split(); } },
                     Tool { &copyBtn, "Копировать", "Ctrl C", "Выбранные куски или выделенное на линейке", [this] { copy(); } },
                     Tool { &cutBtn, "Вырезать", "Ctrl X", "Скопировать и убрать", [this] { cutOut(); } },
                     Tool { &pasteBtn, "Вставить", "Ctrl V", "По курсору на выбранную дорожку", [this] { paste(); } },
                     Tool { &delBtn, "Удалить", "Del", "Выбранные куски или выделенное", [this] { deleteSelected(); } },
                     Tool { &clearBtn, "Снять выделение", "Esc", "Снять выбор кусков, выделение и петлю", [this] { deselect(); } },
                     Tool { &undoBtn, "Отменить", "Ctrl Z", "Отменить последнюю правку", [this] { undo(); } },
                     Tool { &redoBtn, "Вернуть", "Ctrl Y", "Вернуть отменённое", [this] { redo(); } } })
    {
        t.b->setButtonText (u8 (t.text));
        t.b->key = t.key;
        t.b->setTooltip (u8 (t.tip) + " (" + t.key + ")");
        t.b->onClick = t.fn;
        addAndMakeVisible (t.b);
    }
    zoomIn.setButtonText ("+");
    zoomOut.setButtonText (u8 ("−"));
    zoomFit.setButtonText (u8 ("Вся песня"));
    zoomIn.setTooltip (u8 ("Крупнее (Ctrl + колесо)"));
    zoomOut.setTooltip (u8 ("Мельче"));
    zoomIn.onClick = [this] { zoom (0.5); };
    zoomOut.onClick = [this] { zoom (2.0); };
    zoomFit.onClick = [this] { zoomAll(); };
    propsBtn.setButtonText (u8 ("Свойства"));
    propsBtn.setTooltip (u8 ("Панель свойств дорожки справа: показать или спрятать"));
    propsBtn.setClickingTogglesState (true);
    propsBtn.setToggleState (true, juce::dontSendNotification);
    propsBtn.onClick = [this] { setInspectorShown (propsBtn.getToggleState()); };
    for (auto* b : { &zoomIn, &zoomOut, &zoomFit, &propsBtn })
        addAndMakeVisible (b);
    inspector = std::make_unique<Inspector> (*this);
    inspectorView.setViewedComponent (inspector.get(), false);
    inspectorView.setScrollBarsShown (true, false);
    inspectorView.setScrollBarThickness (8);
    addAndMakeVisible (inspectorView);
    hScroll.addListener (this);
    hScroll.setAutoHide (false);
    addAndMakeVisible (hScroll);
    addAndMakeVisible (*overlay);
    updateTools();
}

Board::~Board()
{
    rows.clear();
    inspectorView.setViewedComponent (nullptr, false);
    inspector = nullptr;
    hScroll.removeListener (this);
}

double Board::length() const
{
    double e = engine.length();
    for (auto& l : lanes)
        for (auto& c : l.clips)
            e = juce::jmax (e, c.end());
    return juce::jmax (1.0, e + 4.0);           // за концом -- место, куда вставить
}

int Board::waveWidth() const
{
    return overlay->getWidth();
}

juce::AudioThumbnail* Board::thumbFor (const juce::File& f)
{
    return thumbs->get (f);
}

bool Board::anySolo() const
{
    return std::any_of (lanes.begin(), lanes.end(), [] (auto& l) { return l.solo; });
}

bool Board::picked (int lane, int clip) const
{
    return std::find (picks.begin(), picks.end(), std::make_pair (lane, clip)) != picks.end();
}

void Board::rebuildLanesLook()
{
    for (auto& r : rows)
        r->repaint();
    if (inspector != nullptr && inspector->index != selLane)
        inspector->show (selLane);
}

void Board::setSong (const LocalSong* s)
{
    song = s;
    viewStart = 0;
    viewLen = 0;
    regionA = regionB = 0;
    viewChanged();
}

void Board::setLanes (std::vector<Lane> fresh)
{
    lanes = std::move (fresh);
    undos.clear();
    redos.clear();
    picks.clear();
    selLane = -1;
    rebuildLanes();
}

void Board::rebuildLanes()
{
    picks.erase (std::remove_if (picks.begin(), picks.end(), [this] (auto& p) {
                     return p.first >= (int) lanes.size() || p.second >= (int) lanes[(size_t) p.first].clips.size();
                 }), picks.end());
    if (selLane >= (int) lanes.size())
        selLane = -1;
    rows.clear();
    for (size_t i = 0; i < lanes.size(); ++i)
    {
        auto row = std::make_unique<LaneRow> (*this, (int) i);
        holder.addAndMakeVisible (*row);
        rows.push_back (std::move (row));
    }
    resized();
    viewChanged();
    updateTools();
    inspector->show (selLane);
}

void Board::refreshRoutes()
{
    for (auto& r : rows)
        r->refreshRoutes();
    inspector->refresh();
}

void Board::selectLane (int lane)
{
    selLane = lane;
    updateTools();
    rebuildLanesLook();
    if (inspector->index != lane)
        inspector->show (lane);
}

void Board::laneChanged (int lane, juce::Component* from)
{
    if (! juce::isPositiveAndBelow (lane, (int) lanes.size()))
        return;
    if (onParams)
        onParams (lane);
    if (lane < (int) rows.size() && from != rows[(size_t) lane].get())
        rows[(size_t) lane]->syncFromLane();
    if (from != inspector.get() && inspector->index == lane)
        inspector->refresh();
    if (from == inspector.get())
        rebuildLanesLook();
}

void Board::colourMenu (int lane)
{
    juce::PopupMenu m;
    m.addSectionHeader (u8 ("Цвет дорожки"));
    for (int k = 0; k < 6; ++k)
    {
        juce::Image img (juce::Image::ARGB, 16, 16, true);
        juce::Graphics g (img);
        g.setColour (palette[k]);
        g.fillEllipse (1, 1, 14, 14);
        juce::PopupMenu::Item it (u8 ("Цвет ") + juce::String (k + 1));
        auto d = std::make_unique<juce::DrawableImage> (img);
        it.setImage (std::move (d));
        it.setTicked (lanes[(size_t) lane].color == k);
        it.setAction ([this, lane, k] {
            if (juce::isPositiveAndBelow (lane, (int) lanes.size()))
            {
                lanes[(size_t) lane].color = k;
                laneChanged (lane, nullptr);
            }
        });
        m.addItem (std::move (it));
    }
    m.addItem (u8 ("По порядку (как было)"), [this, lane] {
        if (juce::isPositiveAndBelow (lane, (int) lanes.size()))
        {
            lanes[(size_t) lane].color = -1;
            laneChanged (lane, nullptr);
        }
    });
    m.showMenuAsync (juce::PopupMenu::Options().withMousePosition());
}

void Board::restyle()
{
    for (auto& r : rows)
        r->restyle();
    inspector->restyle();
    repaint();
}

void Board::setInspectorShown (bool on)
{
    inspectorShown = on;
    propsBtn.setToggleState (on, juce::dontSendNotification);
    resized();
}

void Board::layoutLanes()
{
    auto w = view.getWidth() - view.getScrollBarThickness();
    int y = 0;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        auto h = lanes[i].height;
        rows[i]->setBounds (0, y, w, h);
        y += h;
    }
    addBtn.setBounds (10, y + 10, 200, 32);
    addBtn.setVisible (song != nullptr);
    holder.setSize (w, y + 52);
    overlay->setBounds (headerWidth, 0, w - headerWidth, rulerHeight + juce::jmin (view.getHeight(), y));
}

int Board::laneAtY (int boardY) const
{
    auto y = boardY - view.getY() + view.getViewPositionY();
    int top = 0;
    for (size_t i = 0; i < lanes.size(); ++i)
    {
        if (y < top + lanes[i].height)
            return (int) i;
        top += lanes[i].height;
    }
    return (int) lanes.size() - 1;
}

void Board::paint (juce::Graphics& g)
{
    g.fillAll (bg);
    g.setColour (line);
    g.drawHorizontalLine (getHeight() - 44, 0, (float) getWidth());
    g.setColour (panel);
    g.fillRect (0, 0, headerWidth, rulerHeight);
    g.setColour (muted);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText (u8 ("такты"), 12, 0, headerWidth - 20, rulerHeight / 2, juce::Justification::centredRight);
    g.drawText (u8 ("аккорды"), 12, rulerHeight / 2, headerWidth - 20, rulerHeight / 2, juce::Justification::centredRight);
    if (rows.empty())
    {
        g.setColour (muted);
        g.setFont (juce::FontOptions (16.0f));
        g.drawFittedText (song == nullptr ? u8 ("Откройте песню: слева нажмите на песню, под ней появятся её варианты —\n"
                                                 "двойной щелчок по варианту скачает (если нужно) и откроет его здесь.")
                                           : u8 ("В песне нет дорожек — «+ Добавить дорожку» или ↶"),
                          getLocalBounds().reduced (40).withTrimmedTop (rulerHeight), juce::Justification::centred, 3);
    }
}

void Board::paintOverChildren (juce::Graphics& g)
{
    // перетаскивание дорожки: куда встанет -- линия
    if (drag.kind != Drag::reorder || drag.target < 0)
        return;
    int y = 0;
    for (int i = 0; i < drag.target && i < (int) lanes.size(); ++i)
        y += lanes[(size_t) i].height;
    y = y - view.getViewPositionY() + view.getY();
    g.setColour (accent);
    g.fillRect (0, y - 2, getWidth(), 4);
}

void Board::resized()
{
    auto r = getLocalBounds();
    auto bottom = r.removeFromBottom (44);
    // панель свойств -- справа, если окно не узкое
    auto showInspector = inspectorShown && r.getWidth() > headerWidth + inspectorWidth + 460;
    inspectorView.setVisible (showInspector);
    if (showInspector)
    {
        inspectorView.setBounds (r.removeFromRight (inspectorWidth));
        // панель длинная -- на невысоком экране прокручивается
        inspector->setSize (inspectorWidth - (inspectorView.getHeight() < 660 ? 8 : 0), juce::jmax (inspectorView.getHeight(), 660));
    }
    bottom.reduce (8, 6);
    propsBtn.setBounds (bottom.removeFromRight (92));
    bottom.removeFromRight (8);
    zoomFit.setBounds (bottom.removeFromRight (90));
    bottom.removeFromRight (4);
    zoomIn.setBounds (bottom.removeFromRight (32));
    bottom.removeFromRight (4);
    zoomOut.setBounds (bottom.removeFromRight (32));
    bottom.removeFromRight (8);
    // узко -- без клавиш, ещё уже -- отмена/возврат значками (подсказки остаются)
    ui::ToolButton* tools[] = { &splitBtn, &copyBtn, &cutBtn, &pasteBtn, &delBtn, &clearBtn, &undoBtn, &redoBtn };
    auto need = [&tools] (bool keys) {
        int w = 0;
        for (auto* t : tools)
            w += t->idealWidth (keys);
        return w;
    };
    auto keys = need (true) + 160 < bottom.getWidth();
    auto brief = ! keys && need (false) + 60 > bottom.getWidth();
    undoBtn.setButtonText (brief ? u8 ("↶") : u8 ("Отменить"));
    redoBtn.setButtonText (brief ? u8 ("↷") : u8 ("Вернуть"));
    clearBtn.setButtonText (brief ? u8 ("Снять") : u8 ("Снять выделение"));
    copyBtn.setButtonText (brief ? u8 ("Копия") : u8 ("Копировать"));
    for (auto* t : tools)
    {
        t->showKey = keys;
        t->setBounds (bottom.removeFromLeft (t->idealWidth (keys)));
    }
    hScroll.setBounds (bottom.reduced (8, 10));
    auto top = r.removeFromTop (rulerHeight);
    view.setBounds (r);
    auto waveW = view.getWidth() - view.getScrollBarThickness() - headerWidth;
    ruler->setBounds (top.getX() + headerWidth, top.getY(), waveW, rulerHeight);
    layoutLanes();
}

void Board::viewChanged()
{
    auto len = length();
    if (viewLen > 0)
    {
        viewLen = juce::jlimit (2.0, len, viewLen);
        if (viewLen >= len - 1e-6)
            viewLen = 0;
    }
    viewStart = viewLen > 0 ? juce::jlimit (0.0, len - viewLen, viewStart) : 0.0;
    hScroll.setRangeLimits (0.0, len, juce::dontSendNotification);
    hScroll.setCurrentRange (viewStart, shownLen(), juce::dontSendNotification);
    hScroll.setVisible (viewLen > 0);
    ruler->repaint();
    overlay->repaint();
    for (auto& r : rows)
        r->repaint (headerWidth, 0, r->getWidth() - headerWidth, r->getHeight());
}

void Board::zoom (double factor, double around)
{
    auto len = shownLen();
    if (around < 0)
        around = engine.position() >= viewStart && engine.position() <= viewStart + len ? engine.position() : viewStart + len / 2;
    auto rel = (around - viewStart) / len;
    viewLen = juce::jlimit (2.0, length(), len * factor);
    viewStart = around - rel * viewLen;
    viewChanged();
}

void Board::zoomAll()
{
    viewLen = 0;
    viewChanged();
}

void Board::seekTo (double t)
{
    if (onSeek)
        onSeek (t);
    overlay->repaint();
}

double Board::barAt (double t, int& beatInBar) const
{
    beatInBar = 0;
    if (song == nullptr || song->downbeats.empty())
        return 0;
    auto& d = song->downbeats;
    auto it = std::upper_bound (d.begin(), d.end(), t + 0.02);
    if (it == d.begin())
        return 0;
    auto bar = (int) (it - d.begin());
    auto& b = song->beats;
    auto from = std::lower_bound (b.begin(), b.end(), *(it - 1) - 0.02);
    auto to = std::upper_bound (b.begin(), b.end(), t + 0.02);
    beatInBar = (int) juce::jmax<long> (1, (long) (to - from));
    return bar;
}

void Board::tick()
{
    auto w = overlay->getWidth();
    auto pos = engine.position();
    // идёт песня, а курсор ушёл за край -- окно едет следом
    if (engine.isPlaying() && viewLen > 0 && drag.kind == Drag::none && (pos > viewStart + viewLen * 0.92 || pos < viewStart))
    {
        viewStart = pos - viewLen * 0.08;
        viewChanged();
    }
    overlay->cursorAt ((int) xOf (pos, w));
    for (auto& r : rows)
        r->updateMeters();
}

void Board::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    auto waveX = (float) (e.x - headerWidth);
    if (e.mods.isCtrlDown())
    {
        zoom (w.deltaY > 0 ? 0.8 : 1.25, tOf (waveX, waveWidth()));
        return;
    }
    auto d = std::abs (w.deltaX) > std::abs (w.deltaY) ? w.deltaX : w.deltaY;
    if (viewLen > 0)
    {
        viewStart -= d * viewLen * 0.5;
        viewChanged();
    }
}

void Board::scrollBarMoved (juce::ScrollBar*, double start)
{
    viewStart = start;
    viewChanged();
}

// Прилипание к тактам и к краям других кусков (10 пикселей); free -- без него
double Board::snap (double t, bool free, int ignoreLane, int ignoreClip) const
{
    if (free)
        return t;
    auto limit = 10.0 / juce::jmax (1, waveWidth()) * shownLen();
    double best = t, dist = limit;
    auto consider = [&] (double edge) {
        if (std::abs (edge - t) < dist)
            dist = std::abs (edge - t), best = edge;
    };
    consider (0.0);
    if (song != nullptr)
        for (auto d : song->downbeats)
            consider (d);
    for (size_t i = 0; i < lanes.size(); ++i)
        for (size_t k = 0; k < lanes[i].clips.size(); ++k)
            if (! ((int) i == ignoreLane && (int) k == ignoreClip) && ! picked ((int) i, (int) k))
            {
                consider (lanes[i].clips[k].start());
                consider (lanes[i].clips[k].end());
            }
    return best;
}

int Board::clipAt (int lane, double t) const
{
    if (! juce::isPositiveAndBelow (lane, (int) lanes.size()))
        return -1;
    auto& clips = lanes[(size_t) lane].clips;
    for (int k = (int) clips.size() - 1; k >= 0; --k)
        if (t >= clips[(size_t) k].start() && t <= clips[(size_t) k].end())
            return k;
    return -1;
}

// ---------------------------------------------------------------- мышь на дорожках

void Board::laneDown (int lane, const juce::MouseEvent& e)
{
    auto w = waveWidth();
    auto t = tOf ((float) (e.x - headerWidth), w);
    selLane = lane;
    drag = {};
    drag.lane = lane;
    drag.target = lane;
    drag.downT = t;
    auto& clips = lanes[(size_t) lane].clips;
    // край куска -- обрезка
    for (int k = 0; k < (int) clips.size(); ++k)
    {
        if (std::abs (headerWidth + xOf (clips[(size_t) k].start(), w) - e.x) <= 6)
        {
            drag.kind = Drag::trimStart, drag.clip = k, drag.edge = clips[(size_t) k].start();
            break;
        }
        if (std::abs (headerWidth + xOf (clips[(size_t) k].end(), w) - e.x) <= 6)
        {
            drag.kind = Drag::trimEnd, drag.clip = k, drag.edge = clips[(size_t) k].end();
            break;
        }
    }
    if (drag.kind == Drag::none)
    {
        drag.clip = clipAt (lane, t);
        if (drag.clip >= 0)
        {
            drag.kind = Drag::move;
            if (! picked (lane, drag.clip) && ! e.mods.isCtrlDown())
                picks = { { lane, drag.clip } };
        }
        else
            drag.kind = Drag::region;
    }
    updateTools();
    rebuildLanesLook();
}

void Board::laneDrag (int lane, const juce::MouseEvent& e)
{
    juce::ignoreUnused (lane);
    if (! drag.moved && e.getDistanceFromDragStart() < 4)
        return;
    drag.moved = true;
    auto w = waveWidth();
    auto ev = e.getEventRelativeTo (this);
    auto t = tOf ((float) (ev.x - headerWidth), w);
    auto free = e.mods.isAltDown();
    auto& clips = lanes[(size_t) drag.lane].clips;
    switch (drag.kind)
    {
        case Drag::move:
        {
            if (! picked (drag.lane, drag.clip))
                picks.push_back ({ drag.lane, drag.clip });
            auto& c = clips[(size_t) drag.clip];
            auto dt = t - drag.downT;
            // прилипает начало или конец -- что ближе к краю/такту
            auto s1 = snap (c.start() + dt, free, drag.lane, drag.clip) - c.start();
            auto s2 = snap (c.end() + dt, free, drag.lane, drag.clip) - c.end();
            dt = std::abs (s1 - dt) <= std::abs (s2 - dt) ? s1 : s2;
            if (std::abs (s1 - (t - drag.downT)) < 1e-9 && std::abs (s2 - (t - drag.downT)) < 1e-9)
                dt = t - drag.downT;
            for (auto [pl, pk] : picks)
                dt = juce::jmax (dt, -lanes[(size_t) pl].clips[(size_t) pk].start());   // не левее 0:00
            drag.dt = dt;
            // на другую дорожку: все выбранные -- со сдвигом
            auto target = laneAtY (ev.y);
            auto minLane = (int) lanes.size(), maxLane = 0;
            for (auto [pl, pk] : picks)
                minLane = juce::jmin (minLane, pl), maxLane = juce::jmax (maxLane, pl);
            auto shift = juce::jlimit (-minLane, (int) lanes.size() - 1 - maxLane, target - drag.lane);
            drag.target = drag.lane + shift;
            break;
        }
        case Drag::trimStart:
        {
            auto& c = clips[(size_t) drag.clip];
            drag.edge = juce::jlimit (juce::jmax (0.0, c.offset), c.end() - 0.05, snap (t, free, drag.lane, drag.clip));
            break;
        }
        case Drag::trimEnd:
        {
            auto& c = clips[(size_t) drag.clip];
            auto fileEnd = c.offset + engine.fileSeconds (c.file);
            drag.edge = juce::jlimit (c.start() + 0.05, fileEnd, snap (t, free, drag.lane, drag.clip));
            break;
        }
        case Drag::region:
        {
            auto a = juce::jmin (drag.downT, t), b = juce::jmax (drag.downT, t);
            if (! e.mods.isShiftDown())
                a = snap (a, false), b = snap (b, false);
            setRegionLive (juce::jmax (0.0, a), b);
            break;
        }
        default:
            break;
    }
    rebuildLanesLook();
}

void Board::laneUp (int lane, const juce::MouseEvent& e)
{
    auto d = drag;
    drag = {};
    if (! d.moved)
    {
        // щелчок: курсор сюда; по куску -- выбрать (Ctrl -- добавить/убрать)
        auto t = tOf ((float) (e.getEventRelativeTo (this).x - headerWidth), waveWidth());
        auto k = clipAt (lane, t);
        if (k >= 0 && e.mods.isCtrlDown())
        {
            auto it = std::find (picks.begin(), picks.end(), std::make_pair (lane, k));
            if (it != picks.end())
                picks.erase (it);
            else
                picks.push_back ({ lane, k });
        }
        else if (k >= 0)
            picks = { { lane, k } };
        else
            picks.clear();
        seekTo (juce::jmax (0.0, t));
        updateTools();
        rebuildLanesLook();
        return;
    }
    switch (d.kind)
    {
        case Drag::move:
        {
            auto chosen = picks;
            auto shift = d.target - d.lane;
            auto dt = d.dt;
            std::vector<std::pair<int, int>> fresh;
            edit ([&chosen, shift, dt, &fresh] (std::vector<Lane>& l) {
                std::vector<std::pair<int, ClipSpec>> moving;
                for (auto [pl, pk] : chosen)
                    moving.push_back ({ pl, l[(size_t) pl].clips[(size_t) pk] });
                // убрать с места (с конца, чтобы номера не съехали)
                auto order = chosen;
                std::sort (order.begin(), order.end(), [] (auto& a, auto& b) { return a > b; });
                for (auto [pl, pk] : order)
                    l[(size_t) pl].clips.erase (l[(size_t) pl].clips.begin() + pk);
                for (auto& [pl, spec] : moving)
                {
                    spec.offset += dt;
                    auto& target = l[(size_t) (pl + shift)].clips;
                    target.push_back (spec);
                    fresh.push_back ({ pl + shift, (int) target.size() - 1 });
                }
            }, shift != 0 ? u8 ("Перенесено на другую дорожку") : juce::String());
            picks = fresh;
            break;
        }
        case Drag::trimStart:
        case Drag::trimEnd:
        {
            auto edge = d.edge;
            auto isStart = d.kind == Drag::trimStart;
            auto l0 = d.lane, k0 = d.clip;
            edit ([=] (std::vector<Lane>& l) {
                auto& c = l[(size_t) l0].clips[(size_t) k0];
                if (isStart)
                    c.trimStart = edge - c.offset;
                else
                    c.trimEnd = edge - c.offset;
            });
            break;
        }
        case Drag::region:
            setRegion (regionA, regionB);
            break;
        default:
            break;
    }
    updateTools();
    rebuildLanesLook();
}

void Board::gripDown (int lane, const juce::MouseEvent&)
{
    drag = {};
    drag.kind = Drag::reorder;
    drag.lane = lane;
    drag.target = -1;
    selLane = lane;
    rebuildLanesLook();
}

void Board::gripDrag (const juce::MouseEvent& e)
{
    auto ev = e.getEventRelativeTo (this);
    auto y = ev.y - view.getY() + view.getViewPositionY();
    // место вставки: между дорожками, ближе к середине
    int top = 0, target = (int) lanes.size();
    for (size_t i = 0; i < lanes.size(); ++i)
    {
        if (y < top + lanes[i].height / 2)
        {
            target = (int) i;
            break;
        }
        top += lanes[i].height;
    }
    drag.target = target;
    drag.moved = true;
    repaint();
}

void Board::gripUp (const juce::MouseEvent&)
{
    auto from = drag.lane, to = drag.target;
    drag = {};
    repaint();
    if (to < 0 || to == from || to == from + 1)
        return;
    auto dest = to > from ? to - 1 : to;
    edit ([from, dest] (std::vector<Lane>& l) {
        auto lane = l[(size_t) from];
        l.erase (l.begin() + from);
        l.insert (l.begin() + dest, lane);
    });
    selLane = dest;
    rebuildLanesLook();
}

void Board::resizeDown (int lane, const juce::MouseEvent& e)
{
    drag = {};
    drag.kind = Drag::resize;
    drag.lane = lane;
    drag.downY = e.getScreenY();
    drag.startHeight = lanes[(size_t) lane].height;
}

void Board::resizeDrag (const juce::MouseEvent& e)
{
    auto h = juce::jlimit (44, 260, drag.startHeight + e.getScreenY() - drag.downY);
    if (e.mods.isShiftDown())                    // Shift -- все дорожки сразу
        for (auto& l : lanes)
            l.height = h;
    else
        lanes[(size_t) drag.lane].height = h;
    layoutLanes();
}

void Board::resizeUp()
{
    drag = {};
    if (onSaveOnly)
        onSaveOnly();
}

// ---------------------------------------------------------------- монтаж

void Board::edit (const std::function<void (std::vector<Lane>&)>& change, const juce::String& done)
{
    undos.push_back (lanes);
    if (undos.size() > 60)
        undos.erase (undos.begin());
    redos.clear();
    change (lanes);
    commit (done);
}

void Board::commit (const juce::String& done)
{
    if (onStructure)
        onStructure();
    rebuildLanes();
    if (done.isNotEmpty() && onSay)
        onSay (done, false);
}

void Board::undo()
{
    if (undos.empty())
    {
        if (onSay)
            onSay (u8 ("Отменять нечего"), false);
        return;
    }
    redos.push_back (lanes);
    lanes = undos.back();
    undos.pop_back();
    picks.clear();
    commit (u8 ("Отменено"));
}

void Board::redo()
{
    if (redos.empty())
        return;
    undos.push_back (lanes);
    lanes = redos.back();
    redos.pop_back();
    picks.clear();
    commit (u8 ("Возвращено"));
}

void Board::split()
{
    auto t = engine.position();
    std::vector<int> which;
    if (selLane >= 0)
        which.push_back (selLane);
    else
        for (int i = 0; i < (int) lanes.size(); ++i)
            which.push_back (i);
    auto can = std::any_of (which.begin(), which.end(), [this, t] (int i) {
        auto k = clipAt (i, t);
        return k >= 0 && t > lanes[(size_t) i].clips[(size_t) k].start() + 0.05 && t < lanes[(size_t) i].clips[(size_t) k].end() - 0.05;
    });
    if (! can)
    {
        if (onSay)
            onSay (u8 ("Поставьте курсор на кусок там, где резать (щелчок по волне)"), true);
        return;
    }
    edit ([this, t, which] (std::vector<Lane>& l) {
        for (auto i : which)
        {
            auto k = clipAt (i, t);
            if (k < 0)
                continue;
            auto& clips = l[(size_t) i].clips;
            auto right = clips[(size_t) k];
            if (t <= right.start() + 0.05 || t >= right.end() - 0.05)
                continue;
            clips[(size_t) k].trimEnd = t - right.offset;
            right.trimStart = t - right.offset;
            clips.insert (clips.begin() + k + 1, right);
        }
    }, which.size() > 1 ? u8 ("Разрезаны все дорожки по курсору. Куски можно тянуть мышью")
                        : u8 ("Разрезано. Кусок можно тянуть мышью — по времени или на другую дорожку"));
}

bool Board::copy()
{
    clipboard.clear();
    if (! picks.empty())
    {
        auto lane0 = (int) lanes.size();
        auto a0 = 1e9;
        for (auto [pl, pk] : picks)
            lane0 = juce::jmin (lane0, pl), a0 = juce::jmin (a0, lanes[(size_t) pl].clips[(size_t) pk].start());
        for (auto [pl, pk] : picks)
        {
            auto& c = lanes[(size_t) pl].clips[(size_t) pk];
            clipboard.push_back ({ pl - lane0, c, c.start() - a0 });
        }
    }
    else if (hasRegion())
    {
        std::vector<int> which;
        if (selLane >= 0)
            which.push_back (selLane);
        else
            for (int i = 0; i < (int) lanes.size(); ++i)
                which.push_back (i);
        for (size_t n = 0; n < which.size(); ++n)
            for (auto& c : lanes[(size_t) which[n]].clips)
            {
                if (c.end() <= regionA || c.start() >= regionB)
                    continue;
                auto from = juce::jmax (c.start(), regionA), to = juce::jmin (c.end(), regionB);
                auto part = c;
                part.trimStart = from - c.offset;
                part.trimEnd = to - c.offset;
                clipboard.push_back ({ which[n] - which[0], part, from - regionA });
            }
    }
    else
    {
        if (onSay)
            onSay (u8 ("Нажмите на кусок (с Ctrl — несколько) или выделите место на линейке"), true);
        return false;
    }
    if (clipboard.empty())
    {
        if (onSay)
            onSay (u8 ("В выделенном нет звука"), true);
        return false;
    }
    if (onSay)
        onSay (u8 ("Скопировано. Поставьте курсор, выберите дорожку и «Вставить» (Ctrl+V)"), false);
    updateTools();
    return true;
}

void Board::paste()
{
    if (clipboard.empty())
    {
        if (onSay)
            onSay (u8 ("Сначала скопируйте кусок"), true);
        return;
    }
    if (lanes.empty())
        return;
    auto base = selLane >= 0 ? selLane : 0;
    auto at = engine.position();
    auto items = clipboard;
    std::vector<std::pair<int, int>> fresh;
    edit ([&] (std::vector<Lane>& l) {
        for (auto& item : items)
        {
            auto target = juce::jmin ((int) l.size() - 1, base + item.laneRel);
            auto spec = item.spec;
            spec.offset = at + item.rel - spec.trimStart;
            l[(size_t) target].clips.push_back (spec);
            fresh.push_back ({ target, (int) l[(size_t) target].clips.size() - 1 });
        }
    }, u8 ("Вставлено. Кусок можно тянуть мышью"));
    picks = fresh;
    rebuildLanesLook();
}

void Board::duplicate()
{
    if (picks.empty() || ! copy())
        return;
    double end = 0;
    for (auto [pl, pk] : picks)
        end = juce::jmax (end, lanes[(size_t) pl].clips[(size_t) pk].end());
    auto lane0 = (int) lanes.size();
    for (auto [pl, pk] : picks)
        lane0 = juce::jmin (lane0, pl);
    auto keepSel = selLane;
    selLane = lane0;
    onSeek (end);
    paste();
    selLane = keepSel;
}

bool Board::deleteSelected (bool quiet)
{
    if (! picks.empty())
    {
        auto order = picks;
        std::sort (order.begin(), order.end(), [] (auto& a, auto& b) { return a > b; });
        auto n = order.size();
        edit ([order] (std::vector<Lane>& l) {
            for (auto [pl, pk] : order)
                l[(size_t) pl].clips.erase (l[(size_t) pl].clips.begin() + pk);
        }, quiet ? juce::String() : (n > 1 ? u8 ("Удалено кусков: ") + juce::String ((int) n) : u8 ("Кусок удалён")) + u8 (". Вернуть — ↶ (Ctrl+Z)"));
        picks.clear();
        return true;
    }
    if (hasRegion())
    {
        auto a = regionA, b = regionB;
        auto lane = selLane;
        edit ([a, b, lane] (std::vector<Lane>& l) {
            for (int i = 0; i < (int) l.size(); ++i)
            {
                if (lane >= 0 && i != lane)
                    continue;
                std::vector<ClipSpec> kept;
                for (auto& c : l[(size_t) i].clips)
                {
                    if (c.end() <= a || c.start() >= b)
                    {
                        kept.push_back (c);
                        continue;
                    }
                    if (c.start() < a - 0.02)
                    {
                        auto left = c;
                        left.trimEnd = a - c.offset;
                        kept.push_back (left);
                    }
                    if (c.end() > b + 0.02)
                    {
                        auto right = c;
                        right.trimStart = b - c.offset;
                        kept.push_back (right);
                    }
                }
                l[(size_t) i].clips = kept;
            }
        }, quiet ? juce::String() : (lane >= 0 ? u8 ("Выделенное убрано с дорожки") : u8 ("Выделенное убрано со всех дорожек")) + u8 (". Вернуть — ↶ (Ctrl+Z)"));
        return true;
    }
    if (onSay && ! quiet)
        onSay (u8 ("Нажмите на кусок (с Ctrl — несколько) или выделите место на линейке"), true);
    return false;
}

void Board::cutOut()
{
    if (copy() && deleteSelected (true) && onSay)
        onSay (u8 ("Вырезано — поставьте курсор и «Вставить» (Ctrl+V)"), false);
}

void Board::deselect()
{
    picks.clear();
    selLane = -1;
    setRegion (0, 0);
    updateTools();
    rebuildLanesLook();
}

void Board::setRegionLive (double a, double b)
{
    regionA = a;
    regionB = b;
    overlay->repaint();
    ruler->repaint();
}

void Board::setRegion (double a, double b)
{
    regionA = juce::jmin (a, b);
    regionB = juce::jmax (a, b);
    if (hasRegion())
        engine.setLoop (regionA, regionB);
    else
    {
        regionA = regionB = 0;
        engine.loopOn = false;
        engine.setLoop (0, 0);
    }
    updateTools();
    viewChanged();
}

void Board::updateTools()
{
    auto something = ! picks.empty() || hasRegion();
    splitBtn.setEnabled (! lanes.empty());
    copyBtn.setEnabled (something);
    cutBtn.setEnabled (something);
    delBtn.setEnabled (something);
    pasteBtn.setEnabled (! clipboard.empty() && ! lanes.empty());
    clearBtn.setEnabled (something || selLane >= 0);
    undoBtn.setEnabled (! undos.empty());
    redoBtn.setEnabled (! redos.empty());
}

void Board::renameLane (int i)
{
    if (! juce::isPositiveAndBelow (i, (int) lanes.size()))
        return;
    auto* w = new juce::AlertWindow (u8 ("Название дорожки"), {}, juce::MessageBoxIconType::NoIcon);
    w->addTextEditor ("name", lanes[(size_t) i].label);
    w->addButton (u8 ("Сохранить"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton (u8 ("Отмена"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    juce::Component::SafePointer<Board> safe (this);
    w->enterModalState (true, juce::ModalCallbackFunction::create ([safe, w, i] (int r) {
        auto fresh = w->getTextEditorContents ("name").trim();
        if (safe == nullptr || r != 1 || fresh.isEmpty() || ! juce::isPositiveAndBelow (i, (int) safe->lanes.size()))
            return;
        safe->edit ([i, fresh] (std::vector<Lane>& l) { l[(size_t) i].label = fresh; }, u8 ("Переименовано"));
    }), true);
}

void Board::showFx (int i)
{
    if (! juce::isPositiveAndBelow (i, (int) rows.size()))
        return;
    selectLane (i);
    if (inspectorView.isVisible())
        return;                                  // всё есть справа, в панели свойств
    auto area = rows[(size_t) i]->getScreenBounds().removeFromLeft (headerWidth);
    juce::CallOutBox::launchAsynchronously (std::make_unique<FxPanel> (*this, i), area, nullptr);
}

void Board::laneMenu (int lane, int clip, double t)
{
    juce::PopupMenu m;
    juce::Component::SafePointer<Board> safe (this);
    if (clip >= 0)
    {
        if (! picked (lane, clip))
            picks = { { lane, clip } };
        rebuildLanesLook();
        updateTools();
        m.addItem (u8 ("Разрезать здесь"), [this, lane, t] {
            onSeek (t);
            auto keep = selLane;
            selLane = lane;
            split();
            selLane = keep;
        });
        m.addItem (u8 ("Копировать"), [this] { copy(); });
        m.addItem (u8 ("Вырезать"), [this] { cutOut(); });
        m.addItem (u8 ("Дублировать — следом"), [this] { duplicate(); });
        m.addSeparator();
        m.addItem (u8 ("Удалить кусок"), [this] { deleteSelected(); });
    }
    else
    {
        m.addItem (u8 ("Переименовать"), [this, lane] { renameLane (lane); });
        m.addItem (u8 ("Эффекты…"), [this, lane] { showFx (lane); });
        m.addItem (u8 ("Цвет…"), [this, lane] { colourMenu (lane); });
        juce::PopupMenu heights;
        for (auto [label, h] : { std::pair<const char*, int> { "Низкая", 50 }, { "Средняя", 76 }, { "Высокая", 130 }, { "Очень высокая", 200 } })
        {
            heights.addItem (u8 (label), [this, lane, h = h] {
                lanes[(size_t) lane].height = h;
                layoutLanes();
                if (onSaveOnly)
                    onSaveOnly();
            });
            heights.addItem (u8 (label) + u8 (" — все дорожки"), [this, h = h] {
                for (auto& l : lanes)
                    l.height = h;
                layoutLanes();
                if (onSaveOnly)
                    onSaveOnly();
            });
        }
        m.addSubMenu (u8 ("Высота"), heights);
        m.addItem (u8 ("Дублировать дорожку"), [this, lane] {
            edit ([lane] (std::vector<Lane>& l) {
                auto copyLane = l[(size_t) lane];
                copyLane.uid = Lane::newUid();
                copyLane.label << u8 (" (копия)");
                l.insert (l.begin() + lane + 1, copyLane);
            }, u8 ("Дорожка продублирована"));
        });
        m.addItem (u8 ("Громкость, панорама и эффекты — как было"), [this, lane] {
            auto& l = lanes[(size_t) lane];
            l.gain = 1.0f;
            l.pan = 0.0f;
            l.fx = {};
            laneChanged (lane, nullptr);
        });
        m.addSeparator();
        m.addItem (u8 ("Убрать дорожку"), [this, lane] {
            edit ([lane] (std::vector<Lane>& l) { l.erase (l.begin() + lane); }, u8 ("Дорожка убрана. Вернуть — ↶ (Ctrl+Z)"));
        });
    }
    m.showMenuAsync (juce::PopupMenu::Options().withMousePosition());
}
