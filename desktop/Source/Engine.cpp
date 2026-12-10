#include "Engine.h"

Engine::Engine()
{
    formats.registerBasicFormats();
    readAhead.startThread (juce::Thread::Priority::high);
    devices.addAudioCallback (this);
}

Engine::~Engine()
{
    devices.removeAudioCallback (this);
    unload();
    readAhead.stopThread (2000);
}

int Engine::outputCount() const
{
    auto* device = devices.getCurrentAudioDevice();
    return device != nullptr ? juce::jmax (1, device->getActiveOutputChannels().getHighestBit() + 1) : 2;
}

juce::StringArray Engine::outputNames() const
{
    auto* device = devices.getCurrentAudioDevice();
    return device != nullptr ? device->getOutputChannelNames() : juce::StringArray { "1", "2" };
}

juce::StringArray Engine::soundNames()
{
    return { juce::String::fromUTF8 ("Щелчок"), juce::String::fromUTF8 ("Высокий"),
             juce::String::fromUTF8 ("Низкий"), juce::String::fromUTF8 ("Короткий") };
}

std::unique_ptr<Engine::Track> Engine::open (const Lane& lane, juce::String& error)
{
    auto* reader = formats.createReaderFor (lane.file);
    if (reader == nullptr)
    {
        error = juce::String::fromUTF8 ("Не открылся файл ") + lane.file.getFileName();
        return {};
    }
    auto track = std::make_unique<Track>();
    track->name = lane.label;
    track->file = lane.file;
    track->sourceRate = reader->sampleRate > 0 ? reader->sampleRate : 44100.0;
    track->lengthSamples = reader->lengthInSamples;
    track->gain = lane.gain;
    track->pan = lane.pan;
    track->mute = lane.mute;
    track->solo = lane.solo;
    track->setRoute (lane.out);
    track->reader = std::make_unique<juce::AudioFormatReaderSource> (reader, true);
    // запас вперёд -- 2 с: в памяти мало, а диск успевает
    track->buffer = std::make_unique<juce::BufferingAudioSource> (track->reader.get(), readAhead, false,
                                                                  (int) (track->sourceRate * 2), 2, true);
    track->feeder = std::make_unique<Feeder>();
    track->feeder->disk = track->buffer.get();
    track->resampler = std::make_unique<juce::ResamplingAudioSource> (track->feeder.get(), false, 2);
    track->resampler->setResamplingRatio (track->sourceRate / rate);
    track->resampler->prepareToPlay (blockMax, rate);
    return track;
}

static int barLength (const std::vector<double>& beats, const std::vector<double>& downbeats)
{
    // долей в такте -- чаще всего встречающееся число долей между сильными
    std::map<int, int> votes;
    for (size_t i = 1; i < downbeats.size(); ++i)
    {
        auto a = std::lower_bound (beats.begin(), beats.end(), downbeats[i - 1] - 0.01);
        auto b = std::lower_bound (beats.begin(), beats.end(), downbeats[i] - 0.01);
        auto n = (int) (b - a);
        if (n >= 2 && n <= 12)
            ++votes[n];
    }
    int best = 4, count = 0;
    for (auto& [n, c] : votes)
        if (c > count)
        {
            best = n;
            count = c;
        }
    return best;
}

bool Engine::load (const std::vector<Lane>& lanes, const std::vector<double>& b, const std::vector<double>& d,
                   juce::String& error)
{
    std::vector<std::unique_ptr<Track>> fresh;
    double longest = 0;
    for (auto& lane : lanes)
        if (auto t = open (lane, error))
        {
            longest = juce::jmax (longest, t->seconds());
            fresh.push_back (std::move (t));
        }
    std::vector<std::unique_ptr<Track>> old;
    {
        const juce::ScopedLock sl (lock);
        old.swap (list);
        list = std::move (fresh);
        beats = b;
        downbeats = d;
        perBar = barLength (beats, downbeats);
        total = longest;
        playing = false;
        countPos = -1;
        loopOn = false;
        loopFrom = 0;
        loopTo = 0;
        headsAt = -1;
        click.left = 0;
        seekLocked (0);
    }
    old.clear();
    return ! list.empty();
}

