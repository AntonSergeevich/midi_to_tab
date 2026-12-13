#pragma once
#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <juce_gui_extra/juce_gui_extra.h>
#include "Store.h"

// Общее для окон: цвета сайта, русские строки, списки выходов карты
namespace ui
{
// Три темы NASLUX: тёмный графит и пастельный акцент. Цвета -- переменные:
// сменили тему -- перерисовали окно, и всё уже в новых цветах.
inline juce::Colour bg, panel, panelHi, line, accent, accentSoft, ink, muted, text, bad, good, wave, loop;
inline int themeIndex = 0;
inline juce::Colour palette[6];                  // цвета дорожек

struct ThemeInfo
{
    const char* name;
    juce::uint32 bg, panel, panelHi, line, text, muted, accent, ink;
    juce::uint32 pal[6];
};

inline const ThemeInfo themes[3] = {
    { "Янтарь", 0xff16151a, 0xff1f1d24, 0xff2a2730, 0xff35313d, 0xfff4f0ea, 0xffa8a1b3, 0xfff2c48d, 0xff2b1d0e,
      { 0xfff2c48d, 0xffe9a6a0, 0xff9cc8f0, 0xffa8e0c6, 0xffc9b6f2, 0xffefdc8f } },
    { "Мята", 0xff121716, 0xff1a211f, 0xff232d2a, 0xff2f3b37, 0xffecf4f0, 0xff9fb3ab, 0xffa8e0c6, 0xff0d2a1f,
      { 0xffa8e0c6, 0xff9cc8f0, 0xffefdc8f, 0xffe9a6a0, 0xffc9b6f2, 0xfff2c48d } },
    { "Лаванда", 0xff15131b, 0xff1d1a26, 0xff272333, 0xff353045, 0xfff1eef8, 0xffaca5c0, 0xffc9b6f2, 0xff1f1736,
      { 0xffc9b6f2, 0xfff2b6d3, 0xff9cc8f0, 0xffa8e0c6, 0xfff2c48d, 0xffefdc8f } },
};

inline void setTheme (int i)
{
    themeIndex = juce::jlimit (0, 2, i);
    auto& t = themes[themeIndex];
    bg = juce::Colour (t.bg);
    panel = juce::Colour (t.panel);
    panelHi = juce::Colour (t.panelHi);
    line = juce::Colour (t.line);
    text = juce::Colour (t.text);
    muted = juce::Colour (t.muted);
    accent = juce::Colour (t.accent);
    ink = juce::Colour (t.ink);
    accentSoft = accent.withAlpha (0.14f);
    bad = juce::Colour (0xffe9a6a0);
    good = juce::Colour (0xff9fdcb5);
    wave = muted;
    loop = accent.withAlpha (0.13f);
    for (int k = 0; k < 6; ++k)
        palette[k] = juce::Colour (t.pal[k]);
}

inline const bool themeReady = (setTheme (0), true);   // цвета есть с первой секунды

// Цвет дорожки: свой (из палитры) или по номеру
inline juce::Colour laneColour (int colour, int index)
{
    return palette[(colour >= 0 ? colour : index) % 6];
}

// Значки -- линиями, как на сайте (эмодзи на Windows рисуются по-разному)
enum class Icon { play, pause, stop, prev, next, toStart, repeat, lock, metro, chevron, gear, close, plus };

inline void drawIcon (juce::Graphics& g, Icon icon, juce::Rectangle<float> r, juce::Colour c)
{
    auto s = juce::jmin (r.getWidth(), r.getHeight());
    r = r.withSizeKeepingCentre (s, s);
    auto x = r.getX(), y = r.getY();
    auto P = [&] (float px, float py) { return juce::Point<float> (x + px * s / 24.0f, y + py * s / 24.0f); };
    juce::Path p;
    g.setColour (c);
    auto stroke = [&] { g.strokePath (p, juce::PathStrokeType (juce::jmax (1.5f, s / 12.0f), juce::PathStrokeType::curved,
                                                             juce::PathStrokeType::rounded)); };
    switch (icon)
    {
        case Icon::play: p.addTriangle (P (8, 5), P (8, 19), P (19, 12)); g.fillPath (p); break;
        case Icon::pause:
            p.addRoundedRectangle (P (6, 5).x, P (6, 5).y, s * 4 / 24, s * 14 / 24, s / 24);
            p.addRoundedRectangle (P (14, 5).x, P (14, 5).y, s * 4 / 24, s * 14 / 24, s / 24);
            g.fillPath (p);
            break;
        case Icon::stop: p.addRoundedRectangle (P (6, 6).x, P (6, 6).y, s / 2, s / 2, s / 12); g.fillPath (p); break;
        case Icon::prev:
        case Icon::toStart:
            p.addTriangle (P (18, 6), P (18, 18), P (9, 12));
            p.addRectangle (P (6, 6).x, P (6, 6).y, s * 2 / 24, s / 2);
            g.fillPath (p);
            break;
        case Icon::next:
            p.addTriangle (P (6, 6), P (6, 18), P (15, 12));
            p.addRectangle (P (16, 6).x, P (16, 6).y, s * 2 / 24, s / 2);
            g.fillPath (p);
            break;
        case Icon::repeat:
            p.startNewSubPath (P (4, 11)); p.lineTo (P (4, 9)); p.quadraticTo (P (4, 6), P (7, 6)); p.lineTo (P (20, 6));
            p.startNewSubPath (P (17, 3)); p.lineTo (P (20, 6)); p.lineTo (P (17, 9));
            p.startNewSubPath (P (20, 13)); p.lineTo (P (20, 15)); p.quadraticTo (P (20, 18), P (17, 18)); p.lineTo (P (4, 18));
            p.startNewSubPath (P (7, 21)); p.lineTo (P (4, 18)); p.lineTo (P (7, 15));
            stroke();
            break;
        case Icon::lock:
            p.addRoundedRectangle (P (5, 11).x, P (5, 11).y, s * 14 / 24, s * 10 / 24, s / 12);
            p.startNewSubPath (P (8, 11)); p.lineTo (P (8, 7)); p.quadraticTo (P (8, 3), P (12, 3));
            p.quadraticTo (P (16, 3), P (16, 7)); p.lineTo (P (16, 11));
            stroke();
            break;
        case Icon::metro:
            p.startNewSubPath (P (9, 3)); p.lineTo (P (15, 3)); p.lineTo (P (18, 21)); p.lineTo (P (6, 21)); p.closeSubPath();
            p.startNewSubPath (P (12, 15)); p.lineTo (P (17, 8));
            stroke();
            break;
        case Icon::chevron: p.startNewSubPath (P (6, 9)); p.lineTo (P (12, 15)); p.lineTo (P (18, 9)); stroke(); break;
        case Icon::close: p.startNewSubPath (P (6, 6)); p.lineTo (P (18, 18)); p.startNewSubPath (P (18, 6)); p.lineTo (P (6, 18)); stroke(); break;
        case Icon::plus: p.startNewSubPath (P (12, 5)); p.lineTo (P (12, 19)); p.startNewSubPath (P (5, 12)); p.lineTo (P (19, 12)); stroke(); break;
        case Icon::gear:
            p.addEllipse (P (8, 8).x, P (8, 8).y, s / 3, s / 3);
            for (int k = 0; k < 8; ++k)
            {
                auto a = k * juce::MathConstants<float>::pi / 4;
                auto c0 = P (12, 12);
                p.startNewSubPath (c0.x + std::cos (a) * s * 0.3f, c0.y + std::sin (a) * s * 0.3f);
                p.lineTo (c0.x + std::cos (a) * s * 0.42f, c0.y + std::sin (a) * s * 0.42f);
            }
            stroke();
            break;
    }
}

// Кнопка-значок или значок с подписью; «главная» -- залита акцентом,
// «круглая» -- как большая кнопка «Играть»
class IconButton : public juce::Button
{
public:
    IconButton (Icon i, juce::String label = {}) : juce::Button (label), icon (i) {}
    Icon icon;
    bool primary = false, round = false, outlined = false;
    float iconSize = 0;                          // 0 -- по высоте
    juce::String sub;                            // вторая строка подписи (мелко)

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        auto r = getLocalBounds().toFloat().reduced (0.5f);
        auto on = getToggleState();
        auto fill = primary || on ? accent : panelHi;
        if (outlined && ! on)
            fill = accentSoft;
        if (! isEnabled())
            fill = fill.withMultipliedAlpha (0.45f);
        else if (down)
            fill = fill.darker (0.15f);
        else if (over)
            fill = fill.brighter (0.08f);
        auto radius = round ? r.getHeight() / 2 : juce::jmin (12.0f, r.getHeight() / 3.5f);
        g.setColour (fill);
        g.fillRoundedRectangle (r, radius);
        if (outlined)
        {
            g.setColour (accent);
            g.drawRoundedRectangle (r.reduced (0.5f), radius, 1.5f);
        }
        auto fg = primary || on ? ink : ui::text;
        if (! isEnabled())
            fg = fg.withMultipliedAlpha (0.5f);
        auto label = getButtonText();
        auto is = iconSize > 0 ? iconSize : r.getHeight() * 0.42f;
        if (label.isEmpty())
        {
            drawIcon (g, icon, r.withSizeKeepingCentre (is, is), fg);
            return;
        }
        auto inner = r.reduced (12.0f, 0);
        drawIcon (g, icon, inner.removeFromLeft (is).withSizeKeepingCentre (is, is), outlined && ! on ? accent : fg);
        inner.removeFromLeft (8.0f);
        g.setColour (fg);
        if (sub.isNotEmpty())
        {
            g.setFont (juce::FontOptions (12.0f));
            g.setColour (outlined ? accent : fg.withAlpha (0.75f));
            g.drawText (sub, inner.removeFromTop (inner.getHeight() / 2).toNearestInt(), juce::Justification::bottomLeft, true);
            g.setColour (fg);
            g.setFont (juce::FontOptions (18.0f, juce::Font::bold));
            g.drawText (label, inner.toNearestInt(), juce::Justification::topLeft, true);
        }
        else
        {
            g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
            g.drawText (label, inner.toNearestInt(), juce::Justification::centredLeft, true);
        }
    }
};

