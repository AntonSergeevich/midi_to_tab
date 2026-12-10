#include <juce_gui_extra/juce_gui_extra.h>
#include "MainComponent.h"

class NasluxStageApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override { return false; }

    void initialise (const juce::String&) override { window.reset (new MainWindow (getApplicationName())); }
    void shutdown() override { window = nullptr; }
    void systemRequestedQuit() override { quit(); }

    class MainWindow : public juce::DocumentWindow
    {
    public:
        explicit MainWindow (const juce::String& name)
            : DocumentWindow (name, juce::Colour (0xff131316), DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar (true);
            setContentOwned (new MainComponent(), true);
            setResizable (true, true);
            setResizeLimits (1000, 620, 10000, 10000);
            // ноутбук 1366×768 -- окно по экрану, а не больше него
            if (auto* d = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
            {
                auto area = d->userArea;
                centreWithSize (juce::jmin (getWidth(), area.getWidth() - 20), juce::jmin (getHeight(), area.getHeight() - 40));
            }
            else
                centreWithSize (getWidth(), getHeight());
            setVisible (true);
        }
        void closeButtonPressed() override { JUCEApplication::getInstance()->systemRequestedQuit(); }
    };

private:
    std::unique_ptr<MainWindow> window;
};

START_JUCE_APPLICATION (NasluxStageApplication)
