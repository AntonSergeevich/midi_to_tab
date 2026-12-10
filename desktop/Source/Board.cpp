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
    explicit Ruler (Board& b) : board (b) {}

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
            g.setFont (juce::FontOptions (13.0f, juce::Font::bold));
            for (auto& c : song->chords)
            {
                auto x0 = board.xOf (c.start, w), x1 = board.xOf (c.end, w);
                if (x1 < 0 || x0 > w)
                    continue;
                g.setColour (line);
                g.drawVerticalLine ((int) x0, (float) top + 3, (float) h - 3);
                if (x1 - x0 > 22)
                {
                    g.setColour (accent);
                    g.drawText (c.name, (int) x0 + 4, top, (int) (x1 - x0) - 6, h - top, juce::Justification::centredLeft, true);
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
        // петля -- по тактам, если они есть (Shift -- точно, как ведёте)
        auto from = juce::jmin (downT, t), to = juce::jmax (downT, t);
        if (! e.mods.isShiftDown() && board.song != nullptr && board.song->downbeats.size() > 1)
        {
            auto& d = board.song->downbeats;
            auto snap = [&d] (double x) {
                auto it = std::min_element (d.begin(), d.end(), [x] (double a, double b) { return std::abs (a - x) < std::abs (b - x); });
                return *it;
            };
            from = snap (from);
            to = snap (to);
        }
        board.engine.setLoop (from, to);
        board.engine.loopOn = to - from > 0.05;
        board.viewChanged();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (! dragged)
            board.seekTo (juce::jlimit (0.0, board.length(), board.tOf ((float) e.x, getWidth())));
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        board.mouseWheelMove (e.getEventRelativeTo (&board), w);
    }

private:
    Board& board;
    double downT = 0;
    bool dragged = false;
};

// ---------------------------------------------------------------- курсор и петля

class Board::Overlay : public juce::Component
{
public:
    explicit Overlay (Board& b) : board (b) { setInterceptsMouseClicks (false, false); }