// Кнопка панели монтажа: слово и клавиша рядом (S, Ctrl Z)
class ToolButton : public juce::Button
{
public:
    ToolButton() : juce::Button ({}) {}
    juce::String key;

    int idealWidth (bool withKey) const
    {
        auto w = juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (13.5f), getButtonText()) + 20;
        if (withKey && key.isNotEmpty())
            w += juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (11.0f), key) + 16;
        return w;
    }
    bool showKey = true;

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        auto r = getLocalBounds().toFloat();
        if (isEnabled() && (over || down))
        {
            g.setColour (panelHi.withAlpha (down ? 1.0f : 0.7f));
            g.fillRoundedRectangle (r, 8);
        }
        auto fg = isEnabled() ? ui::text : muted.withAlpha (0.5f);
        auto inner = r.reduced (10, 0);
        if (showKey && key.isNotEmpty())
        {
            auto kw = (float) juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (11.0f), key) + 10;
            auto kb = inner.removeFromRight (kw).withSizeKeepingCentre (kw, 18);
            g.setColour (panel.withAlpha (isEnabled() ? 1.0f : 0.5f));
            g.fillRoundedRectangle (kb, 4);
            g.setColour (muted.withAlpha (isEnabled() ? 1.0f : 0.5f));
            g.setFont (juce::FontOptions (11.0f));
            g.drawText (key, kb, juce::Justification::centred);
            inner.removeFromRight (6);
        }
        g.setColour (fg);
        g.setFont (juce::FontOptions (13.5f));
        g.drawText (getButtonText(), inner, juce::Justification::centredLeft, true);
    }
};

