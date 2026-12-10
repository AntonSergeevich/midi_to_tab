// Звук без звуковой карты: дорожки -- на своих выходах, метроном -- на
// долях и на своём выходе, M глушит, отсчёт -- такт щелчков до музыки.
#include <juce_audio_utils/juce_audio_utils.h>
#include "../Source/Engine.h"

static int failures = 0;
static void check (bool ok, const char* what)
{
    std::printf ("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (! ok)
        ++failures;
}

static juce::File writeWav (const juce::File& dir, const char* name, float value, double seconds)
{
    auto f = dir.getChildFile (name);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (f), 44100, 2, 24, {}, 0));
    juce::AudioBuffer<float> b (2, (int) (44100 * seconds));
    for (int c = 0; c < 2; ++c)
        juce::FloatVectorOperations::fill (b.getWritePointer (c), value, b.getNumSamples());
    w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
    return f;
}

struct Render
{
    std::vector<std::vector<float>> ch;
    Render (Engine& e, double seconds, int channels = 4, int block = 480)
    {
        ch.assign ((size_t) channels, {});
        std::vector<float> data ((size_t) (channels * block));
        std::vector<float*> ptrs;
        for (int c = 0; c < channels; ++c)
            ptrs.push_back (data.data() + c * block);
        juce::AudioIODeviceCallbackContext ctx;
        for (int done = 0; done < (int) (seconds * 48000); done += block)
        {
            e.waitReady();                        // тест быстрее жизни -- даём диску успеть
            e.audioDeviceIOCallbackWithContext (nullptr, 0, ptrs.data(), channels, block, ctx);
            for (int c = 0; c < channels; ++c)
                ch[(size_t) c].insert (ch[(size_t) c].end(), ptrs[(size_t) c], ptrs[(size_t) c] + block);
        }
    }
    float peak (int c, double from, double to, float base = 0) const
    {
        float m = 0;
        for (auto i = (size_t) (from * 48000); i < (size_t) (to * 48000) && i < ch[(size_t) c].size(); ++i)
            m = juce::jmax (m, std::abs (ch[(size_t) c][i] - base));
        return m;
    }
};

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    auto dir = juce::File::createTempFile ("naslux-test");
    dir.createDirectory();
    LocalSong song;
    song.title = "test";
    song.tracks.push_back ({ "A", writeWav (dir, "a.wav", 0.5f, 3.0) });
    song.tracks.push_back ({ "B", writeWav (dir, "b.wav", 0.25f, 3.0) });
    for (int k = 1; k <= 5; ++k)
        song.beats.push_back (0.5 * k);
    song.downbeats = { 0.5, 2.5 };

    {
        Engine e;
        juce::String err;
        check (e.load (song, err), "песня открылась");
        e.prepare (48000, 480);
        e.tracks()[1]->outPair = 1;               // B -> выходы 3-4
        e.metroPair = 1;                          // метроном -> 3-4 (мониторы)
        e.metroOn = true;
        e.metroGain = 1.0f;
        e.play();
        Render r (e, 1.2);
        check (std::abs (r.ch[0][20000] - 0.5f) < 0.01f && std::abs (r.ch[1][20000] - 0.5f) < 0.01f, "A -- на 1-2");
        check (std::abs (r.ch[2][15000] - 0.25f) < 0.01f, "B -- на 3-4");
        check (r.peak (0, 0.05, 1.2, 0.5f) < 0.01f, "на 1-2 щелчков нет");
        check (r.peak (2, 0.5, 0.52, 0.25f) > 0.3f, "щелчок на доле 0.5 с -- на 3-4");
        check (r.peak (2, 0.2, 0.45, 0.25f) < 0.01f, "между долями тихо");
        check (r.peak (2, 1.0, 1.02, 0.25f) > 0.2f, "щелчок на доле 1.0 с");
        e.tracks()[0]->mute = true;
        Render m (e, 0.2);
        check (m.peak (0, 0.05, 0.2) < 0.001f, "M глушит дорожку");
        check (std::abs (e.position() - 1.4) < 0.05, "позиция идёт вместе со звуком");
        e.setPosition (2.9);
        Render end (e, 0.5);
        check (! e.isPlaying(), "песня кончилась -- остановка");
    }
    {
        Engine e;
        juce::String err;
        e.load (song, err);
        e.prepare (48000, 480);
        e.metroOn = true;
        e.countIn = true;
        e.play();
        Render r (e, 2.6);
        // шаг доли 0.5 с -> отсчёт 2 с, музыка -- после
        check (r.peak (0, 0.5, 0.52) > 0.3f && r.peak (0, 0.2, 0.45) < 0.01f, "отсчёт щёлкает по долям до музыки");
        check (std::abs (r.ch[0][(size_t) (1.8 * 48000)]) < 0.3f, "во время отсчёта музыки нет");
        check (std::abs (r.ch[0][(size_t) (2.3 * 48000)] - 0.75f) < 0.02f, "после отсчёта -- музыка (A+B на 1-2)");
    }
    dir.deleteRecursively();
    std::printf (failures ? "\nПРОВАЛОВ: %d\n" : "\nВсё в порядке\n", failures);
    return failures ? 1 : 0;
}
