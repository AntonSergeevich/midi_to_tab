#include "Engine.h"
#include <set>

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

// ---------------------------------------------------------------- куски и дорожки

// Файл концерта уже в памяти -- читаем оттуда, иначе с диска
juce::AudioFormatReader* Engine::openReader (const juce::File& f, FileCache::Block& keep)
{
    keep = FileCache::shared().get (f);
    if (keep != nullptr && keep->getSize() > 0)
        if (auto* r = formats.createReaderFor (std::make_unique<juce::MemoryInputStream> (*keep, false)))
            return r;
    keep.reset();
    return formats.createReaderFor (f);
}

std::unique_ptr<Engine::Clip> Engine::openClip (const juce::File& file, juce::String& error)
{
    FileCache::Block keep;
    auto* reader = openReader (file, keep);
    if (reader == nullptr)
    {
        error = juce::String::fromUTF8 ("Не открылся файл ") + file.getFileName();
        return {};
    }
    auto c = std::make_unique<Clip>();
    c->memory = keep;
    c->sourceRate = reader->sampleRate > 0 ? reader->sampleRate : 44100.0;
    c->length = reader->lengthInSamples;
    lengths[file.getFullPathName()] = (double) c->length / c->sourceRate;
    c->spec.file = file;
    c->reader = std::make_unique<juce::AudioFormatReaderSource> (reader, true);
    // запас вперёд -- 2 с: в памяти мало, а диск успевает
    c->disk = std::make_unique<juce::BufferingAudioSource> (c->reader.get(), readAhead, false,
                                                            (int) (c->sourceRate * 2), 2, true);
    c->feeder = std::make_unique<Feeder>();
    c->feeder->disk = c->disk.get();
    c->resampler = std::make_unique<juce::ResamplingAudioSource> (c->feeder.get(), false, 2);
    c->resampler->setResamplingRatio (c->sourceRate / rate);
    c->resampler->prepareToPlay (blockMax, rate);
    return c;
}

double Engine::fileSeconds (const juce::File& f)
{
    auto key = f.getFullPathName();
    if (lengths.count (key))
        return lengths[key];
    FileCache::Block keep;
    std::unique_ptr<juce::AudioFormatReader> r (openReader (f, keep));
    auto s = r != nullptr && r->sampleRate > 0 ? (double) r->lengthInSamples / r->sampleRate : 0.0;
    lengths[key] = s;
    return s;
}

// Новая дорожка без кусков -- весь файл с 0:00
void Engine::fillClips (std::vector<Lane>& lanes)
{
    for (auto& l : lanes)
    {
        if (l.uid == 0)
            l.uid = Lane::newUid();
        if (l.clips.empty() && ! l.cut && l.file.existsAsFile())
        {
            auto len = fileSeconds (l.file);
            if (len > 0)
                l.clips.push_back ({ l.file, 0.0, 0.0, len });
        }
        l.cut = true;
        for (auto& c : l.clips)
        {
            auto len = fileSeconds (c.file);
            c.trimStart = juce::jlimit (0.0, juce::jmax (0.0, len - 0.02), c.trimStart);
            c.trimEnd = juce::jlimit (c.trimStart + 0.02, juce::jmax (c.trimStart + 0.02, len), c.trimEnd);
        }
    }
}

double Engine::Track::end() const
{
    double e = 0;
    for (auto& c : clips)
        e = juce::jmax (e, c->spec.end());
    return e;
}

void Engine::recomputeTotal()
{
    total = 0;
    for (auto& t : list)
        total = juce::jmax (total, t->end());
}

void Engine::applyParams (Track& t, const Lane& l)
{
    t.gain = l.gain;
    t.pan = l.pan;
    t.mute = l.mute;
    t.solo = l.solo;
    t.setRoute (l.out);
    {
        const juce::SpinLock::ScopedLockType sl (t.fxLock);
        if (t.fxSpec == l.fx && t.fxVersion > 0)
            return;
        t.fxSpec = l.fx;
    }
    ++t.fxVersion;
}

void Engine::setParams (int index, const Lane& lane)
{
    if (! juce::isPositiveAndBelow (index, (int) list.size()))
        return;
    applyParams (*list[(size_t) index], lane);
    auto& m = model[(size_t) index];
    auto clips = m.clips;
    auto uid = m.uid;
    m = lane;
    m.clips = clips;                             // куски меняет только update()
    m.uid = uid;
}

