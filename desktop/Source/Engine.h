#pragma once
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include "Store.h"

// Звук: дорожки песни читаются с диска с запасом вперёд (в памяти -- секунды,
// а не вся песня: на слабом ноутбуке это главное), каждая -- на свою пару
// выходов звуковой карты. Метроном -- по долям самой песни, на свой выход
// (ушные мониторы). Всё в одном потоке звука -- щелчок идёт с музыкой
// сэмпл в сэмпл.
class Engine : public juce::AudioIODeviceCallback
{
public:
    Engine();
    ~Engine() override;

    juce::AudioDeviceManager devices;

    struct Track
    {
        juce::String name;
        std::unique_ptr<juce::AudioFormatReaderSource> reader;
        std::unique_ptr<juce::BufferingAudioSource> buffer;   // чтение с диска с запасом вперёд
        std::unique_ptr<juce::ResamplingAudioSource> resampler;
        double sourceRate = 44100;
        juce::int64 lengthSamples = 0;
        std::atomic<float> gain { 1.0f };
        std::atomic<bool> mute { false }, solo { false };
        std::atomic<int> outPair { 0 };          // 0 -- выходы 1-2, 1 -- 3-4, ...
        std::atomic<float> level { 0.0f };       // для индикатора
    };

    bool load (const LocalSong& song, juce::String& error);   // с потока интерфейса
    void unload();
    const std::vector<std::unique_ptr<Track>>& tracks() const { return list; }

    void play();
    void stop();
    bool isPlaying() const { return playing.load(); }
    void setPosition (double seconds);
    double position() const;
    double length() const { return total; }

    void setLoop (double from, double to);       // to <= from -- без повтора
    bool hasBeats() const { return ! beats.empty(); }

    std::atomic<bool> metroOn { false };
    std::atomic<float> metroGain { 0.8f };
    std::atomic<int> metroPair { 0 };
    std::atomic<bool> countIn { false };

    void prepare (double sampleRate, int maxBlock);
    void waitReady();                             // начало у всех дорожек прочитано с диска   // карта запустилась (и для проверок без карты)
    int outputPairs() const;                      // сколько пар выходов у карты сейчас
    juce::StringArray pairNames() const;

    // AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int numSamples, const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

private:
    juce::AudioFormatManager formats;
    juce::TimeSliceThread readAhead { "naslux read-ahead" };
    juce::CriticalSection lock;
    std::vector<std::unique_ptr<Track>> list;
    std::vector<double> beats, downbeats;
    std::atomic<bool> playing { false };
    double total = 0, rate = 44100;
    int blockMax = 512;
    juce::AudioBuffer<float> scratch;
    std::atomic<double> loopFrom { 0 }, loopTo { 0 };

    // метроном
    size_t nextBeat = 0;
    int clickLeft = 0, clickLength = 0;
    double clickPhase = 0, clickStep = 0;
    float clickAmp = 0;
    juce::int64 countPos = -1, countStep = 0;     // такт отсчёта: прошло сэмплов, шаг доли; -1 -- нет отсчёта
    void findNextBeat (double at);
    void startClick (bool accent);
    void renderClick (float* const* out, int numOut, int offset, int count);
    void placeClicks (float* const* out, int numOut, double from, int numSamples);
    void seekLocked (double seconds);
    void writePair (float* const* out, int numOut, int pair, const juce::AudioBuffer<float>& src, int n);
};
