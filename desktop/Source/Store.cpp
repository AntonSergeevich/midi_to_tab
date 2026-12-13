#include "Store.h"

static juce::String u8 (const char* s) { return juce::String::fromUTF8 (s); }

static juce::String safeName (juce::String s)
{
    s = s.retainCharacters ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.");
    return s.isEmpty() ? juce::String ("x") : s.substring (0, 80);
}

Store::Store()
{
    root = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("NASLUX Stage");
    root.getChildFile ("songs").createDirectory();
}

juce::String Store::loadToken() const
{
    return root.getChildFile ("token.txt").loadFileAsString().trim();
}

void Store::saveToken (const juce::String& token) const
{
    auto f = root.getChildFile ("token.txt");
    if (token.isEmpty())
        f.deleteFile();
    else
        f.replaceWithText (token);
}

static std::vector<double> numbers (const juce::var& v)
{
    std::vector<double> out;
    if (auto* a = v.getArray())
        for (auto& x : *a)
            out.push_back ((double) x);
    std::sort (out.begin(), out.end());
    return out;
}

static juce::var numbersVar (const std::vector<double>& v)
{
    juce::Array<juce::var> a;
    for (auto x : v)
        a.add (std::round (x * 1000.0) / 1000.0);
    return a;
}

bool Store::readSong (const juce::File& folder, LocalSong& song)
{
    auto info = juce::JSON::parse (folder.getChildFile ("info.json"));
    if (! info.isObject())
        return false;
    song.folder = folder;
    song.songId = info["songId"].toString();
    song.setId = info["setId"].toString();
    song.title = info["title"].toString();
    song.setLabel = info["setLabel"].toString();
    song.key = info["key"].toString();
    song.own = (bool) info["own"];
    song.at = (double) info["at"];
    song.bpm = (double) info["bpm"];
    song.beats = numbers (info["beats"]);
    song.downbeats = numbers (info["downbeats"]);
    song.chords.clear();
    if (auto* a = info["chords"].getArray())
        for (auto& c : *a)
            if (c.size() >= 3 && c[2].toString() != "N")
                song.chords.push_back ({ (double) c[0], (double) c[1], c[2].toString() });
    song.tracks.clear();
    if (auto* a = info["tracks"].getArray())
        for (auto& t : *a)
        {
            auto f = folder.getChildFile (t["file"].toString());
            if (f.existsAsFile())
            {
                Lane lane;
                lane.uid = Lane::newUid();
                lane.label = t["label"].toString();
                lane.file = f;
                song.tracks.push_back (lane);
            }
        }
    return ! song.tracks.empty();
}

std::vector<LocalSong> Store::localSongs() const
{
    std::vector<LocalSong> out;
    for (auto& songDir : root.getChildFile ("songs").findChildFiles (juce::File::findDirectories, false))
        for (auto& setDir : songDir.findChildFiles (juce::File::findDirectories, false))
        {
            LocalSong s;
            if (readSong (setDir, s))
                out.push_back (std::move (s));
        }
    return out;
}

juce::File Store::folderFor (const RemoteItem& item) const
{
    return root.getChildFile ("songs").getChildFile (safeName (item.songId)).getChildFile (safeName (item.setId));
}

void Store::writeInfo (const juce::File& folder, const RemoteItem& item, double songAt, const juce::var& analysis)
{
    auto* info = new juce::DynamicObject();
    info->setProperty ("songId", item.songId);
    info->setProperty ("setId", item.setId);
    info->setProperty ("title", item.title);
    info->setProperty ("setLabel", item.setLabel);
    info->setProperty ("at", songAt);
    juce::Array<juce::var> tracks;
    for (int i = 0; i < item.labels.size(); ++i)
    {
        auto* t = new juce::DynamicObject();
        t->setProperty ("label", item.labels[i]);
        t->setProperty ("file", safeName (item.names[i]));
        tracks.add (juce::var (t));
    }
    info->setProperty ("tracks", tracks);
    if (analysis.isObject())
        for (auto* name : { "bpm", "beats", "downbeats", "chords", "key" })
            info->setProperty (name, analysis[name]);
    folder.getChildFile ("info.json").replaceWithText (juce::JSON::toString (juce::var (info)));
}

bool Store::removeSong (const LocalSong& song) const
{
    auto ok = song.folder.deleteRecursively();
    auto parent = song.folder.getParentDirectory();
    if (parent.findChildFiles (juce::File::findFilesAndDirectories, false).isEmpty())
        parent.deleteRecursively();
    return ok;
}

