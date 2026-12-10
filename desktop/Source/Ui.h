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
inline const juce::Colour bg (0xff131316), panel (0xff1c1c22), panelHi (0xff272730), line (0xff2e2e38),
    accent (0xffe5a852), muted (0xffa6a3ae), text (0xffece8e1), bad (0xffffb4ab), good (0xff34d399),
    wave (0xff8f8a9e), loop (0x3384c5ff);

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
    Look()
        : juce::LookAndFeel_V4 (juce::LookAndFeel_V4::ColourScheme (0xff131316u, 0xff1c1c22u, 0xff1c1c22u, 0xff2e2e38u, 0xffece8e1u,
                                                                  0xff272730u, 0xff15161cu, 0xffe5a852u, 0xffece8e1u))
    {
        setColour (juce::ResizableWindow::backgroundColourId, bg);
        setColour (juce::TextButton::buttonColourId, panelHi);
        setColour (juce::TextButton::buttonOnColourId, accent);
        setColour (juce::TextButton::textColourOnId, juce::Colour (0xff2a1800));
        setColour (juce::ComboBox::backgroundColourId, panelHi);
        setColour (juce::ComboBox::outlineColourId, line);
        setColour (juce::PopupMenu::backgroundColourId, panel);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha (0.25f));
        setColour (juce::PopupMenu::highlightedTextColourId, text);
        setColour (juce::Slider::thumbColourId, accent);
        setColour (juce::Slider::trackColourId, accent.withAlpha (0.55f));
        setColour (juce::Slider::backgroundColourId, line);
        setColour (juce::Slider::rotarySliderFillColourId, accent);
        setColour (juce::Slider::rotarySliderOutlineColourId, line);
        setColour (juce::TextEditor::backgroundColourId, panelHi);
        setColour (juce::TextEditor::outlineColourId, line);
        setColour (juce::ListBox::backgroundColourId, panel);
        setColour (juce::ScrollBar::thumbColourId, juce::Colour (0xff4a4a56));
        setColour (juce::ToggleButton::tickColourId, accent);
        setColour (juce::AlertWindow::backgroundColourId, panel);
        setColour (juce::TooltipWindow::backgroundColourId, panelHi);
        setColour (juce::TooltipWindow::textColourId, text);
    }

    juce::Font getTextButtonFont (juce::TextButton&, int height) override
    {
        return juce::FontOptions (juce::jmin (15.0f, (float) height * 0.55f));
    }
};
} // namespace ui