// Кусок встал на место ленты seconds: внутри куска -- с этого места файла,
// до куска -- на его начале (диск заранее читает), после -- отыграл
void Engine::positionClip (Clip& c, double seconds, bool flush)
{
    auto s = c.spec.start(), e = c.spec.end();
    if (seconds >= e)
    {
        c.nextDev = -1;
        return;
    }
    auto inside = seconds > s;
    auto src = inside ? seconds - c.spec.offset : c.spec.trimStart;
    c.nextDev = inside ? (juce::int64) std::llround (seconds * rate) : (juce::int64) std::llround (s * rate);
    c.feeder->setNextReadPosition ((juce::int64) (src * c.sourceRate));
    // сброс -- всегда, кроме куска, который звучит через стык петли
    if (flush || ! inside)
        c.resampler->flushBuffers();
}

void Engine::update (std::vector<Lane> lanes, juce::String& error)
{
    fillClips (lanes);
    // 1. что можно взять из старого: дорожки -- по uid, куски -- по файлу
    std::map<juce::int64, Track*> oldTracks;
    for (auto& t : list)
        oldTracks[t->uid] = t.get();
    struct Plan
    {
        Track* reuse = nullptr;
        std::vector<std::pair<Clip*, ClipSpec>> keep;          // старый кусок -> новое место
        std::vector<std::unique_ptr<Clip>> fresh;               // новые (уже на месте)
        std::vector<ClipSpec> freshSpec;
    };
    std::vector<Plan> plans (lanes.size());
    auto at = position();
    for (size_t i = 0; i < lanes.size(); ++i)
    {
        auto& plan = plans[i];
        auto it = oldTracks.find (lanes[i].uid);
        plan.reuse = it != oldTracks.end() ? it->second : nullptr;
        std::vector<Clip*> spare;
        if (plan.reuse != nullptr)
            for (auto& c : plan.reuse->clips)
                spare.push_back (c.get());
        // сначала -- куски, которые не менялись (их звук не трогаем)
        std::vector<bool> done (lanes[i].clips.size(), false);
        for (size_t k = 0; k < lanes[i].clips.size(); ++k)
            for (auto sp = spare.begin(); sp != spare.end(); ++sp)
                if ((*sp)->spec == lanes[i].clips[k])
                {
                    plan.keep.push_back ({ *sp, lanes[i].clips[k] });
                    spare.erase (sp);
                    done[k] = true;
                    break;
                }
        for (size_t k = 0; k < lanes[i].clips.size(); ++k)
        {
            if (done[k])
                continue;
            auto& spec = lanes[i].clips[k];
            auto sp = std::find_if (spare.begin(), spare.end(), [&spec] (Clip* c) { return c->spec.file == spec.file; });
            if (sp != spare.end())
            {
                plan.keep.push_back ({ *sp, spec });
                spare.erase (sp);
                continue;
            }
            if (auto c = openClip (spec.file, error))
            {
                c->spec = spec;
                if (headsAt >= 0)
                    loadHead (*c, headsAt, loopTo);
                positionClip (*c, at, true);
                plan.freshSpec.push_back (spec);
                plan.fresh.push_back (std::move (c));
            }
        }
    }
    // новые куски -- прочитать начало до того, как они зазвучат
    {
        juce::AudioBuffer<float> probe (2, 2048);
        for (auto& plan : plans)
            for (auto& c : plan.fresh)
                if (c->nextDev >= 0)
                {
                    juce::AudioSourceChannelInfo info (&probe, 0, 2048);
                    c->disk->waitForNextAudioBlockReady (info, 300);
                }
    }
    // 2. собрать под замком: только перекладывание указателей
    std::vector<std::unique_ptr<Track>> old, fresh;
    std::vector<std::unique_ptr<Clip>> leftover;
    {
        const juce::ScopedLock sl (lock);
        std::map<Track*, std::unique_ptr<Track>> owned;
        for (auto& t : list)
            owned[t.get()] = std::move (t);
        list.clear();
        for (size_t i = 0; i < lanes.size(); ++i)
        {
            auto& plan = plans[i];
            std::unique_ptr<Track> t;
            std::map<Clip*, std::unique_ptr<Clip>> oldClips;
            if (plan.reuse != nullptr && owned.count (plan.reuse))
            {
                t = std::move (owned[plan.reuse]);
                owned.erase (plan.reuse);
                for (auto& c : t->clips)
                    oldClips[c.get()] = std::move (c);
                t->clips.clear();
            }
            else
            {
                t = std::make_unique<Track>();
                t->uid = lanes[i].uid;
            }
            for (auto& [clip, spec] : plan.keep)
            {
                auto& own = oldClips[clip];
                if (own == nullptr)
                    continue;
                if (clip->spec != spec)
                {
                    clip->spec = spec;
                    positionClip (*clip, playPos, true);
                }
                t->clips.push_back (std::move (own));
                oldClips.erase (clip);
            }
            for (auto& c : plan.fresh)
                t->clips.push_back (std::move (c));
            std::sort (t->clips.begin(), t->clips.end(), [] (auto& a, auto& b) { return a->spec.start() < b->spec.start(); });
            for (auto& [p, c] : oldClips)
                if (c != nullptr)
                    leftover.push_back (std::move (c));
            applyParams (*t, lanes[i]);
            list.push_back (std::move (t));
        }
        for (auto& [p, t] : owned)
            if (t != nullptr)
                old.push_back (std::move (t));
        model = lanes;
        recomputeTotal();
        if (list.empty())
            playing = false;
    }
    // 3. ненужное -- вне замка
    leftover.clear();
    old.clear();
}