bool Store::makeOwnSong (const juce::Array<juce::File>& files, LocalSong& song, juce::String& error) const
{
    if (files.isEmpty())
        return false;
    auto id = "own-" + juce::Uuid().toString().substring (0, 12);
    auto folder = root.getChildFile ("songs").getChildFile (id).getChildFile ("main");
    folder.createDirectory();
    auto* info = new juce::DynamicObject();
    info->setProperty ("songId", id);
    info->setProperty ("setId", "main");
    info->setProperty ("title", files.size() == 1 ? files[0].getFileNameWithoutExtension()
                                                  : files[0].getParentDirectory().getFileName());
    info->setProperty ("setLabel", u8 ("свои файлы"));
    info->setProperty ("own", true);
    info->setProperty ("at", (double) juce::Time::currentTimeMillis() / 1000.0);
    juce::Array<juce::var> tracks;
    juce::StringArray used;
    for (auto& f : files)
    {
        auto name = safeName (f.getFileName());
        while (used.contains (name))
            name = "x" + name;
        used.add (name);
        if (! f.copyFileTo (folder.getChildFile (name)))
        {
            error = u8 ("Не скопировался файл ") + f.getFileName();
            continue;
        }
        auto* t = new juce::DynamicObject();
        t->setProperty ("label", f.getFileNameWithoutExtension());
        t->setProperty ("file", name);
        tracks.add (juce::var (t));
    }
    info->setProperty ("tracks", tracks);
    folder.getChildFile ("info.json").replaceWithText (juce::JSON::toString (juce::var (info)));
    if (! readSong (folder, song))
    {
        folder.getParentDirectory().deleteRecursively();
        return false;
    }
    return true;
}

juce::File Store::copyIn (const LocalSong& song, const juce::File& file)
{
    auto dir = song.folder.getChildFile ("added");
    dir.createDirectory();
    auto target = dir.getNonexistentChildFile (safeName (file.getFileNameWithoutExtension()), file.getFileExtension(), false);
    return file.copyFileTo (target) ? target : juce::File();
}

void Store::setTempo (LocalSong& song, double bpm, double first, int perBar)
{
    auto info = juce::JSON::parse (song.folder.getChildFile ("info.json"));
    if (! info.isObject() || bpm < 20 || bpm > 400)
        return;
    perBar = juce::jlimit (1, 12, perBar);
    // сетка -- на 15 минут вперёд (дальше дорожки кончатся раньше)
    auto end = juce::jmax (song.beats.empty() ? 0.0 : song.beats.back(), 900.0);
    auto step = 60.0 / bpm;
    auto start = first - step * std::floor (first / step);
    std::vector<double> beats, downbeats;
    auto firstIndex = (int) std::llround ((first - start) / step);
    for (int k = 0; start + k * step <= end; ++k)
    {
        auto b = start + k * step;
        beats.push_back (b);
        if (((k - firstIndex) % perBar + perBar) % perBar == 0)
            downbeats.push_back (b);
    }
    song.bpm = bpm;
    song.beats = beats;
    song.downbeats = downbeats;
    if (auto* o = info.getDynamicObject())
    {
        o->setProperty ("bpm", std::round (bpm * 10.0) / 10.0);
        o->setProperty ("beats", numbersVar (beats));
        o->setProperty ("downbeats", numbersVar (downbeats));
        o->setProperty ("tempoFixed", true);
    }
    song.folder.getChildFile ("info.json").replaceWithText (juce::JSON::toString (info));
}

static juce::File fileIn (const LocalSong& song, const juce::String& path)
{
    return juce::File::isAbsolutePath (path) ? juce::File (path) : song.folder.getChildFile (path);
}

static juce::String pathIn (const LocalSong& song, const juce::File& f)
{
    return f.isAChildOf (song.folder) ? f.getRelativePathFrom (song.folder).replace ("\\", "/") : f.getFullPathName();
}

