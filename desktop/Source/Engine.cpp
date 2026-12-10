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

int Engine::outputPairs() const
{
    auto* device = devices.getCurrentAudioDevice();
    auto n = device != nullptr ? device->getActiveOutputChannels().countNumberOfSetBits() : 2;
    return juce::jmax (1, (n + 1) / 2);
}

juce::StringArray Engine::pairNames() const
{
    auto* device = devices.getCurrentAudioDevice();
    auto n = device != nullptr ? device->getActiveOutputChannels().countNumberOfSetBits() : 2;
    juce::StringArray names;
    for (int p = 0; p < juce::jmax (1, (n + 1) / 2); ++p)
        names.add (2 * p + 1 < n ? juce::String (2 * p + 1) + "-" + juce::String (2 * p + 2)
                                 : juce::String (2 * p + 1));
    return names;
}

bool Engine::load (const LocalSong& song, juce::String& error)
{
    std::vector<std::unique_ptr<Track>> fresh;
    double longest = 0;
    for (auto& t : song.tracks)
    {
        auto* reader = formats.createReaderFor (t.file);
        if (reader == nullptr)
        {
            error = juce::String::fromUTF8 ("Не открылся файл ") + t.file.getFileName();
            continue;
        }
        auto track = std::make_unique<Track>();
        track->name = t.label;
        track->sourceRate = reader->sampleRate;
        track->lengthSamples = reader->lengthInSamples;
        longest = juce::jmax (longest, (double) reader->lengthInSamples / reader->sampleRate);
        track->reader = std::make_unique<juce::AudioFormatReaderSource> (reader, true);
        // запас вперёд -- 2 с: в памяти мало, а диск успевает
        track->buffer = std::make_unique<juce::BufferingAudioSource> (track->reader.get(), readAhead, false,
                                                                      (int) (reader->sampleRate * 2), 2, true);
        track->resampler = std::make_unique<juce::ResamplingAudioSource> (track->buffer.get(), false, 2);
        track->resampler->setResamplingRatio (track->sourceRate / rate);
        track->resampler->prepareToPlay (blockMax, rate);
        fresh.push_back (std::move (track));
    }
    if (fresh.empty())
        return false;
    std::vector<std::unique_ptr<Track>> old;
    {
        const juce::ScopedLock sl (lock);
        old.swap (list);
        list = std::move (fresh);
        beats = song.beats;
        downbeats = song.downbeats;
        total = longest;
        playing = false;
        loopFrom = 0;
        loopTo = 0;
        nextBeat = 0;
        clickLeft = 0;
    }
    old.clear();
    return true;
}

void Engine::unload()
{
    std::vector<std::unique_ptr<Track>> old;
    {
        const juce::ScopedLock sl (lock);
        old.swap (list);
        playing = false;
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
            buffers.push_back (t->buffer.get());
    }
    juce::AudioBuffer<float> probe (2, 2048);
    for (auto* b : buffers)
    {
        juce::AudioSourceChannelInfo info (&probe, 0, 2048);
        b->waitForNextAudioBlockReady (info, 500);
    }
}

void Engine::seekLocked (double seconds)
{
    for (auto& t : list)
    {
        t->buffer->setNextReadPosition ((juce::int64) (seconds * t->sourceRate));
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
        if (position() >= total - 0.05)
            seekLocked (0);
    }
    waitReady();
    const juce::ScopedLock sl (lock);
    findNextBeat (position());
    countPos = -1;
    if (countIn && metroOn && beats.size() > 4)
    {
        // такт отсчёта: 4 щелчка в темпе песни, музыка -- после них
        countStep = (juce::int64) (rate * (beats.back() - beats.front()) / (double) (beats.size() - 1));
        countPos = 0;
    }
    playing = true;
}

void Engine::stop()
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

double Engine::position() const
{
    const juce::ScopedLock sl (lock);
    if (list.empty())
        return 0.0;
    auto& t = *list.front();
    return (double) t.buffer->getNextReadPosition() / t.sourceRate;
}

void Engine::setLoop (double from, double to)
{
    loopFrom = from;
    loopTo = to;
}

void Engine::findNextBeat (double at)
{
    nextBeat = (size_t) (std::lower_bound (beats.begin(), beats.end(), at - 0.0005) - beats.begin());
}

void Engine::startClick (bool accent)
{
    clickLength = (int) (rate * 0.045);
    clickLeft = clickLength;
    clickPhase = 0;
    clickStep = juce::MathConstants<double>::twoPi * (accent ? 1950.0 : 1250.0) / rate;
    clickAmp = accent ? 1.0f : 0.75f;
}

void Engine::renderClick (float* const* out, int numOut, int offset, int count)
{
    auto pair = juce::jmin (metroPair.load(), (numOut + 1) / 2 - 1);
    auto left = 2 * juce::jmax (0, pair), right = left + 1;
    auto g = metroGain.load();
    for (int i = 0; i < count && clickLeft > 0; ++i, --clickLeft)
    {
        auto k = (float) clickLeft / (float) clickLength;
        auto s = (float) std::sin (clickPhase) * clickAmp * g * k * k;
        clickPhase += clickStep;
        if (left < numOut && out[left] != nullptr)
            out[left][offset + i] += s;
        if (right < numOut && out[right] != nullptr)
            out[right][offset + i] += s;
    }
}