bool Engine::load (const std::vector<Lane>& lanes, const std::vector<double>& b, const std::vector<double>& d,
                   juce::String& error)
{
    unload();
    {
        const juce::ScopedLock sl (lock);
        beats = b;
        downbeats = d;
        perBar = barLength (beats, downbeats);
        playing = false;
        countPos = -1;
        loopOn = false;
        loopFrom = 0;
        loopTo = 0;
        headsAt = -1;
        click.left = 0;
        playPos = 0;
    }
    update (lanes, error);
    const juce::ScopedLock sl (lock);
    seekLocked (0);
    return ! list.empty();
}

bool Engine::addTrack (const Lane& lane, juce::String& error)
{
    auto lanes = model;
    lanes.push_back (lane);
    auto before = list.size();
    update (lanes, error);
    return list.size() > before;
}

void Engine::removeTrack (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) model.size()))
        return;
    auto lanes = model;
    lanes.erase (lanes.begin() + index);
    juce::String error;
    update (lanes, error);
}

void Engine::setBeats (const std::vector<double>& b, const std::vector<double>& d)
{
    const juce::ScopedLock sl (lock);
    beats = b;
    downbeats = d;
    perBar = barLength (beats, downbeats);
    findNextBeat (playPos);
}

void Engine::unload()
{
    std::vector<std::unique_ptr<Track>> old;
    {
        const juce::ScopedLock sl (lock);
        old.swap (list);
        model.clear();
        playing = false;
        countPos = -1;
        total = 0;
        playPos = 0;
    }
    old.clear();
}

void Engine::waitReady()
{
    // старт и перемотка: ждём, пока ближние куски прочитаны с диска
    // (до полсекунды) -- иначе первые доли одна из дорожек промолчит
    std::vector<juce::BufferingAudioSource*> disks;
    {
        const juce::ScopedLock sl (lock);
        auto at = playPos.load();
        for (auto& t : list)
            for (auto& c : t->clips)
                if (c->nextDev >= 0 && c->spec.start() < at + 3.0 && ! c->feeder->useHead)
                    disks.push_back (c->disk.get());
    }
    juce::AudioBuffer<float> probe (2, 2048);
    for (auto* d : disks)
    {
        juce::AudioSourceChannelInfo info (&probe, 0, 2048);
        d->waitForNextAudioBlockReady (info, 500);
    }
}

void Engine::seekLocked (double seconds, bool flush)
{
    playPos = seconds;
    for (auto& t : list)
        for (auto& c : t->clips)
            positionClip (*c, seconds, flush);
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
    if (std::abs (a - headsAt) > 1e-6 || std::abs (b - loopTo.load()) > 1e-6)
    {
        // начало петли -- в память (1,5 с на кусок): прыжок назад без провала
        std::vector<Clip*> clips;
        {
            const juce::ScopedLock sl (lock);
            for (auto& t : list)
                for (auto& c : t->clips)
                    clips.push_back (c.get());
        }
        struct Head
        {
            juce::AudioBuffer<float> data;
            juce::int64 start = 0, len = 0;
        };
        std::vector<Head> heads (clips.size());
        for (size_t i = 0; i < clips.size(); ++i)
        {
            Clip tmp;
            tmp.spec = clips[i]->spec;
            tmp.sourceRate = clips[i]->sourceRate;
            tmp.length = clips[i]->length;
            tmp.feeder = std::make_unique<Feeder>();
            loadHead (tmp, a, b);
            heads[i].data = std::move (tmp.feeder->head);
            heads[i].start = tmp.feeder->headStart;
            heads[i].len = tmp.feeder->headLen;
        }
        const juce::ScopedLock sl (lock);
        std::set<Clip*> alive;
        for (auto& t : list)
            for (auto& c : t->clips)
                alive.insert (c.get());
        for (size_t i = 0; i < clips.size(); ++i)
            if (alive.count (clips[i]))
            {
                auto& f = *clips[i]->feeder;
                if (f.useHead)
                    f.setNextReadPosition (f.pos);       // играет из старой головы -- вернуться на диск
                f.head = std::move (heads[i].data);
                f.headStart = heads[i].start;
                f.headLen = heads[i].len;
                f.useHead = false;
            }
    }
    headsAt = a;
    loopFrom = a;
    loopTo = b;
}