std::vector<Lane> Store::loadSession (const LocalSong& song)
{
    auto data = juce::JSON::parse (song.folder.getChildFile ("session.json"));
    std::vector<Lane> lanes;
    if (auto* a = data["lanes"].getArray())
        for (auto& v : *a)
        {
            Lane l;
            l.uid = Lane::newUid();
            l.label = v["label"].toString();
            l.file = fileIn (song, v["file"].toString());
            l.gain = v.hasProperty ("gain") ? (float) (double) v["gain"] : 1.0f;
            l.pan = (float) (double) v["pan"];
            l.mute = (bool) v["mute"];
            l.solo = (bool) v["solo"];
            l.out = Route::fromId (v.hasProperty ("out") ? (int) v["out"] : 1);
            l.height = v.hasProperty ("height") ? juce::jlimit (44, 260, (int) v["height"]) : 76;
            l.color = v.hasProperty ("color") ? juce::jlimit (-1, 5, (int) v["color"]) : -1;
            if (auto* clips = v["clips"].getArray())
                for (auto& c : *clips)
                {
                    ClipSpec spec;
                    spec.file = fileIn (song, c["file"].toString());
                    spec.offset = (double) c["offset"];
                    spec.trimStart = (double) c["trimStart"];
                    spec.trimEnd = (double) c["trimEnd"];
                    if (spec.file.existsAsFile() && spec.trimEnd > spec.trimStart)
                        l.clips.push_back (spec);
                }
            if (auto fx = v["fx"]; fx.isObject())
            {
                l.fx.preset = (int) fx["preset"];
                l.fx.low = (float) (double) fx["low"];
                l.fx.mid = (float) (double) fx["mid"];
                l.fx.high = (float) (double) fx["high"];
                l.fx.reverb = (float) (double) fx["reverb"];
                l.fx.comp = (bool) fx["comp"];
            }
            // файла нет и кусков нет -- дорожке нечего играть
            if (! l.file.existsAsFile() && l.clips.empty())
                continue;
            if (! l.file.existsAsFile())
                l.file = l.clips.front().file;
            if (v["clips"].isArray() && l.clips.empty() && v["clips"].size() > 0)
                continue;                        // файлы кусков пропали
            l.cut = v["clips"].isArray();
            lanes.push_back (l);
        }
    if (lanes.empty() && ! data["lanes"].isArray())
        lanes = song.tracks;                     // впервые -- как скачано
    return lanes;
}

void Store::saveSession (const LocalSong& song, const std::vector<Lane>& lanes)
{
    juce::Array<juce::var> a;
    for (auto& l : lanes)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("label", l.label);
        o->setProperty ("file", pathIn (song, l.file));
        o->setProperty ("gain", l.gain);
        o->setProperty ("pan", l.pan);
        o->setProperty ("mute", l.mute);
        o->setProperty ("solo", l.solo);
        o->setProperty ("out", l.out.toId());
        o->setProperty ("height", l.height);
        o->setProperty ("color", l.color);
        juce::Array<juce::var> clips;
        for (auto& c : l.clips)
        {
            auto* co = new juce::DynamicObject();
            co->setProperty ("file", pathIn (song, c.file));
            co->setProperty ("offset", c.offset);
            co->setProperty ("trimStart", c.trimStart);
            co->setProperty ("trimEnd", c.trimEnd);
            clips.add (juce::var (co));
        }
        o->setProperty ("clips", clips);
        auto* fx = new juce::DynamicObject();
        fx->setProperty ("preset", l.fx.preset);
        fx->setProperty ("low", l.fx.low);
        fx->setProperty ("mid", l.fx.mid);
        fx->setProperty ("high", l.fx.high);
        fx->setProperty ("reverb", l.fx.reverb);
        fx->setProperty ("comp", l.fx.comp);
        o->setProperty ("fx", juce::var (fx));
        a.add (juce::var (o));
    }
    auto* root = new juce::DynamicObject();
    root->setProperty ("lanes", a);
    song.folder.getChildFile ("session.json").replaceWithText (juce::JSON::toString (juce::var (root)));
}

juce::StringArray Store::loadFavorites() const
{
    juce::StringArray ids;
    auto data = juce::JSON::parse (root.getChildFile ("favorites.json"));
    if (auto* a = data.getArray())
        for (auto& v : *a)
            ids.add (v.toString());
    return ids;
}

void Store::saveFavorites (const juce::StringArray& ids) const
{
    juce::Array<juce::var> a;
    for (auto& s : ids)
        a.add (s);
    root.getChildFile ("favorites.json").replaceWithText (juce::JSON::toString (juce::var (a)));
}

juce::StringArray Store::loadSetlist() const
{
    juce::StringArray ids;
    auto data = juce::JSON::parse (root.getChildFile ("setlist.json"));
    if (auto* a = data.getArray())
        for (auto& v : *a)
            ids.add (v.toString());
    return ids;
}

void Store::saveSetlist (const juce::StringArray& ids) const
{
    juce::Array<juce::var> a;
    for (auto& s : ids)
        a.add (s);
    root.getChildFile ("setlist.json").replaceWithText (juce::JSON::toString (juce::var (a)));
}

