#pragma once
#include <algorithm>
#include <map>
#include <tuple>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include "Store.h"
#include "FileCache.h"

// Звук: дорожка -- это куски файлов на ленте. Каждый кусок читается с диска
// с запасом вперёд (в памяти -- секунды, а не песня: на слабом ноутбуке это
// главное) и заранее стоит на своём начале, поэтому стыки звучат без
// провала. Дорожка -- через свою обработку на свой выход карты. Метроном --
// по долям песни, на свой выход (ушные мониторы). Всё в одном потоке звука.
class Engine : public juce::AudioIODeviceCallback
{
public:
    Engine();
    ~Engine() override;

    juce::AudioDeviceManager devices;
    juce::AudioFormatManager formats;

    // Источник куска: диск с запасом вперёд, а начало петли -- в памяти,
    // чтобы прыжок в начало петли звучал без провала
    struct Feeder : public juce::PositionableAudioSource
    {
        juce::BufferingAudioSource* disk = nullptr;
        juce::AudioBuffer<float> head;
        juce::int64 headStart = 0, headLen = 0, pos = 0;
        bool useHead = false;
        void prepareToPlay (int block, double r) override { disk->prepareToPlay (block, r); }
        void releaseResources() override { disk->releaseResources(); }
        void getNextAudioBlock (const juce::AudioSourceChannelInfo& info) override;
        void setNextReadPosition (juce::int64 p) override;
        juce::int64 getNextReadPosition() const override { return pos; }
        juce::int64 getTotalLength() const override { return disk->getTotalLength(); }
        bool isLooping() const override { return false; }
    };

    struct Clip
    {
        ClipSpec spec;
        double sourceRate = 44100;
        juce::int64 length = 0;                  // сэмплов в файле
        FileCache::Block memory;                 // файл в памяти (концерт) или пусто -- с диска
        std::unique_ptr<juce::AudioFormatReaderSource> reader;
        std::unique_ptr<juce::BufferingAudioSource> disk;
        std::unique_ptr<Feeder> feeder;
        std::unique_ptr<juce::ResamplingAudioSource> resampler;
        juce::int64 nextDev = -1;                // какой сэмпл ленты кусок отдаст следующим; -1 -- отыграл
    };

    // Обработка дорожки (поток звука): фильтры, компрессор, реверберация
    struct FxDsp
    {
        juce::IIRFilter filters[8][2];
        int count = 0;
        bool compOn = false, revOn = false;
        float threshold = 0, ratio = 1, makeup = 1, env = 0, attack = 0, release = 0;
        juce::Reverb reverb;
        void configure (const FxSpec& spec, double rate);
        void process (juce::AudioBuffer<float>& b, int n);
    };

    struct Track
    {
        juce::int64 uid = 0;
        std::vector<std::unique_ptr<Clip>> clips;
        std::atomic<float> gain { 1.0f }, pan { 0.0f };
        std::atomic<bool> mute { false }, solo { false };
        std::atomic<int> outFirst { 0 };         // первый канал выхода (с нуля)
        std::atomic<bool> outStereo { true };
        std::atomic<float> levelL { 0.0f }, levelR { 0.0f };   // для индикатора
        juce::SpinLock fxLock;
        FxSpec fxSpec;
        std::atomic<int> fxVersion { 0 };
        int fxApplied = -1;
        FxDsp fx;
        double end() const;
        Route route() const { return { outFirst.load(), outStereo.load() }; }
        void setRoute (Route r) { outFirst = r.first; outStereo = r.stereo; }
    };

    // С потока интерфейса. Дорожки, которые не открылись, -- в error.
    bool load (const std::vector<Lane>& lanes, const std::vector<double>& beats,
               const std::vector<double>& downbeats, juce::String& error);
    // Дорожки после правки (куски, порядок, добавили, убрали): звук узнаёт
    // дорожки по uid и не перечитывает то, что не менялось
    void update (std::vector<Lane> lanes, juce::String& error);
    // Громкость, панорама, M/S, выход, обработка -- без перестройки
    void setParams (int index, const Lane& lane);
    bool addTrack (const Lane& lane, juce::String& error);
    void removeTrack (int index);
    void unload();
    void setBeats (const std::vector<double>& beats, const std::vector<double>& downbeats);
    const std::vector<std::unique_ptr<Track>>& tracks() const { return list; }
    const std::vector<Lane>& lanes() const { return model; }
    double fileSeconds (const juce::File& f);