void Engine::setBeats (const std::vector<double>& b, const std::vector<double>& d)
{
    const juce::ScopedLock sl (lock);
    beats = b;
    downbeats = d;
    perBar = barLength (beats, downbeats);
    findNextBeat (playPos);
}

bool Engine::addTrack (const Lane& lane, juce::String& error)
{
    auto t = open (lane, error);
    if (t == nullptr)
        return false;
    auto at = position();
    if (headsAt >= 0)
        loadHead (*t, headsAt, t->feeder->head, t->feeder->headStart, t->feeder->headLen);
    t->feeder->setNextReadPosition ((juce::int64) (at * t->sourceRate));
    t->ended = at >= t->seconds();
    {
        juce::AudioBuffer<float> probe (2, 2048);
        juce::AudioSourceChannelInfo info (&probe, 0, 2048);
        t->buffer->waitForNextAudioBlockReady (info, 500);
    }
    const juce::ScopedLock sl (lock);
    total = juce::jmax (total, t->seconds());
    list.push_back (std::move (t));
    return true;
}

void Engine::removeTrack (int index)
{
    std::unique_ptr<Track> gone;
    {
        const juce::ScopedLock sl (lock);
        if (! juce::isPositiveAndBelow (index, (int) list.size()))
            return;
        gone = std::move (list[(size_t) index]);
        list.erase (list.begin() + index);
        total = 0;
        for (auto& t : list)
            total = juce::jmax (total, t->seconds());
        if (list.empty())
            playing = false;
    }
}

std::vector<Lane> Engine::lanes() const
{
    std::vector<Lane> out;
    for (auto& t : list)
    {
        Lane l;
        l.label = t->name;
        l.file = t->file;
        l.gain = t->gain;
        l.pan = t->pan;
        l.mute = t->mute;
        l.solo = t->solo;
        l.out = t->route();
        out.push_back (l);
    }
    return out;
}

void Engine::unload()
{
    std::vector<std::unique_ptr<Track>> old;
    {
        const juce::ScopedLock sl (lock);
        old.swap (list);
        playing = false;
        countPos = -1;
        total = 0;
        playPos = 0;
    }
    old.clear();
}

void Engine::waitReady()
{
    // старт и перемотка: ждём, пока у каждой дорожки начало прочитано с
    // диска (до полсекунды) -- иначе первые доли одна из них промолчит
    std::vector<juce::BufferingAudioSource*> buffers;
    {
        const juce::ScopedLock sl (lock);
        for (auto& t : list)
            if (! t->ended)
                buffers.push_back (t->buffer.get());
    }
    juce::AudioBuffer<float> probe (2, 2048);
    for (auto* b : buffers)
    {
        juce::AudioSourceChannelInfo info (&probe, 0, 2048);
        b->waitForNextAudioBlockReady (info, 500);
    }
}

void Engine::seekLocked (double seconds, bool flush)
{
    playPos = seconds;
    for (auto& t : list)
    {
        t->ended = seconds >= t->seconds();
        t->feeder->setNextReadPosition ((juce::int64) (seconds * t->sourceRate));
        if (flush)
            t->resampler->flushBuffers();
    }
    findNextBeat (seconds);
}

void Engine::play()
{
    {
        const juce::ScopedLock sl (lock);
        if (list.empty())
            return;
        if (playPos >= total - 0.05)
            seekLocked (loopOn && loopTo > loopFrom ? loopFrom.load() : 0.0);
    }
    waitReady();
    const juce::ScopedLock sl (lock);
    findNextBeat (playPos);
    countPos = -1;
    auto bars = countBars.load();
    if (bars > 0 && beats.size() > 4)
    {
        // отсчёт: такт(ы) щелчков в темпе песни у этого места, музыка -- после
        auto at = std::lower_bound (beats.begin(), beats.end(), playPos.load()) - beats.begin();
        auto lo = (size_t) juce::jlimit<long> (0, (long) beats.size() - 5, (long) at - 2);
        auto step = (beats[lo + 4] - beats[lo]) / 4.0;
        countStep = (juce::int64) (rate * step);
        countClicks = bars * perBar;
        countPos = 0;
    }
    playing = true;
}

