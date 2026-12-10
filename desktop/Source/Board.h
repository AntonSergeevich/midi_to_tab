#pragma once
#include "Ui.h"
#include "Engine.h"

// Мультитрек: линейка с тактами и аккордами (щелчок -- перейти, протянуть --
// петля), дорожки с волной и своими ручками, курсор поверх всего.
class Board : public juce::Component, private juce::ScrollBar::Listener
{
public:
    explicit Board (Engine& engine);
    ~Board() override;

    static constexpr int headerWidth = 340, rulerHeight = 46, laneHeight = 72;

    std::function<void()> onLanesChanged, onAddLane;
    std::function<void (int)> onRemoveLane;
    std::function<void (double)> onSeek;

    void setSong (const LocalSong* song);         // доли и аккорды для линейки
    void rebuildLanes();                         // после смены дорожек в движке
    void refreshRoutes();                        // сменилась карта -- списки выходов
    void tick();                                 // ~30 раз в секунду: курсор, индикаторы
    void zoom (double factor, double around = -1);
    void zoomAll();
    double barAt (double t, int& beatInBar) const;   // номер такта (с 1) и доля в нём

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    // общее для линейки, дорожек и курсора
    double viewStart = 0, viewLen = 0;
    double length() const { return juce::jmax (1.0, engine.length()); }
    double shownLen() const { return viewLen > 0 ? viewLen : length(); }
    float xOf (double t, int width) const { return (float) ((t - viewStart) / shownLen() * width); }
    double tOf (float x, int width) const { return viewStart + x / juce::jmax (1, width) * shownLen(); }
    void seekTo (double t);
    bool anySolo() const;
    void rebuildLanesLook();
    void viewChanged();

    Engine& engine;
    const LocalSong* song = nullptr;

private:
    class Ruler;
    class LaneRow;
    class Overlay;
    class Thumbs;

    std::unique_ptr<Thumbs> thumbs;
    std::unique_ptr<Ruler> ruler;
    std::unique_ptr<Overlay> overlay;
    std::vector<std::unique_ptr<LaneRow>> rows;
    juce::Viewport view;
    juce::Component holder;
    juce::TextButton addBtn, zoomIn, zoomOut, zoomFit;
    juce::ScrollBar hScroll { false };
    juce::Label hint;

    void scrollBarMoved (juce::ScrollBar*, double start) override;
    void layoutLanes();
};