    void paint (juce::Graphics& g) override
    {
        auto w = getWidth(), h = getHeight();
        auto lf = board.engine.loopStart(), lt = board.engine.loopEnd();
        if (lt - lf > 0.05)
        {
            auto x0 = board.xOf (lf, w), x1 = board.xOf (lt, w);
            auto on = board.engine.loopOn.load();
            g.setColour (on ? loop : loop.withMultipliedAlpha (0.35f));
            g.fillRect (juce::Rectangle<float> (x0, 0, x1 - x0, (float) h));
            g.setColour (juce::Colour (0xff84c5ff).withAlpha (on ? 0.9f : 0.35f));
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

    void moved (int newX)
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

// ---------------------------------------------------------------- дорожка

class Board::LaneRow : public juce::Component, private juce::ChangeListener
{
public:
    LaneRow (Board& b, int i, juce::AudioThumbnail* t) : board (b), index (i), thumb (t)
    {
        auto& track = *board.engine.tracks()[(size_t) i];
        name.setText (track.name, juce::dontSendNotification);
        name.setColour (juce::Label::textColourId, text);
        name.setFont (juce::FontOptions (14.5f, juce::Font::bold));
        name.setEditable (false, true, false);
        name.setTooltip (u8 ("Двойной щелчок — переименовать"));
        name.onTextChange = [this] {
            tr().name = name.getText().trim().isEmpty() ? tr().file.getFileNameWithoutExtension() : name.getText().trim();
            changed();
        };
        addAndMakeVisible (name);

        for (auto* btn : { &muteBtn, &soloBtn })
        {
            btn->setClickingTogglesState (true);
            addAndMakeVisible (btn);
        }
        muteBtn.setButtonText ("M");
        soloBtn.setButtonText ("S");
        muteBtn.setTooltip (u8 ("Заглушить дорожку"));
        soloBtn.setTooltip (u8 ("Только эта дорожка (можно несколько)"));
        muteBtn.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffc0563f));
        muteBtn.setColour (juce::TextButton::textColourOnId, text);
        muteBtn.setToggleState (track.mute, juce::dontSendNotification);
        soloBtn.setToggleState (track.solo, juce::dontSendNotification);
        muteBtn.onClick = [this] { tr().mute = muteBtn.getToggleState(); changed(); repaint(); };
        soloBtn.onClick = [this] { tr().solo = soloBtn.getToggleState(); changed(); board.rebuildLanesLook(); };

        removeBtn.setButtonText (u8 ("×"));
        removeBtn.setTooltip (u8 ("Убрать дорожку из этой песни (файл останется)"));
        removeBtn.onClick = [this] { if (board.onRemoveLane) board.onRemoveLane (index); };
        addAndMakeVisible (removeBtn);

        vol.setSliderStyle (juce::Slider::LinearHorizontal);
        vol.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        vol.setRange (0.0, 1.5, 0.01);
        vol.setValue (track.gain.load(), juce::dontSendNotification);
        vol.setDoubleClickReturnValue (true, 1.0);
        vol.setPopupDisplayEnabled (true, true, nullptr);
        vol.textFromValueFunction = [] (double v) {
            return v < 0.001 ? u8 ("тишина") : juce::String (juce::Decibels::gainToDecibels (v), 1) + u8 (" дБ");
        };
        vol.setTooltip (u8 ("Громкость (двойной щелчок — как было)"));
        vol.onValueChange = [this] { tr().gain = (float) vol.getValue(); };
        vol.onDragEnd = [this] { changed(); };
        addAndMakeVisible (vol);

        pan.setSliderStyle (juce::Slider::LinearHorizontal);
        pan.setColour (juce::Slider::trackColourId, juce::Colours::transparentBlack);
        pan.setColour (juce::Slider::thumbColourId, muted);
        pan.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        pan.setRange (-1.0, 1.0, 0.01);
        pan.setValue (track.pan.load(), juce::dontSendNotification);
        pan.setDoubleClickReturnValue (true, 0.0);
        pan.setPopupDisplayEnabled (true, true, nullptr);
        pan.textFromValueFunction = [] (double v) {
            return std::abs (v) < 0.01 ? u8 ("центр") : (v < 0 ? u8 ("лево ") : u8 ("право ")) + juce::String ((int) std::abs (v * 100));
        };
        pan.setTooltip (u8 ("Панорама: лево — право (двойной щелчок — центр)"));
        pan.onValueChange = [this] { tr().pan = (float) pan.getValue(); };
        pan.onDragEnd = [this] { changed(); };
        addAndMakeVisible (pan);

        out.setTooltip (u8 ("Выход звуковой карты для этой дорожки"));
        out.onChange = [this] { tr().setRoute (Route::fromId (out.getSelectedId())); changed(); };
        addAndMakeVisible (out);
        refreshRoutes();
        if (thumb != nullptr)
            thumb->addChangeListener (this);
    }

    ~LaneRow() override
    {
        if (thumb != nullptr)
            thumb->removeChangeListener (this);
    }

    Engine::Track& tr() { return *board.engine.tracks()[(size_t) index]; }

    void refreshRoutes()
    {
        fillRoutes (out, board.engine.outputNames(), board.engine.outputCount(), tr().route(), u8 ("выход "));
        tr().setRoute (Route::fromId (out.getSelectedId()));     // такого выхода у карты нет -- на 1-2
    }

    void resized() override
    {
        auto r = getLocalBounds().removeFromLeft (headerWidth).reduced (10, 7).withTrimmedRight (14);
        auto top = r.removeFromTop (26);
        removeBtn.setBounds (top.removeFromRight (26).reduced (1));
        top.removeFromRight (4);
        soloBtn.setBounds (top.removeFromRight (28).reduced (1));
        muteBtn.setBounds (top.removeFromRight (28).reduced (1));
        name.setBounds (top);
        r.removeFromTop (6);
        auto bottom = r.removeFromTop (28);
        out.setBounds (bottom.removeFromRight (112));
        bottom.removeFromRight (12);
        pan.setBounds (bottom.removeFromRight (62));
        bottom.removeFromRight (6);
        vol.setBounds (bottom.reduced (2, 0));
    }

    void paint (juce::Graphics& g) override
    {
        auto& t = tr();
        auto header = getLocalBounds().removeFromLeft (headerWidth);
        g.setColour (panel);
        g.fillRect (header);
        // индикатор уровня: две полоски у края
        auto meter = header.removeFromRight (12).reduced (2, 8).toFloat();
        for (int c = 0; c < 2; ++c)
        {
            auto bar = meter.removeFromLeft (4.0f);
            meter.removeFromLeft (1.0f);
            g.setColour (line);
            g.fillRect (bar);
            auto lv = juce::jmin (1.0f, c == 0 ? shownL : shownR);
            g.setColour (lv > 0.98f ? bad : good);
            g.fillRect (bar.removeFromBottom (bar.getHeight() * lv));
        }
        g.setColour (muted.withAlpha (0.7f));
        g.setFont (juce::FontOptions (10.5f));
        g.drawText (u8 ("Л"), pan.getX() - 8, pan.getY(), 10, pan.getHeight(), juce::Justification::centred);
        g.drawText (u8 ("П"), pan.getRight() - 2, pan.getY(), 10, pan.getHeight(), juce::Justification::centred);
        g.drawVerticalLine (pan.getBounds().getCentreX(), (float) pan.getY() + 8, (float) pan.getBottom() - 8);
        auto waves = getLocalBounds().withTrimmedLeft (headerWidth);
        g.setColour (bg);
        g.fillRect (waves);
        auto audible = ! t.mute && (! board.anySolo() || t.solo);
        if (thumb != nullptr && thumb->getTotalLength() > 0)
        {
            auto from = board.viewStart, to = board.viewStart + board.shownLen();
            auto area = waves.reduced (0, 6);
            // дорожка короче окна -- волна только там, где она есть
            auto endX = board.xOf (thumb->getTotalLength(), area.getWidth());
            if (endX < area.getWidth())
                to = juce::jmin (to, thumb->getTotalLength()), area.setWidth (juce::jmax (0, (int) endX));
            g.setColour (audible ? wave : wave.withAlpha (0.3f));
            if (area.getWidth() > 0 && to > from)
                thumb->drawChannels (g, area, from, to, 1.0f);
        }
        else
        {
            g.setColour (muted);
            g.setFont (juce::FontOptions (12.0f));
            g.drawText (u8 ("рисуем волну…"), waves.reduced (10, 0), juce::Justification::centredLeft);
        }
        g.setColour (line);
        g.drawHorizontalLine (getHeight() - 1, 0, (float) getWidth());
    }

    void updateMeters()
    {
        auto& t = tr();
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

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
        {
            menu();
            return;
        }
        if (e.x >= headerWidth)
            board.seekTo (juce::jlimit (0.0, board.length(), board.tOf ((float) (e.x - headerWidth), getWidth() - headerWidth)));
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (e.mods.isCtrlDown() || e.mods.isShiftDown() || std::abs (w.deltaX) > std::abs (w.deltaY))
            board.mouseWheelMove (e.getEventRelativeTo (&board), w);
        else
            Component::mouseWheelMove (e, w);
    }

    void menu()
    {
        juce::PopupMenu m;
        m.addItem (u8 ("Переименовать"), [this] { name.showEditor(); });
        m.addItem (u8 ("Громкость и панорама — как было"), [this] {
            vol.setValue (1.0);
            pan.setValue (0.0);
            changed();
        });
        m.addSeparator();
        m.addItem (u8 ("Убрать дорожку"), [this] { if (board.onRemoveLane) board.onRemoveLane (index); });
        m.showMenuAsync (juce::PopupMenu::Options().withMousePosition());
    }

private:
    Board& board;
    int index;
    juce::AudioThumbnail* thumb;
    juce::Label name;
    juce::TextButton muteBtn, soloBtn, removeBtn;
    juce::Slider vol, pan;
    juce::ComboBox out;
    float shownL = 0, shownR = 0;

    void changed()
    {
        if (board.onLanesChanged)
            board.onLanesChanged();
    }

    void changeListenerCallback (juce::ChangeBroadcaster*) override { repaint(); }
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
    addBtn.setButtonText (u8 ("+ Добавить дорожку"));
    addBtn.setTooltip (u8 ("Файл с компьютера или дорожки из другой скачанной песни"));
    addBtn.onClick = [this] { if (onAddLane) onAddLane(); };
    holder.addAndMakeVisible (addBtn);
    zoomIn.setButtonText ("+");
    zoomOut.setButtonText (u8 ("−"));
    zoomFit.setButtonText (u8 ("вся песня"));
    zoomIn.setTooltip (u8 ("Крупнее (Ctrl + колесо)"));
    zoomOut.setTooltip (u8 ("Мельче"));
    zoomIn.onClick = [this] { zoom (0.5); };
    zoomOut.onClick = [this] { zoom (2.0); };
    zoomFit.onClick = [this] { zoomAll(); };
    for (auto* b : { &zoomIn, &zoomOut, &zoomFit })
        addAndMakeVisible (b);
    hScroll.addListener (this);
    hScroll.setAutoHide (false);
    addAndMakeVisible (hScroll);
    hint.setColour (juce::Label::textColourId, muted);
    hint.setFont (juce::FontOptions (12.5f));
    hint.setText (u8 ("Щелчок по линейке или волне — перейти. Протяните по линейке — петля (по тактам; с Shift — точно)."),
                  juce::dontSendNotification);
    addAndMakeVisible (hint);
    addAndMakeVisible (*overlay);
}

Board::~Board()
{
    rows.clear();
    hScroll.removeListener (this);
}

bool Board::anySolo() const
{
    auto& t = engine.tracks();
    return std::any_of (t.begin(), t.end(), [] (auto& x) { return x->solo.load(); });
}

void Board::rebuildLanesLook()
{
    for (auto& r : rows)
        r->repaint();
}

void Board::setSong (const LocalSong* s)
{
    song = s;
    viewStart = 0;
    viewLen = 0;
    viewChanged();
}

void Board::rebuildLanes()
{
    rows.clear();
    for (size_t i = 0; i < engine.tracks().size(); ++i)
    {
        auto row = std::make_unique<LaneRow> (*this, (int) i, thumbs->get (engine.tracks()[i]->file));
        holder.addAndMakeVisible (*row);
        rows.push_back (std::move (row));
    }
    resized();
    viewChanged();
}

void Board::refreshRoutes()
{
    for (auto& r : rows)
        r->refreshRoutes();
}

void Board::layoutLanes()
{
    auto w = view.getWidth() - view.getScrollBarThickness();
    for (size_t i = 0; i < rows.size(); ++i)
        rows[i]->setBounds (0, (int) i * laneHeight, w, laneHeight);
    auto y = (int) rows.size() * laneHeight;
    addBtn.setBounds (10, y + 10, 200, 32);
    addBtn.setVisible (! engine.tracks().empty() || song != nullptr);
    holder.setSize (w, y + 52);
}

void Board::paint (juce::Graphics& g)
{
    if (rows.empty())
    {
        g.setColour (muted);
        g.setFont (juce::FontOptions (16.0f));
        g.drawFittedText (song == nullptr ? u8 ("Откройте песню: слева нажмите на песню, под ней появятся её варианты —\n"
                                                 "двойной щелчок по варианту скачает (если нужно) и откроет его здесь.")
                                           : u8 ("В песне нет дорожек — «+ Добавить дорожку»"),
                          getLocalBounds().reduced (40).withTrimmedTop (rulerHeight), juce::Justification::centred, 3);
    }
    g.setColour (panel);
    g.fillRect (0, 0, headerWidth, rulerHeight);
    g.setColour (muted);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText (u8 ("такты"), 12, 0, headerWidth - 20, rulerHeight / 2, juce::Justification::centredRight);
    g.drawText (u8 ("аккорды"), 12, rulerHeight / 2, headerWidth - 20, rulerHeight / 2, juce::Justification::centredRight);
}

void Board::resized()
{
    auto r = getLocalBounds();
    auto bottom = r.removeFromBottom (30);
    zoomFit.setBounds (bottom.removeFromRight (90).reduced (2, 3));
    zoomIn.setBounds (bottom.removeFromRight (34).reduced (2, 3));
    zoomOut.setBounds (bottom.removeFromRight (34).reduced (2, 3));
    hint.setBounds (bottom.removeFromLeft (headerWidth + 40).withTrimmedLeft (4));
    hScroll.setBounds (bottom.reduced (6, 8));
    auto top = r.removeFromTop (rulerHeight);
    view.setBounds (r);
    auto waveW = view.getWidth() - view.getScrollBarThickness() - headerWidth;
    ruler->setBounds (top.getX() + headerWidth, top.getY(), waveW, rulerHeight);
    overlay->setBounds (headerWidth, 0, waveW, rulerHeight + juce::jmin (r.getHeight(), (int) rows.size() * laneHeight));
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
    if (engine.isPlaying() && viewLen > 0 && (pos > viewStart + viewLen * 0.92 || pos < viewStart))
    {
        viewStart = pos - viewLen * 0.08;
        viewChanged();
    }
    overlay->moved ((int) xOf (pos, w));
    for (auto& r : rows)
        r->updateMeters();
}

void Board::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    auto waveX = (float) (e.x - headerWidth);
    if (e.mods.isCtrlDown())
    {
        auto around = tOf (waveX, overlay->getWidth());
        zoom (w.deltaY > 0 ? 0.8 : 1.25, around);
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