void Engine::pause()
{
    const juce::ScopedLock sl (lock);
    playing = false;
    countPos = -1;
}

void Engine::setPosition (double seconds)
{
    {
        const juce::ScopedLock sl (lock);
        seekLocked (juce::jlimit (0.0, juce::jmax (0.0, total), seconds));
    }
    waitReady();
}

void Engine::setLoop (double from, double to)
{
    auto a = juce::jmin (from, to), b = juce::jmax (from, to);
    if (std::abs (a - headsAt) > 1e-6)
    {
        // начало петли -- в память (1,5 с на дорожку): прыжок назад без провала
        std::vector<Track*> tracks;
        {
            const juce::ScopedLock sl (lock);
            for (auto& t : list)
                tracks.push_back (t.get());
        }
        std::vector<std::tuple<juce::AudioBuffer<float>, juce::int64, juce::int64>> heads (tracks.size());
        for (size_t i = 0; i < tracks.size(); ++i)
            loadHead (*tracks[i], a, std::get<0> (heads[i]), std::get<1> (heads[i]), std::get<2> (heads[i]));
        const juce::ScopedLock sl (lock);
        for (size_t i = 0; i < tracks.size() && i < list.size(); ++i)
            if (list[i].get() == tracks[i])
            {
                auto& f = *list[i]->feeder;
                if (f.useHead)
                    f.setNextReadPosition (f.pos);       // играет из старой головы -- вернуться на диск
                f.head = std::move (std::get<0> (heads[i]));
                f.headStart = std::get<1> (heads[i]);
                f.headLen = std::get<2> (heads[i]);
                f.useHead = false;
            }
    }
    headsAt = a;
    loopFrom = a;
    loopTo = b;
}

void Engine::loadHead (Track& t, double from, juce::AudioBuffer<float>& out, juce::int64& start, juce::int64& len)
{
    start = (juce::int64) (from * t.sourceRate);
    len = juce::jmax ((juce::int64) 0, juce::jmin ((juce::int64) (t.sourceRate * 1.5), t.lengthSamples - start));
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (t.file));
    if (reader == nullptr || len <= 0)
    {
        len = 0;
        return;
    }
    out.setSize (2, (int) len);
    reader->read (&out, 0, (int) len, start, true, true);
    if (reader->numChannels == 1)
        out.copyFrom (1, 0, out, 0, 0, (int) len);
}

void Engine::Feeder::setNextReadPosition (juce::int64 p)
{
    pos = p;
    useHead = headLen > 0 && p >= headStart && p < headStart + headLen;
    disk->setNextReadPosition (useHead ? headStart + headLen : p);
}

void Engine::Feeder::getNextAudioBlock (const juce::AudioSourceChannelInfo& info)
{
    int done = 0;
    while (done < info.numSamples)
    {
        auto want = info.numSamples - done;
        if (useHead && pos >= headStart && pos < headStart + headLen)
        {
            auto n = (int) juce::jmin ((juce::int64) want, headStart + headLen - pos);
            for (int c = 0; c < juce::jmin (2, info.buffer->getNumChannels()); ++c)
                info.buffer->copyFrom (c, info.startSample + done, head, c, (int) (pos - headStart), n);
            pos += n;
            done += n;
            continue;
        }
        // дальше -- с диска; он уже стоит на конце головы и успел прочитать
        useHead = false;
        if (disk->getNextReadPosition() != pos)
            disk->setNextReadPosition (pos);
        juce::AudioSourceChannelInfo rest (info.buffer, info.startSample + done, want);
        disk->getNextAudioBlock (rest);
        pos += want;
        done += want;
    }
}

void Engine::testRoute (Route r)
{
    testRouteId = r.toId();
    testWait = 0;
    testLeft = 3;
}