// Кружок темы: цвет акцента темы, выбранная -- с обводкой
class ThemeDot : public juce::Button
{
public:
    explicit ThemeDot (int i) : juce::Button ({}), index (i) {}
    int index;
    void paintButton (juce::Graphics& g, bool over, bool) override
    {
        auto r = getLocalBounds().toFloat().reduced (3);
        g.setColour (juce::Colour (themes[index].accent));
        g.fillEllipse (r.reduced (over ? 1.5f : 2.5f));
        if (themeIndex == index)
        {
            g.setColour (juce::Colour (themes[index].accent));
            g.drawEllipse (r.expanded (1.5f), 2.0f);
        }
    }
};

// Плашка состояния: цветная точка и текст (звук, память)
class Pill : public juce::Button
{
public:
    Pill() : juce::Button ({}) {}
    juce::Colour dot;
    void paintButton (juce::Graphics& g, bool over, bool) override
    {
        auto r = getLocalBounds().toFloat();
        g.setColour (over && isEnabled() ? panelHi : panel);
        g.fillRoundedRectangle (r, 10);
        auto in = r.reduced (12, 0);
        g.setColour (dot);
        g.fillEllipse (in.removeFromLeft (8).withSizeKeepingCentre (8, 8));
        in.removeFromLeft (8);
        g.setColour (muted);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText (getButtonText(), in, juce::Justification::centredLeft, true);
    }
    int idealWidth() const { return juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (12.0f), getButtonText()) + 42; }
};

