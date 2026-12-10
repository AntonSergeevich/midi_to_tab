#include "Store.h"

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
    return out;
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
    song.bpm = (double) info["bpm"];
    song.beats = numbers (info["beats"]);
    song.downbeats = numbers (info["downbeats"]);
    song.tracks.clear();
    if (auto* a = info["tracks"].getArray())
        for (auto& t : *a)
        {
            auto f = folder.getChildFile (t["file"].toString());
            if (f.existsAsFile())
                song.tracks.push_back ({ t["label"].toString(), f });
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
    std::sort (out.begin(), out.end(), [] (auto& a, auto& b) { return a.title.compareNatural (b.title) < 0; });
    return out;
}

juce::File Store::folderFor (const RemoteItem& item) const
{
    return root.getChildFile ("songs").getChildFile (safeName (item.songId)).getChildFile (safeName (item.setId));
}

void Store::writeInfo (const juce::File& folder, const RemoteItem& item, const juce::var& analysis)
{
    auto* info = new juce::DynamicObject();
    info->setProperty ("songId", item.songId);
    info->setProperty ("setId", item.setId);
    info->setProperty ("title", item.title);
    info->setProperty ("setLabel", item.setLabel);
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
    {
        info->setProperty ("bpm", analysis["bpm"]);
        info->setProperty ("beats", analysis["beats"]);
        info->setProperty ("downbeats", analysis["downbeats"]);
    }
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

std::vector<RemoteItem> Store::parseLibrary (const juce::var& library)
{
    std::vector<RemoteItem> out;
    auto* songs = library["songs"].getArray();
    if (songs == nullptr)
        return out;
    for (auto& s : *songs)
    {
        auto songId = s["id"].toString();
        auto title = s["title"].toString();
        auto* versions = s["versions"].getArray();
        auto versionLabel = [versions] (const juce::String& name) {
            if (versions != nullptr && versions->size() > 1)
                for (auto& v : *versions)
                    if (v["name"].toString() == name)
                        return " · " + v["label"].toString();
            return juce::String();
        };
        if (auto* sets = s["stems"].getArray())
            for (auto& set : *sets)
            {
                RemoteItem item;
                item.songId = songId;
                item.setId = set["id"].toString();
                item.title = title;
                auto files = set["files"].getArray();
                auto n = files != nullptr ? files->size() : 0;
                item.setLabel = (set["parts"].toString() == "minus" ? juce::String::fromUTF8 ("минус и голос")
                                                                     : juce::String (n) + juce::String::fromUTF8 (" дорожек"))
                                + versionLabel (set["version"].toString());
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
                    out.push_back (item);
            }
        if (versions != nullptr)
            for (auto& v : *versions)
            {
                RemoteItem item;
                item.songId = songId;
                item.setId = "v-" + v["name"].toString().upToLastOccurrenceOf (".", false, false);
                item.title = title;
                item.setLabel = juce::String::fromUTF8 ("целиком") + versionLabel (v["name"].toString());
                item.analysisPath = "/api/studio/" + songId + "/analysis?file="
                                    + juce::URL::addEscapeChars (v["name"].toString(), true);
                item.at = (double) s["at"];
                item.labels.add (juce::String::fromUTF8 ("Трек целиком"));
                item.urls.add (v["url"].toString());
                item.names.add (v["name"].toString());
                out.push_back (item);
            }
    }
    return out;
}