void Engine::findNextBeat (double at)
{
    nextBeat = (size_t) (std::lower_bound (beats.begin(), beats.end(), at - 0.0005) - beats.begin());
}

void Engine::startClick (Click& c, bool accent, Route r, float gain)
{
    // звуки: щелчок, высокий, низкий, короткий
    static const double hi[] = { 1950, 2600, 1000, 1700 }, lo[] = { 1250, 1900, 700, 1150 };
    static const double len[] = { 0.045, 0.035, 0.06, 0.018 };
    auto s = juce::jlimit (0, 3, metroSound.load());
    c.length = (int) (rate * len[s]);
    c.left = c.length;
    c.phase = 0;
    c.step = juce::MathConstants<double>::twoPi * ((accent && metroAccent) ? hi[s] : lo[s]) / rate;
    c.amp = ((accent && metroAccent) ? 1.0f : 0.75f) * gain;
    c.route = r;
}

void Engine::renderClick (Click& c, float* const* out, int numOut, int offset, int count)
{
    auto left = c.route.first, right = c.route.stereo ? left + 1 : -1;
    for (int i = 0; i < count && c.left > 0; ++i, --c.left)
    {
        auto k = (float) c.left / (float) c.length;
        auto s = (float) std::sin (c.phase) * c.amp * k * k;
        c.phase += c.step;
        if (left < numOut && out[left] != nullptr)
            out[left][offset + i] += s;
        if (right >= 0 && right < numOut && out[right] != nullptr)
            out[right][offset + i] += s;
    }
}

void Engine::placeClicks (float* const* out, int numOut, double from, int numSamples)
{
    // щелчок, начатый в прошлом блоке, -- дозвучать
    if (click.left > 0)
        renderClick (click, out, numOut, 0, numSamples);
    auto to = from + numSamples / rate;
    while (nextBeat < beats.size() && beats[nextBeat] < to)
    {
        auto b = beats[nextBeat++];
        if (b < from - 0.001)
            continue;
        auto pos = juce::jlimit (0, numSamples - 1, (int) ((b - from) * rate));
        auto accent = std::any_of (downbeats.begin(), downbeats.end(), [b] (double d) { return std::abs (d - b) < 0.002; });
        if (metroOn)
        {
            startClick (click, accent, metroRoute(), metroGain);
            renderClick (click, out, numOut, pos, numSamples - pos);
        }
    }
}

void Engine::writeTrack (float* const* out, int numOut, const Track& t, const juce::AudioBuffer<float>& src, int n, float g)
{
    auto pan = t.pan.load();
    auto gl = g * juce::jmin (1.0f, 1.0f - pan), gr = g * juce::jmin (1.0f, 1.0f + pan);
    auto first = t.outFirst.load();
    auto l = src.getReadPointer (0), r = src.getReadPointer (juce::jmin (1, src.getNumChannels() - 1));
    if (t.outStereo && first + 1 < numOut)
    {
        if (out[first] != nullptr)
            juce::FloatVectorOperations::addWithMultiply (out[first], l, gl, n);
        if (out[first + 1] != nullptr)
            juce::FloatVectorOperations::addWithMultiply (out[first + 1], r, gr, n);
    }
    else if (first < numOut && out[first] != nullptr)
    {
        // одиночный выход -- моно
        juce::FloatVectorOperations::addWithMultiply (out[first], l, 0.5f * gl, n);
        juce::FloatVectorOperations::addWithMultiply (out[first], r, 0.5f * gr, n);
    }
}