inline juce::String u8 (const char* s) { return juce::String::fromUTF8 (s); }

inline juce::String clock (double s, bool tenths = false)
{
    if (s < 0)
        s = 0;
    auto t = (int) s;
    auto out = juce::String (t / 60) + ":" + juce::String (t % 60).paddedLeft ('0', 2);
    if (tenths)
        out << "." << juce::String ((int) ((s - t) * 10.0));
    return out;
}

// Выходы карты: стерео-пары, потом каждый по отдельности
inline void fillRoutes (juce::ComboBox& box, const juce::StringArray& names, int count, Route selected,
                        const juce::String& prefix = {})
{
    box.clear (juce::dontSendNotification);
    count = juce::jmax (1, count);
    auto named = [&names] (int c) {
        auto n = names[c].trim();
        return n.isEmpty() || n.containsOnly ("0123456789 ") ? juce::String() : n;
    };
    box.addSectionHeading (u8 ("Стерео"));
    for (int c = 0; c + 1 < count; c += 2)
    {
        auto hint = named (c);
        box.addItem (prefix + Route { c, true }.text() + (hint.isNotEmpty() ? "  (" + hint + ")" : juce::String()),
                     Route { c, true }.toId());
    }
    box.addSectionHeading (u8 ("Моно"));
    for (int c = 0; c < count; ++c)
    {
        auto hint = named (c);
        box.addItem (prefix + Route { c, false }.text() + (hint.isNotEmpty() ? "  (" + hint + ")" : juce::String()),
                     Route { c, false }.toId());
    }
    auto id = selected.toId();
    if (box.indexOfItemId (id) < 0)
        id = Route { 0, count > 1 }.toId();
    box.setSelectedId (id, juce::dontSendNotification);
}

class Look : public juce::LookAndFeel_V4
{
public:
    Look() { refresh(); }

