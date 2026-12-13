#include <juce_gui_extra/juce_gui_extra.h>
#include "MainComponent.h"
#include "FileCache.h"

// Если программа всё же упала -- остаётся записка, где именно: по ней
// чинят, а не гадают. Папка -- рядом с песнями (NASLUX Stage/crash.txt).
static void writeCrashNote (void*)
{
    auto f = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                 .getChildFile ("NASLUX Stage").getChildFile ("crash.txt");
    f.getParentDirectory().createDirectory();
    f.appendText (juce::Time::getCurrentTime().toString (true, true) + "  " JUCE_APPLICATION_VERSION_STRING "\n"
                  + juce::SystemStats::getStackBacktrace() + "\n\n");
}

class NasluxStageApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    // после обновления новая копия стартует, пока старая ещё закрывается
    bool moreThanOneInstanceAllowed() override { return getCommandLineParameters().contains ("--after-update"); }

    void initialise (const juce::String&) override
    {
        juce::SystemStats::setApplicationCrashHandler (writeCrashNote);
        if (getCommandLineParameters().contains ("--after-update"))
        {
            // старая версия держит свой файл, пока не закрылась: ждём (до 15 с),
            // чтобы не делить с ней звуковую карту
            auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
            auto old = exe.getSiblingFile (exe.getFileName() + ".old");
            for (int i = 0; i < 75 && old.existsAsFile() && ! old.deleteFile(); ++i)
                juce::Thread::sleep (200);
        }
        window.reset (new MainWindow (getApplicationName()));
    }
    void shutdown() override
    {
        window = nullptr;
        FileCache::shared().shutdown();
    }
    void systemRequestedQuit() override { quit(); }

    class MainWindow : public juce::DocumentWindow
    {
    public:
        explicit MainWindow (const juce::String& name)
            : DocumentWindow (name, ui::bg, DocumentWindow::allButtons)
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