    void play();
    void pause();
    bool isPlaying() const { return playing.load(); }
    bool isCounting() const { return countPos.load() >= 0; }
    void setPosition (double seconds);
    double position() const { return playPos.load(); }
    double length() const { return total; }

    std::atomic<bool> loopOn { false };
    void setLoop (double from, double to);
    double loopStart() const { return loopFrom.load(); }
    double loopEnd() const { return loopTo.load(); }
    bool hasBeats() const { return ! beats.empty(); }
    int beatsPerBar() const { return perBar; }

    std::atomic<float> master { 1.0f };          // общая громкость музыки (метроном -- отдельно)
    std::atomic<bool> metroOn { false }, metroAccent { true };
    std::atomic<float> metroGain { 0.8f };
    std::atomic<int> metroFirst { 0 }, metroSound { 0 }, countBars { 0 };
    std::atomic<bool> metroStereo { true };
    Route metroRoute() const { return { metroFirst.load(), metroStereo.load() }; }
    void setMetroRoute (Route r) { metroFirst = r.first; metroStereo = r.stereo; }
    static juce::StringArray soundNames();

    // Три щелчка на выход -- найти, где какой выход карты
    void testRoute (Route r);

    void prepare (double sampleRate, int maxBlock);
    void waitReady();                            // ближние куски прочитаны с диска
    int outputCount() const;                     // сколько выходов у карты сейчас включено
    juce::StringArray outputNames() const;       // как их называет карта

    // AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int numSamples, const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

private:
    juce::TimeSliceThread readAhead { "naslux read-ahead" };
    juce::CriticalSection lock;
    std::vector<std::unique_ptr<Track>> list;
    std::vector<Lane> model;
    std::map<juce::String, double> lengths;      // длина файлов, секунды
    std::vector<double> beats, downbeats;
    int perBar = 4;
    std::atomic<bool> playing { false };
    std::atomic<double> playPos { 0 };
    double total = 0, rate = 44100;
    int blockMax = 512;
    juce::AudioBuffer<float> scratch, clipBuf;
    std::atomic<double> loopFrom { 0 }, loopTo { 0 };
    double headsAt = -1;                         // где начало петли в памяти

    struct Click
    {
        int left = 0, length = 0;
        double phase = 0, step = 0;
        float amp = 0;
        Route route;
    };
    Click click, tester;
    std::atomic<int> testLeft { 0 };
    juce::int64 testWait = 0;
    std::atomic<int> testRouteId { 1 };

    size_t nextBeat = 0;
    std::atomic<juce::int64> countPos { -1 };    // отсчёт: прошло сэмплов; -1 -- нет отсчёта
    juce::int64 countStep = 0;
    int countClicks = 0;

    std::unique_ptr<Clip> openClip (const juce::File& file, juce::String& error);
    juce::AudioFormatReader* openReader (const juce::File& f, FileCache::Block& keep);
    void loadHead (Clip& c, double from, double to);
    void positionClip (Clip& c, double seconds, bool flush);
    void applyParams (Track& t, const Lane& lane);
    void fillClips (std::vector<Lane>& lanes);
    void recomputeTotal();
    void findNextBeat (double at);
    void startClick (Click& c, bool accent, Route r, float gain);
    void renderClick (Click& c, float* const* out, int numOut, int offset, int count);
    void placeClicks (float* const* out, int numOut, double from, int numSamples);
    void seekLocked (double seconds, bool flush = true);
    void renderTrack (Track& t, juce::int64 from, int n);
    void writeTrack (float* const* out, int numOut, const Track& t, const juce::AudioBuffer<float>& src, int n, float g);
};