void Engine::audioDeviceIOCallbackWithContext (const float* const*, int, float* const* out, int numOut,
                                               int numSamples, const juce::AudioIODeviceCallbackContext&)
{
    for (int c = 0; c < numOut; ++c)
        if (out[c] != nullptr)
            juce::FloatVectorOperations::clear (out[c], numSamples);
    numOut = juce::jmin (numOut, 64);

    const juce::ScopedLock sl (lock);

    // проверка выхода: три щелчка через треть секунды
    if (tester.left > 0)
        renderClick (tester, out, numOut, 0, numSamples);
    if (testLeft > 0)
    {
        testWait -= numSamples;
        if (testWait <= 0)
        {
            startClick (tester, testLeft == 3, Route::fromId (testRouteId), 0.8f);
            renderClick (tester, out, numOut, 0, numSamples);
            testWait = (juce::int64) (rate / 3);
            --testLeft;
        }
    }

    if (list.empty() || numSamples > scratch.getNumSamples() || ! playing)
        return;

    int offset = 0;
    if (countPos >= 0)
    {
        // отсчёт: щелчки без музыки; кончился -- музыка с того же сэмпла
        if (click.left > 0)
            renderClick (click, out, numOut, 0, numSamples);
        auto cp = countPos.load();
        for (int k = 0; k < countClicks; ++k)
        {
            auto at = k * countStep - cp;
            if (at >= 0 && at < numSamples)
            {
                startClick (click, k % perBar == 0, metroRoute(), juce::jmax (0.5f, metroGain.load()));
                renderClick (click, out, numOut, (int) at, numSamples - (int) at);
            }
        }
        auto end = countClicks * countStep - cp;
        countPos = cp + numSamples;
        if (end >= numSamples)
            return;
        offset = (int) juce::jmax ((juce::int64) 0, end);
        countPos = -1;
    }
    bool anySolo = std::any_of (list.begin(), list.end(), [] (auto& t) { return t->solo.load(); });
    auto m = master.load();
    // петля внутри блока: до конца петли -- один кусок, с начала петли -- следующий
    while (offset < numSamples && playing)
    {
        auto n = numSamples - offset;
        auto from = playPos.load();
        auto lf = loopFrom.load(), lt = loopTo.load();
        auto looping = loopOn && lt - lf > 0.05;
        if (looping && from >= lt - 0.5 / rate)
        {
            seekLocked (lf, false);                      // без сброса -- стык без щелчка
            from = lf;
        }
        if (looping && from + n / rate > lt)
            n = juce::jlimit (1, n, (int) std::ceil ((lt - from) * rate));

        float* shifted[64] = {};
        for (int c = 0; c < numOut; ++c)
            shifted[c] = out[c] != nullptr ? out[c] + offset : nullptr;

        for (auto& t : list)
        {
            if (t->ended || t->feeder->getNextReadPosition() >= t->lengthSamples)
            {
                t->ended = true;                         // эта дорожка кончилась раньше других
                t->levelL = t->levelL * 0.8f;
                t->levelR = t->levelR * 0.8f;
                continue;
            }
            juce::AudioSourceChannelInfo info (&scratch, 0, n);
            t->resampler->getNextAudioBlock (info);
            auto audible = ! t->mute && (! anySolo || t->solo);
            auto g = audible ? t->gain.load() * m : 0.0f;
            t->levelL = juce::jmax (scratch.getMagnitude (0, 0, n) * g, t->levelL.load() * 0.85f);
            t->levelR = juce::jmax (scratch.getMagnitude (1, 0, n) * g, t->levelR.load() * 0.85f);
            if (g > 0.0f)
                writeTrack (shifted, numOut, *t, scratch, n, g);
        }
        placeClicks (shifted, numOut, from, n);
        playPos = from + n / rate;
        offset += n;

        if (playPos >= total && ! looping)
        {
            playing = false;                            // песня кончилась -- в начало
            seekLocked (0);
        }
    }
}

void Engine::prepare (double sampleRate, int maxBlock)
{
    const juce::ScopedLock sl (lock);
    rate = sampleRate;
    blockMax = juce::jmax (512, maxBlock * 2);
    scratch.setSize (2, blockMax);
    for (auto& t : list)
    {
        t->resampler->setResamplingRatio (t->sourceRate / rate);
        t->resampler->prepareToPlay (blockMax, rate);
    }
    seekLocked (playPos);
}

void Engine::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    prepare (device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples());
}

void Engine::audioDeviceStopped()
{
    const juce::ScopedLock sl (lock);
    playing = false;
}
