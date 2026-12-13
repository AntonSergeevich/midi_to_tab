#pragma once
#include "Ui.h"
#include "Engine.h"

// Мультитрек: линейка с тактами и аккордами, дорожки из кусков с волной и
// своими ручками, курсор поверх всего. Монтаж как на сайте: разрезать,
// тянуть кусок по времени и на другую дорожку, тянуть края, копировать,
// вырезать, вставить, удалить выделенное, отменить. Дорожки -- выше/ниже,
// перетащить за ⠿, переименовать, эффекты.
class Board : public juce::Component, private juce::ScrollBar::Listener
{
public:
    explicit Board (Engine& engine);
    ~Board() override;

    static constexpr int headerWidth = 212, rulerHeight = 46, inspectorWidth = 252;

    // модель: дорожки песни (то же, что играет звук)
    std::vector<Lane> lanes;
    std::function<void()> onStructure;          // куски/дорожки поменялись -- в звук и на диск
    std::function<void (int)> onParams;         // громкость/выход/эффекты дорожки -- в звук
    std::function<void()> onSaveOnly;           // высота -- только на диск
    std::function<void()> onAddLane;
    std::function<void (double)> onSeek;
    std::function<void (const juce::String&, bool)> onSay;

    void setSong (const LocalSong* song);         // доли и аккорды для линейки
    void setLanes (std::vector<Lane> fresh);     // открыли песню: без отмены
    void rebuildLanes();
    void refreshRoutes();
    void tick();                                 // ~30 раз в секунду: курсор, индикаторы
    void zoom (double factor, double around = -1);
    void zoomAll();
    double barAt (double t, int& beatInBar) const;

    // монтаж
    void edit (const std::function<void (std::vector<Lane>&)>& change, const juce::String& done = {});
    void split();
    bool copy();
    void cutOut();
    void paste();
    bool deleteSelected (bool quiet = false);
    void duplicate();
    void deselect();
    void undo();
    void redo();
    bool hasRegion() const { return regionB - regionA > 0.02; }
    void setRegion (double a, double b);        // выделение на линейке = петля
    void setRegionLive (double a, double b);    // пока тянут -- только показать
    void rebuildLanesLook();
    double regionStart() const { return regionA; }
    double regionEnd() const { return regionB; }
    void updateTools();
    void showFx (int lane);
    void renameLane (int lane);
    void selectLane (int lane);                 // выбрать дорожку: подсветка и панель свойств
    void laneChanged (int lane, juce::Component* from);  // громкость/цвет/выход -- в звук, в шапку и в панель
    void colourMenu (int lane);
    void restyle();                              // сменили тему
    void setInspectorShown (bool on);
    bool inspectorShown = true;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    // общее для линейки, дорожек и курсора
    double viewStart = 0, viewLen = 0;
    double length() const;
    double shownLen() const { return viewLen > 0 ? viewLen : length(); }
    float xOf (double t, int width) const { return (float) ((t - viewStart) / shownLen() * width); }
    double tOf (float x, int width) const { return viewStart + x / juce::jmax (1, width) * shownLen(); }
    int waveWidth() const;
    void seekTo (double t);
    bool anySolo() const;
    void viewChanged();
    double snap (double t, bool free, int ignoreLane = -1, int ignoreClip = -1) const;

    Engine& engine;
    const LocalSong* song = nullptr;

    // выбор
    int selLane = -1;
    std::vector<std::pair<int, int>> picks;      // (дорожка, кусок)
    bool picked (int lane, int clip) const;

    // перетаскивание (рисуют дорожки)
    struct Drag
    {
        enum Kind { none, move, trimStart, trimEnd, region, reorder, resize } kind = none;
        int lane = -1, clip = -1, target = -1;
        double downT = 0, dt = 0, edge = 0;
        int downY = 0, startHeight = 0;
        bool moved = false;
    } drag;

    // дорожки зовут доску
    void laneDown (int lane, const juce::MouseEvent& e);
    void laneDrag (int lane, const juce::MouseEvent& e);
    void laneUp (int lane, const juce::MouseEvent& e);
    void laneMenu (int lane, int clip, double t);
    void gripDown (int lane, const juce::MouseEvent& e);
    void gripDrag (const juce::MouseEvent& e);
    void gripUp (const juce::MouseEvent& e);
    void resizeDown (int lane, const juce::MouseEvent& e);
    void resizeDrag (const juce::MouseEvent& e);
    void resizeUp();
    int clipAt (int lane, double t) const;
    juce::AudioThumbnail* thumbFor (const juce::File& f);

private:
    class Ruler;
    class LaneRow;
    class Overlay;
    class Thumbs;
    class FxPanel;
    class Inspector;

    std::unique_ptr<Thumbs> thumbs;
    std::unique_ptr<Ruler> ruler;
    std::unique_ptr<Overlay> overlay;
    std::vector<std::unique_ptr<LaneRow>> rows;
    juce::Viewport view;
    juce::Component holder;
    std::unique_ptr<Inspector> inspector;
    juce::Viewport inspectorView;
    juce::TextButton addBtn, zoomIn, zoomOut, zoomFit, propsBtn;
    ui::ToolButton splitBtn, copyBtn, cutBtn, pasteBtn, delBtn, clearBtn, undoBtn, redoBtn;
    juce::ScrollBar hScroll { false };

    double regionA = 0, regionB = 0;
    std::vector<std::vector<Lane>> undos, redos;

    struct ClipItem
    {
        int laneRel = 0;
        ClipSpec spec;
        double rel = 0;
    };
    std::vector<ClipItem> clipboard;

    void scrollBarMoved (juce::ScrollBar*, double start) override;
    void layoutLanes();
    int laneAtY (int boardY) const;              // под какой дорожкой точка доски
    void commit (const juce::String& done);
};