void Engine::placeClicks (float* const* out, int numOut, double from, int numSamples)
{
    // щелчок, начатый в прошлом блоке, -- дозвучать
    int pos = 0;
    if (clickLeft > 0)
        renderClick (out, numOut, 0, numSamples);
    auto to = from + numSamples / rate;
    while (nextBeat < beats.size() && beats[nextBeat] < to)
    {
        auto b = beats[nextBeat++];
        if (b < from - 0.001)
            continue;
        pos = juce::jlimit (0, numSamples - 1, (int) ((b - from) * rate));
        auto accent = std::binary_search (downbeats.begin(), downbeats.end(), b)
                      || std::any_of (downbeats.begin(), downbeats.end(), [b] (double d) { return std::abs (d - b) < 0.002; });
        if (metroOn)
        {
            startClick (accent);
            renderClick (out, numOut, pos, numSamples - pos);
        }
    }
}

void Engine::writePair (float* const* out, int numOut, int pair, const juce::AudioBuffer<float>& src, int n)
{
    pair = juce::jlimit (0, juce::jmax (0, (numOut + 1) / 2 - 1), pair);
    auto left = 2 * pair, right = left + 1;
    if (right < numOut)
    {
        if (out[left] != nullptr)
            juce::FloatVectorOperations::add (out[left], src.getReadPointer (0), n);
        if (out[right] != nullptr)
            juce::FloatVectorOperations::add (out[right], src.getReadPointer (juce::jmin (1, src.getNumChannels() - 1)), n);
    }
    else if (left < numOut && out[left] != nullptr)
    {
        // одиночный выход -- моно
        juce::FloatVectorOperations::addWithMultiply (out[left], src.getReadPointer (0), 0.5f, n);
        if (src.getNumChannels() > 1)
            juce::FloatVectorOperations::addWithMultiply (out[left], src.getReadPointer (1), 0.5f, n);
    }
}

void Engine::audioDeviceIOCallbackWithContext (const float* const*, int, float* const* out, int numOut,
                                               int numSamples, const juce::AudioIODeviceCallbackContext&)
{
    for (int c = 0; c < numOut; ++c)
        if (out[c] != nullptr)
            juce::FloatVectorOperations::clear (out[c], numSamples);

    const juce::ScopedLock sl (lock);
    if (list.empty() || numSamples > scratch.getNumSamples())
        return;

    int offset = 0;
    if (playing && countPos >= 0)
    {
        // такт отсчёта: щелчки без музыки; кончился -- музыка с того же сэмпла
        if (clickLeft > 0)
            renderClick (out, numOut, 0, numSamples);
        for (int k = 0; k < 4; ++k)
        {
            auto at = k * countStep - countPos;
            if (at >= 0 && at < numSamples)
            {
                startClick (k == 0);
                renderClick (out, numOut, (int) at, numSamples - (int) at);
            }
        }
        auto end = 4 * countStep - countPos;
        countPos += numSamples;
        if (end >= numSamples)
            return;
        offset = (int) juce::jmax ((juce::int64) 0, end);
        countPos = -1;
    }
    auto n = numSamples - offset;
    if (n <= 0)
        return;

    if (! playing)
        return;
    auto from = (double) list.front()->buffer->getNextReadPosition() / list.front()->sourceRate;
    auto lf = loopFrom.load(), lt = loopTo.load();
    if (lt > lf && from >= lt)
    {
        seekLocked (lf);
        from = lf;
    }

    bool anySolo = std::any_of (list.begin(), list.end(), [] (auto& t) { return t->solo.load(); });
    float* shifted[64] = {};
    for (int c = 0; c < juce::jmin (numOut, 64); ++c)
        shifted[c] = out[c] != nullptr ? out[c] + offset : nullptr;

    for (auto& t : list)
    {
        juce::AudioSourceChannelInfo info (&scratch, 0, n);
        if (t->buffer->getNextReadPosition() < t->lengthSamples)
            t->resampler->getNextAudioBlock (info);
        else
            scratch.clear (0, n);                        // эта дорожка кончилась раньше других
        auto audible = ! t->mute && (! anySolo || t->solo);
        auto g = audible ? t->gain.load() : 0.0f;
        auto peak = scratch.getMagnitude (0, n) * g;
        t->level = juce::jmax (peak, t->level.load() * 0.85f);
        if (g > 0.0f)
        {
            scratch.applyGain (0, n, g);
            writePair (shifted, juce::jmin (numOut, 64), t->outPair, scratch, n);
        }
    }
    placeClicks (shifted, juce::jmin (numOut, 64), from, n);

    if (from + n / rate >= total && ! (lt > lf))
    {
        playing = false;                                // песня кончилась -- в начало
        seekLocked (0);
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