// Начало петли в куске -- в память (до 1,5 с)
void Engine::loadHead (Clip& c, double from, double to)
{
    auto& f = *c.feeder;
    f.headLen = 0;
    if (c.spec.end() <= from || c.spec.start() >= to)
        return;                                  // кусок не в петле
    auto srcFrom = juce::jmax (from, c.spec.start()) - c.spec.offset;
    f.headStart = (juce::int64) (srcFrom * c.sourceRate);
    auto len = juce::jmin ((juce::int64) (c.sourceRate * 1.5), (juce::int64) (c.spec.trimEnd * c.sourceRate) - f.headStart,
                           c.length - f.headStart);
    if (len <= 0)
        return;
    FileCache::Block keep;
    std::unique_ptr<juce::AudioFormatReader> reader (openReader (c.spec.file, keep));
    if (reader == nullptr)
        return;
    f.head.setSize (2, (int) len);
    reader->read (&f.head, 0, (int) len, f.headStart, true, true);
    if (reader->numChannels == 1)
        f.head.copyFrom (1, 0, f.head, 0, 0, (int) len);
    f.headLen = len;
}

// ---------------------------------------------------------------- обработка

void Engine::FxDsp::configure (const FxSpec& s, double rate)
{
    count = 0;
    auto add = [this] (const juce::IIRCoefficients& c) {
        if (count >= 8)
            return;
        for (auto& f : filters[count])
        {
            f.setCoefficients (c);
            f.reset();
        }
        ++count;
    };
    auto db = [] (float d) { return juce::Decibels::decibelsToGain (d); };
    compOn = false;
    makeup = 1.0f;
    float room = 0, wet = 0;
    switch (s.preset)
    {
        case 4:                                  // радио
            add (juce::IIRCoefficients::makeHighPass (rate, 350, 0.9));
            add (juce::IIRCoefficients::makeLowPass (rate, 3200, 0.9));
            add (juce::IIRCoefficients::makePeakFilter (rate, 1500, 1.0, db (4)));
            compOn = true, threshold = -22, ratio = 3.5f, makeup = 1.5f;
            break;
        case 5:                                  // мягкий инструмент
            add (juce::IIRCoefficients::makeHighPass (rate, 60, 0.7));
            compOn = true, threshold = -16, ratio = 2, makeup = 1.15f;
            break;
        case 1: case 2: case 3:                  // чистый голос, студия, зал
            add (juce::IIRCoefficients::makeHighPass (rate, 90, 0.7));
            add (juce::IIRCoefficients::makePeakFilter (rate, 280, 1.0, db (-2.5f)));
            add (juce::IIRCoefficients::makePeakFilter (rate, 3200, 0.9, db (3)));
            add (juce::IIRCoefficients::makeHighShelf (rate, juce::jmin (10000.0, rate * 0.45), 0.7, db (2)));
            compOn = true, threshold = -22, ratio = 3.5f, makeup = 1.5f;
            if (s.preset == 2)
                room = 0.35f, wet = 0.18f;
            if (s.preset == 3)
                room = 0.85f, wet = 0.28f;
            break;
        default:
            break;
    }
    if (std::abs (s.low) > 0.05f)
        add (juce::IIRCoefficients::makeLowShelf (rate, 120, 0.7, db (s.low)));
    if (std::abs (s.mid) > 0.05f)
        add (juce::IIRCoefficients::makePeakFilter (rate, 1000, 0.8, db (s.mid)));
    if (std::abs (s.high) > 0.05f)
        add (juce::IIRCoefficients::makeHighShelf (rate, juce::jmin (8000.0, rate * 0.4), 0.7, db (s.high)));
    if (s.comp && ! compOn)
        compOn = true, threshold = -20, ratio = 3, makeup = 1.3f;
    if (s.reverb > 0.005f)
    {
        wet = s.reverb * 0.5f;
        room = room > 0 ? room : 0.6f;
    }
    attack = (float) std::exp (-1.0 / (0.006 * rate));
    release = (float) std::exp (-1.0 / (0.16 * rate));
    env = 0;
    revOn = wet > 0;
    juce::Reverb::Parameters p;
    p.roomSize = room;
    p.damping = 0.5f;
    p.wetLevel = wet;
    p.dryLevel = 1.0f;
    p.width = 1.0f;
    reverb.setParameters (p);
    reverb.setSampleRate (rate);
    reverb.reset();
}