    void refresh()
    {
        auto scheme = juce::LookAndFeel_V4::ColourScheme (bg, panel, panel, line, text, panelHi, panel, accent, text);
        setColourScheme (scheme);
        setColour (juce::ResizableWindow::backgroundColourId, bg);
        setColour (juce::TextButton::buttonColourId, panelHi);
        setColour (juce::TextButton::buttonOnColourId, accent);
        setColour (juce::TextButton::textColourOnId, ink);
        setColour (juce::TextButton::textColourOffId, text);
        setColour (juce::ComboBox::backgroundColourId, panelHi);
        setColour (juce::ComboBox::outlineColourId, line);
        setColour (juce::ComboBox::textColourId, text);
        setColour (juce::ComboBox::arrowColourId, muted);
        setColour (juce::PopupMenu::backgroundColourId, panel);
        setColour (juce::PopupMenu::textColourId, text);
        setColour (juce::PopupMenu::headerTextColourId, muted);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha (0.25f));
        setColour (juce::PopupMenu::highlightedTextColourId, text);
        setColour (juce::Slider::thumbColourId, accent);
        setColour (juce::Slider::trackColourId, accent.withAlpha (0.55f));
        setColour (juce::Slider::backgroundColourId, line);
        setColour (juce::Slider::rotarySliderFillColourId, accent);
        setColour (juce::Slider::rotarySliderOutlineColourId, line);
        setColour (juce::Slider::textBoxTextColourId, text);
        setColour (juce::Slider::textBoxOutlineColourId, line);
        setColour (juce::Label::textColourId, text);
        setColour (juce::TextEditor::backgroundColourId, panelHi);
        setColour (juce::TextEditor::outlineColourId, line);
        setColour (juce::TextEditor::textColourId, text);
        setColour (juce::ListBox::backgroundColourId, panel);
        setColour (juce::ScrollBar::thumbColourId, line.brighter (0.35f));
        setColour (juce::ToggleButton::tickColourId, accent);
        setColour (juce::ToggleButton::textColourId, text);
        setColour (juce::AlertWindow::backgroundColourId, panel);
        setColour (juce::AlertWindow::textColourId, text);
        setColour (juce::TooltipWindow::backgroundColourId, panelHi);
        setColour (juce::TooltipWindow::textColourId, text);
        setColour (juce::CaretComponent::caretColourId, accent);
        setColour (juce::DocumentWindow::backgroundColourId, bg);
    }

    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour& base, bool over, bool down) override
    {
        auto r = b.getLocalBounds().toFloat().reduced (0.5f);
        auto c = base;
        if (! b.isEnabled())
            c = c.withMultipliedAlpha (0.5f);
        else if (down)
            c = c.darker (0.15f);
        else if (over)
            c = c.brighter (0.08f);
        g.setColour (c);
        g.fillRoundedRectangle (r, juce::jmin (10.0f, r.getHeight() / 3.2f));
    }

    void drawComboBox (juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& box) override
    {
        auto r = juce::Rectangle<float> (0, 0, (float) w, (float) h).reduced (0.5f);
        g.setColour (box.findColour (juce::ComboBox::backgroundColourId));
        g.fillRoundedRectangle (r, 8.0f);
        g.setColour (box.findColour (juce::ComboBox::outlineColourId));
        g.drawRoundedRectangle (r, 8.0f, 1.0f);
        drawIcon (g, Icon::chevron, juce::Rectangle<float> ((float) w - 22, (float) h / 2 - 6, 12, 12), muted);
    }

    // Ползунки -- тонкая полоса и круглая ручка, как на сайте
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float minPos, float maxPos,
                           juce::Slider::SliderStyle style, juce::Slider& s) override
    {
        if (style != juce::Slider::LinearHorizontal)
            return juce::LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, pos, minPos, maxPos, style, s);
        auto cy = (float) y + (float) h / 2;
        auto track = juce::Rectangle<float> ((float) x, cy - 2, (float) w, 4);
        g.setColour (s.findColour (juce::Slider::backgroundColourId));
        g.fillRoundedRectangle (track, 2);
        auto fillColour = s.findColour (juce::Slider::trackColourId);
        if (! fillColour.isTransparent())
        {
            auto from = s.getMinimum() < 0 && s.getMaximum() > 0 ? (float) s.getPositionOfValue (0.0) : (float) x;
            g.setColour (fillColour);
            g.fillRoundedRectangle (juce::Rectangle<float> (juce::jmin (from, pos), cy - 2, std::abs (pos - from), 4), 2);
        }
        auto r = juce::jmin (7.0f, (float) h / 2 - 1);
        g.setColour (s.findColour (juce::Slider::thumbColourId));
        g.fillEllipse (pos - r, cy - r, r * 2, r * 2);
    }

    int getSliderThumbRadius (juce::Slider&) override { return 7; }

    juce::Font getTextButtonFont (juce::TextButton&, int height) override
    {
        return juce::FontOptions (juce::jmin (15.0f, (float) height * 0.55f));
    }
};
} // namespace ui
