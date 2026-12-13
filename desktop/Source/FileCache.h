#pragma once
#include <map>
#include <memory>
#include <mutex>
#include <juce_core/juce_core.h>

// Песни концерта -- в памяти. Файлы всех дорожек сет-листа читаются в
// оперативную память фоном, и смена песни на сцене -- это доли секунды:
// диск уже не нужен. Сколько памяти можно занять -- задано (по умолчанию
// почти половина оперативной); что не влезло -- играет с диска, как раньше.
class FileCache : private juce::Thread
{
public:
    using Block = std::shared_ptr<const juce::MemoryBlock>;

    FileCache() : juce::Thread ("naslux cache")
    {
        auto mb = (juce::int64) juce::SystemStats::getMemorySizeInMegabytes();
        budget = juce::jmax ((juce::int64) 512, mb * 45 / 100) * 1024 * 1024;
    }
    ~FileCache() override { stopThread (4000); }

    static FileCache& shared()
    {
        static FileCache cache;
        return cache;
    }

    // Что держать в памяти: файлы по порядку (первые важнее). Остальное
    // выгружается, недостающее читается фоном.
    void want (const juce::Array<juce::File>& files)
    {
        {
            std::lock_guard<std::mutex> lock (mutex);
            wanted.clear();
            for (auto& f : files)
                if (f.existsAsFile() && ! wanted.contains (f.getFullPathName()))
                    wanted.add (f.getFullPathName());
            for (auto it = blocks.begin(); it != blocks.end();)
                if (! wanted.contains (it->first))
                {
                    used -= (juce::int64) it->second->getSize();
                    it = blocks.erase (it);
                }
                else
                    ++it;
        }
        if (! isThreadRunning())
            startThread (juce::Thread::Priority::low);
        notify();
    }

    Block get (const juce::File& f) const
    {
        std::lock_guard<std::mutex> lock (mutex);
        auto it = blocks.find (f.getFullPathName());
        return it != blocks.end() ? it->second : Block();
    }

    // Выход из программы: поток -- остановить, память -- отдать
    void shutdown()
    {
        stopThread (4000);
        std::lock_guard<std::mutex> lock (mutex);
        blocks.clear();
        wanted.clear();
        used = 0;
    }

    bool has (const juce::File& f) const { return get (f) != nullptr; }

    // Сколько файлов из списка уже в памяти: 0..1
    float readiness (const juce::Array<juce::File>& files) const
    {
        int total = 0, ready = 0;
        std::lock_guard<std::mutex> lock (mutex);
        for (auto& f : files)
            if (f.existsAsFile())
            {
                ++total;
                ready += blocks.count (f.getFullPathName()) ? 1 : 0;
            }
        return total == 0 ? 1.0f : (float) ready / (float) total;
    }

    juce::int64 bytesUsed() const { std::lock_guard<std::mutex> lock (mutex); return used; }
    juce::int64 bytesBudget() const { return budget; }
    void setBudget (juce::int64 b) { budget = b; }
    bool overBudget() const { std::lock_guard<std::mutex> lock (mutex); return full; }

    // Для проверок: дождаться, пока всё нужное прочитано (или не влезло)
    bool waitIdle (int ms)
    {
        auto until = juce::Time::getMillisecondCounter() + (juce::uint32) ms;
        while (juce::Time::getMillisecondCounter() < until)
        {
            if (nextToLoad().isEmpty())
                return true;
            juce::Thread::sleep (10);
        }
        return false;
    }

private:
    mutable std::mutex mutex;
    std::map<juce::String, Block> blocks;
    juce::StringArray wanted;
    juce::int64 used = 0, budget = 0;
    bool full = false;

    juce::String nextToLoad()
    {
        std::lock_guard<std::mutex> lock (mutex);
        full = false;
        for (auto& path : wanted)
            if (! blocks.count (path))
            {
                auto size = juce::File (path).getSize();
                if (used + size > budget)
                {
                    full = true;
                    continue;                    // не влезает -- играет с диска
                }
                return path;
            }
        return {};
    }

    void run() override
    {
        while (! threadShouldExit())
        {
            auto path = nextToLoad();
            if (path.isEmpty())
            {
                wait (-1);
                continue;
            }
            auto block = std::make_shared<juce::MemoryBlock>();
            if (! juce::File (path).loadFileAsData (*block))
                block->reset();
            std::lock_guard<std::mutex> lock (mutex);
            if (wanted.contains (path) && ! blocks.count (path))
            {
                used += (juce::int64) block->getSize();
                blocks[path] = block;
            }
        }
    }
};