Concert Store::loadConcert() const
{
    Concert c;
    auto data = juce::JSON::parse (root.getChildFile ("concert.json"));
    c.name = data["name"].toString();
    if (c.name.isEmpty())
        c.name = juce::String::fromUTF8 ("Концерт");
    if (data.hasProperty ("gap"))
        c.gap = juce::jlimit (0, 120, (int) data["gap"]);
    c.countIn = (bool) data["countIn"];
    if (auto* o = data["after"].getDynamicObject())
        for (auto& p : o->getProperties())
            c.after[p.name.toString()] = juce::jlimit (0, 2, (int) p.value);
    return c;
}

void Store::saveConcert (const Concert& c) const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("name", c.name);
    o->setProperty ("gap", c.gap);
    o->setProperty ("countIn", c.countIn);
    auto* after = new juce::DynamicObject();
    for (auto& [id, a] : c.after)
        after->setProperty (id, a);
    o->setProperty ("after", juce::var (after));
    root.getChildFile ("concert.json").replaceWithText (juce::JSON::toString (juce::var (o)));
}

std::vector<RemoteSong> Store::parseLibrary (const juce::var& library)
{
    std::vector<RemoteSong> out;
    auto* songs = library["songs"].getArray();
    if (songs == nullptr)
        return out;
    static const char* months[] = { "янв", "фев", "мар", "апр", "мая", "июн", "июл", "авг", "сен", "окт", "ноя", "дек" };
    auto date = [] (double at) {
        auto t = juce::Time ((juce::int64) (at * 1000.0));
        return juce::String (t.getDayOfMonth()) + " " + u8 (months[t.getMonth()]);
    };
    for (auto& s : *songs)
    {
        RemoteSong song;
        song.id = s["id"].toString();
        song.title = s["title"].toString();
        song.at = (double) s["at"];
        song.bpm = (double) s["bpm"];
        song.key = s["key"].toString();
        song.fav = (bool) s["fav"];
        auto* versions = s["versions"].getArray();
        auto many = versions != nullptr && versions->size() > 1;
        auto versionLabel = [versions, many] (const juce::String& name) {
            if (many)
                for (auto& v : *versions)
                    if (v["name"].toString() == name)
                        return u8 (" · ") + v["label"].toString();
            return juce::String();
        };
        if (versions != nullptr)
            for (auto& v : *versions)
            {
                RemoteItem item;
                item.songId = song.id;
                item.setId = "v-" + v["name"].toString().upToLastOccurrenceOf (".", false, false);
                item.title = song.title;
                item.kind = 0;
                item.setLabel = u8 ("Трек целиком") + versionLabel (v["name"].toString());
                item.analysisPath = "/api/studio/" + song.id + "/analysis?file="
                                    + juce::URL::addEscapeChars (v["name"].toString(), true);
                item.at = song.at;
                item.labels.add (many ? v["label"].toString() : u8 ("Трек целиком"));
                item.urls.add (v["url"].toString());
                item.names.add (v["name"].toString());
                song.sets.push_back (item);
            }
        if (auto* sets = s["stems"].getArray())
        {
            // одинаковые наборы (сделали дважды) -- различаем датой
            for (auto& set : *sets)
            {
                RemoteItem item;
                item.songId = song.id;
                item.setId = set["id"].toString();
                item.title = song.title;
                auto files = set["files"].getArray();
                auto n = files != nullptr ? files->size() : 0;
                item.kind = set["parts"].toString() == "minus" ? 2 : 1;
                item.setLabel = (item.kind == 2 ? u8 ("Минус и голос") : juce::String (n) + u8 (" дорожек"))
                                + versionLabel (set["version"].toString()) + u8 (" · ") + date ((double) set["at"]);
                item.analysisPath = "/api/studio/" + item.setId + "/analysis?file=harmony";
                item.at = (double) set["at"];
                if (files != nullptr)
                    for (auto& f : *files)
                    {
                        item.labels.add (f["label"].toString());
                        item.urls.add (f["url"].toString());
                        item.names.add (f["name"].toString());
                    }
                if (! item.urls.isEmpty())
                    song.sets.push_back (item);
            }
        }
        out.push_back (song);
    }
    return out;
}

std::vector<Playlist> Store::parsePlaylists (const juce::var& library)
{
    std::vector<Playlist> out;
    if (auto* lists = library["playlists"].getArray())
        for (auto& p : *lists)
        {
            Playlist pl;
            pl.id = p["id"].toString();
            pl.name = p["name"].toString();
            if (auto* items = p["items"].getArray())
                for (auto& item : *items)
                    if (! pl.songs.contains (item["job"].toString()))
                    {
                        pl.songs.add (item["job"].toString());
                        pl.files.add (item["file"].toString());
                    }
            out.push_back (pl);
        }
    return out;
}
