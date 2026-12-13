// Звук без звуковой карты: дорожки -- на своих выходах, метроном -- на
// долях и на своём выходе, M глушит, отсчёт -- такт щелчков до музыки.
#include <juce_audio_utils/juce_audio_utils.h>
#include "../Source/Engine.h"
#include "../Source/Updater.h"

static int failures = 0;
static void check (bool ok, const char* what)
{
    std::printf ("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (! ok)
        ++failures;
}

static juce::File writeRamp (const juce::File& dir, const char* name, double seconds)
{
    // значение = секунда файла / 10: по звуку видно, какое место файла играет
    auto f = dir.getChildFile (name);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (f), 44100, 2, 24, {}, 0));
    juce::AudioBuffer<float> b (2, (int) (44100 * seconds));
    for (int i = 0; i < b.getNumSamples(); ++i)
        b.setSample (0, i, (float) (i / 44100.0 / 10.0)), b.setSample (1, i, (float) (i / 44100.0 / 10.0));
    w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
    return f;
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
    std::vector<Lane> lanes (2);
    lanes[0].label = "A";
    lanes[0].file = writeWav (dir, "a.wav", 0.5f, 3.0);
    lanes[1].label = "B";
    lanes[1].file = writeWav (dir, "b.wav", 0.25f, 3.0);
    std::vector<double> beats, downbeats { 0.5, 2.5 };
    for (int k = 1; k <= 5; ++k)
        beats.push_back (0.5 * k);

    {
        Engine e;
        juce::String err;
        check (e.load (lanes, beats, downbeats, err), "песня открылась");
        e.prepare (48000, 480);
        e.tracks()[1]->setRoute ({ 2, true });   // B -> выходы 3-4
        e.setMetroRoute ({ 2, true });           // метроном -> 3-4 (мониторы)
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
        e.load (lanes, beats, downbeats, err);
        e.prepare (48000, 480);
        e.metroOn = true;
        e.countBars = 1;
        e.play();
        Render r (e, 2.6);
        // шаг доли 0.5 с -> отсчёт 2 с, музыка -- после
        check (r.peak (0, 0.5, 0.52) > 0.3f && r.peak (0, 0.2, 0.45) < 0.01f, "отсчёт щёлкает по долям до музыки");
        check (std::abs (r.ch[0][(size_t) (1.8 * 48000)]) < 0.3f, "во время отсчёта музыки нет");
        check (std::abs (r.ch[0][(size_t) (2.3 * 48000)] - 0.75f) < 0.02f, "после отсчёта -- музыка (A+B на 1-2)");
    }
    {
        // моно-выход, панорама, дорожка короче других, добавить и убрать на ходу
        auto shortLanes = lanes;
        shortLanes[1].file = writeWav (dir, "c.wav", 0.25f, 1.0);
        Engine e;
        juce::String err;
        e.load (shortLanes, {}, {}, err);
        e.prepare (48000, 480);
        auto l0 = e.lanes()[0], l1 = e.lanes()[1];
        l0.out = { 3, false };                   // A -> только выход 4
        l1.pan = -1.0f;                          // B -- только левый
        e.setParams (0, l0);
        e.setParams (1, l1);
        e.play();
        Render r (e, 0.5);
        check (std::abs (r.ch[3][10000] - 0.5f) < 0.01f && std::abs (r.ch[2][10000]) < 0.001f, "моно-выход 4");
        check (std::abs (r.ch[0][10000] - 0.25f) < 0.01f && std::abs (r.ch[1][10000]) < 0.001f, "панорама влево");
        Render more (e, 1.0);
        check (std::abs (e.position() - 1.5) < 0.05, "короткая дорожка кончилась -- время идёт дальше");
        Lane extra;
        extra.label = "X";
        extra.file = writeWav (dir, "x.wav", 0.125f, 3.0);
        check (e.addTrack (extra, err), "дорожка добавилась на ходу");
        Render added (e, 0.3);
        check (std::abs (added.ch[0][10000] - 0.125f) < 0.01f, "добавленная играет с того же места");
        e.removeTrack (2);
        Render removed (e, 0.2);
        check (std::abs (removed.ch[0][5000]) < 0.001f && e.tracks().size() == 2, "убранная молчит");
    }
    {
        // петля: стык без провала, по кругу
        Engine e;
        juce::String err;
        e.load (lanes, beats, downbeats, err);
        e.prepare (48000, 480);
        e.setLoop (1.0, 1.5);
        e.loopOn = true;
        e.setPosition (1.0);
        e.play();
        Render r (e, 1.3);
        float lowest = 1.0f;
        size_t where = 0;
        for (size_t i = 480; i < r.ch[0].size(); ++i)
            if (r.ch[0][i] < lowest)
                lowest = r.ch[0][i], where = i;
        std::printf ("     петля: минимум %.3f на %.4f с\n", lowest, where / 48000.0);
        check (lowest > 0.7f, "в петле звук не проваливается");
        check (e.position() >= 1.0 && e.position() < 1.5 && e.isPlaying(), "петля крутится");
    }
    {
        // куски: разрезали, второй кусок сдвинули -- играет нужное место файла
        Lane lane;
        lane.label = "R";
        lane.file = writeRamp (dir, "ramp.wav", 4.0);
        lane.clips = { { lane.file, 0.0, 0.0, 1.0 }, { lane.file, 1.5, 1.0, 2.0 } };
        Engine e;
        juce::String err;
        e.load ({ lane }, {}, {}, err);
        e.prepare (48000, 480);
        check (std::abs (e.length() - 3.5) < 1e-6, "длина -- по концу последнего куска");
        e.play();
        Render r (e, 3.0);
        auto at = [&r] (double t) { return r.ch[0][(size_t) (t * 48000)]; };
        check (std::abs (at (0.5) - 0.05f) < 0.002f, "первый кусок -- с начала файла");
        check (std::abs (at (1.8)) < 1e-4f, "между кусками -- тишина");
        check (std::abs (at (2.7) - 0.12f) < 0.002f, "второй кусок: 2.7 с ленты = 1.2 с файла");
        // правка на ходу: второй кусок -- вплотную к первому
        auto lanes = e.lanes();
        lanes[0].clips[1].offset = 0.0;
        e.update (lanes, err);
        e.setPosition (1.5);
        Render r2 (e, 0.3);
        check (std::abs (r2.ch[0][(size_t) (0.1 * 48000)] - 0.16f) < 0.002f, "сдвинутый кусок играет с нового места");
        check (e.tracks()[0]->clips.size() == 2, "кусок не открывался заново");
        // все куски удалили -- дорожка пустая, а не «весь файл» заново
        auto none = e.lanes();
        none[0].clips.clear();
        e.update (none, err);
        check (e.lanes()[0].clips.empty() && e.tracks()[0]->clips.empty(), "удалённые куски не возвращаются");
    }
    {
        // обработка: «Радио» срезает низ -- постоянный сигнал гаснет
        Lane lane;
        lane.file = writeWav (dir, "dc.wav", 0.5f, 3.0);
        lane.fx.preset = 4;
        Engine e;
        juce::String err;
        e.load ({ lane }, {}, {}, err);
        e.prepare (48000, 480);
        e.play();
        Render r (e, 1.0);
        check (r.peak (0, 0.5, 1.0) < 0.01f, "«Радио» -- низ срезан");
        auto plain = e.lanes()[0];
        plain.fx = {};
        e.setParams (0, plain);
        Render r2 (e, 0.3);
        check (std::abs (r2.ch[0][10000] - 0.5f) < 0.01f, "обработку сняли -- звук как есть");
    }
    {
        // проверка выхода без песни
        Engine e;
        e.prepare (48000, 480);
        e.testRoute ({ 1, false });
        Render r (e, 0.8);
        check (r.peak (1, 0, 0.05) > 0.3f && r.peak (0, 0, 0.8) < 0.001f && r.peak (1, 0.3, 0.4) > 0.3f, "три щелчка на выход 2");
    }
    {
        // песня на диске: свои дорожки, громкость и выходы переживают перезапуск
        LocalSong song;
        song.folder = dir.getChildFile ("song");
        song.folder.createDirectory();
        song.folder.getChildFile ("info.json").replaceWithText ("{\"songId\":\"s\",\"setId\":\"m\",\"title\":\"t\",\"tracks\":[]}");
        song.tracks = lanes;
        check (Store::loadSession (song).size() == 2, "впервые -- дорожки как скачаны");
        auto changed = lanes;
        changed.erase (changed.begin());
        changed[0].gain = 0.5f;
        changed[0].out = { 2, false };
        Store::saveSession (song, changed);
        auto back = Store::loadSession (song);
        check (back.size() == 1 && std::abs (back[0].gain - 0.5f) < 1e-4f && back[0].out.first == 2 && ! back[0].out.stereo,
               "убранная дорожка не вернулась, громкость и выход -- те же");
        changed[0].clips.clear();
        changed[0].cut = true;
        Store::saveSession (song, changed);
        auto empty = Store::loadSession (song);
        check (empty.size() == 1 && empty[0].cut && empty[0].clips.empty(), "пустая дорожка так и сохранилась");
        Store::setTempo (song, 100.0, 0.3, 3);
        check (std::abs (song.beats[1] - song.beats[0] - 0.6) < 1e-6 && std::abs (song.downbeats[1] - song.downbeats[0] - 1.8) < 1e-6
                   && std::any_of (song.downbeats.begin(), song.downbeats.end(), [] (double d) { return std::abs (d - 0.3) < 1e-6; }),
               "свой темп: ровная сетка, такт на 3, сильная доля -- где сказали");
        LocalSong reread;
        check (Store::readSong (song.folder, reread) || reread.bpm > 99.0, "темп записан в песню");
    }
    {
        // песни концерта в памяти: файл прочитан фоном, играет из памяти,
        // даже если с диска его уже убрали; лишнее выгружается
        auto& cache = FileCache::shared();
        auto mem = writeWav (dir, "mem.wav", 0.4f, 2.0);
        auto other = writeWav (dir, "other.wav", 0.1f, 1.0);
        cache.want ({ mem, other });
        check (cache.waitIdle (5000) && cache.has (mem) && cache.has (other), "песни концерта прочитаны в память");
        check (cache.readiness ({ mem, other }) > 0.99f, "готовность -- 100%");
        auto copy = dir.getChildFile ("mem-moved.wav");
        Lane lane;
        lane.label = "M";
        lane.file = mem;
        Engine e;
        juce::String err;
        check (e.load ({ lane }, {}, {}, err), "песня из памяти открылась");
        mem.moveFileTo (copy);                   // диска больше нет -- звук всё равно есть
        e.prepare (48000, 480);
        e.play();
        Render r (e, 1.0);
        check (std::abs (r.ch[0][20000] - 0.4f) < 0.01f, "звук -- из памяти, не с диска");
        copy.moveFileTo (mem);
        cache.want ({ other });
        check (! cache.has (mem) && cache.has (other), "ушедшая из концерта песня выгружена");
        cache.setBudget (10);
        cache.want ({ mem, other });
        cache.waitIdle (2000);
        check (! cache.has (mem) && cache.overBudget(), "не влезло в память -- играет с диска, без сбоя");
        cache.shutdown();
    }
    {
        // обновление программы: сравнение версий и замена файла
        check (updater::newer ("0.10.0", "0.9.3") && updater::newer ("0.5.0", "0.4.0") && ! updater::newer ("0.4.0", "0.4.0")
                   && ! updater::newer ("0.3.9", "0.4.0") && updater::newer ("1.0", "0.9.9"),
               "версии сравниваются числами");
        auto exe = dir.getChildFile ("NASLUX Stage.exe");
        exe.replaceWithText ("old");
        auto fresh = updater::pendingFile (exe);
        fresh.replaceWithText ("new");
        juce::String error;
        check (updater::install (exe, fresh, error) && exe.loadFileAsString() == "new"
                   && updater::oldFile (exe).loadFileAsString() == "old" && ! fresh.exists(),
               "новая версия встаёт на место старой, старая -- в .old");
        check (! updater::install (exe, fresh, error) && exe.loadFileAsString() == "new", "нечего ставить -- программа не тронута");
        updater::cleanup (exe);
        check (! updater::oldFile (exe).exists() && exe.existsAsFile(), "после запуска .old убран");
    }
    dir.deleteRecursively();
    std::printf (failures ? "\nПРОВАЛОВ: %d\n" : "\nВсё в порядке\n", failures);
    return failures ? 1 : 0;
}