void Engine::FxDsp::process (juce::AudioBuffer<float>& b, int n)
{
    for (int k = 0; k < count; ++k)
        for (int c = 0; c < 2; ++c)
            filters[k][c].processSamples (b.getWritePointer (c), n);
    if (compOn)
    {
        auto* l = b.getWritePointer (0);
        auto* r = b.getWritePointer (1);
        for (int i = 0; i < n; ++i)
        {
            auto peak = juce::jmax (std::abs (l[i]), std::abs (r[i]));
            env = peak > env ? attack * env + (1 - attack) * peak : release * env + (1 - release) * peak;
            auto levelDb = juce::Decibels::gainToDecibels (env, -100.0f);
            auto over = levelDb - threshold;
            auto g = over > 0 ? juce::Decibels::decibelsToGain (-over * (1.0f - 1.0f / ratio)) : 1.0f;
            l[i] *= g * makeup;
            r[i] *= g * makeup;
        }
    }
    if (revOn)
        reverb.processStereo (b.getWritePointer (0), b.getWritePointer (1), n);
}

// Дорожка за блок [from, from+n) ленты (сэмплы карты) -> scratch
void Engine::renderTrack (Track& t, juce::int64 from, int n)
{
    scratch.clear (0, n);
    for (auto& cp : t.clips)
    {
        auto& c = *cp;
        if (c.nextDev < 0)
            continue;
        auto cs = (juce::int64) std::llround (c.spec.start() * rate), ce = (juce::int64) std::llround (c.spec.end() * rate);
        auto a = juce::jmax (from, cs), b = juce::jmin (from + n, ce);
        if (a >= b)
            continue;
        if (c.nextDev != a)
            positionClip (c, (double) a / rate, true);
        auto len = (int) (b - a);
        juce::AudioSourceChannelInfo info (&clipBuf, 0, len);
        c.resampler->getNextAudioBlock (info);
        for (int ch = 0; ch < 2; ++ch)
            scratch.addFrom (ch, (int) (a - from), clipBuf, ch, 0, len);
        c.nextDev = b >= ce ? -1 : b;
    }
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

        auto fromDev = (juce::int64) std::llround (from * rate);
        for (auto& tp : list)
        {
            auto& t = *tp;
            if (t.fxApplied != t.fxVersion.load())
            {
                // новая обработка -- взять, если интерфейс сейчас её не пишет
                const juce::SpinLock::ScopedTryLockType tl (t.fxLock);
                if (tl.isLocked())
                {
                    t.fx.configure (t.fxSpec, rate);
                    t.fxApplied = t.fxVersion.load();
                }
            }
            auto audible = ! t.mute && (! anySolo || t.solo);
            auto g = audible ? t.gain.load() * m : 0.0f;
            renderTrack (t, fromDev, n);
            if (t.fx.count > 0 || t.fx.compOn || t.fx.revOn)
                t.fx.process (scratch, n);
            t.levelL = juce::jmax (scratch.getMagnitude (0, 0, n) * g, t.levelL.load() * 0.85f);
            t.levelR = juce::jmax (scratch.getMagnitude (1, 0, n) * g, t.levelR.load() * 0.85f);
            if (g > 0.0f)
                writeTrack (shifted, numOut, t, scratch, n, g);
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
    clipBuf.setSize (2, blockMax);
    for (auto& t : list)
    {
        t->fxApplied = -1;
        for (auto& c : t->clips)
        {
            c->resampler->setResamplingRatio (c->sourceRate / rate);
            c->resampler->prepareToPlay (blockMax, rate);
        }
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
