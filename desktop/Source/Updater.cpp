#include "Updater.h"
#include <juce_cryptography/juce_cryptography.h>

namespace updater
{
static juce::String u8 (const char* s) { return juce::String::fromUTF8 (s); }

bool newer (const juce::String& candidate, const juce::String& current)
{
    auto a = juce::StringArray::fromTokens (candidate.trim(), ".", "");
    auto b = juce::StringArray::fromTokens (current.trim(), ".", "");
    for (int i = 0; i < juce::jmax (a.size(), b.size()); ++i)
    {
        auto x = i < a.size() ? a[i].getIntValue() : 0;
        auto y = i < b.size() ? b[i].getIntValue() : 0;
        if (x != y)
            return x > y;
    }
    return false;
}

bool check (const juce::String& base, Release& out, juce::String& error)
{
    int status = 0;
    auto stream = juce::URL (base + "/api/desktop/latest")
                      .createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                              .withConnectionTimeoutMs (15000)
                                              .withStatusCode (&status));
    if (stream == nullptr || status != 200)
    {
        error = stream == nullptr ? u8 ("нет связи с сайтом") : u8 ("сайт ответил ") + juce::String (status);
        return false;
    }
    auto json = juce::JSON::parse (stream->readEntireStreamAsString());
    out.version = json["version"].toString();
    out.url = json["url"].toString();
    out.sha256 = json["sha256"].toString().toLowerCase();
    out.notes = json["notes"].toString();
    out.size = (juce::int64) json["size"];
    if (out.version.isEmpty() || ! out.url.startsWith ("https://"))
    {
        error = u8 ("сайт не знает о новой версии");
        return false;
    }
    return true;
}

bool fetch (const Release& r, const juce::File& target, juce::String& error,
            const std::function<void (float)>& progress)
{
    int status = 0;
    auto stream = juce::URL (r.url).createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                                           .withConnectionTimeoutMs (20000)
                                                           .withNumRedirectsToFollow (8)
                                                           .withStatusCode (&status));
    if (stream == nullptr || status != 200)
    {
        error = u8 ("не скачалась новая версия (") + juce::String (status) + ")";
        return false;
    }
    auto part = target.getSiblingFile (target.getFileName() + ".part");
    part.deleteFile();
    {
        juce::FileOutputStream out (part);
        if (! out.openedOk())
        {
            error = u8 ("нельзя записать рядом с программой: ") + part.getParentDirectory().getFullPathName();
            return false;
        }
        auto total = r.size > 0 ? r.size : stream->getTotalLength();
        juce::HeapBlock<char> chunk (1 << 16);
        juce::int64 done = 0;
        for (;;)
        {
            // программу закрыли посреди скачивания -- бросаем, не держим выход
            if (auto* job = juce::ThreadPoolJob::getCurrentThreadPoolJob(); job != nullptr && job->shouldExit())
                break;
            auto n = stream->read (chunk, 1 << 16);
            if (n <= 0)
                break;
            out.write (chunk, (size_t) n);
            done += n;
            if (progress && total > 0)
                progress ((float) done / (float) total);
        }
        out.flush();
    }
    auto bad = [&] (const juce::String& why) { part.deleteFile(); error = why; return false; };
    if (r.size > 0 && part.getSize() != r.size)
        return bad (u8 ("связь оборвалась — новая версия скачалась не целиком"));
    {
        juce::FileInputStream in (part);
        char head[2] = {};
        if (in.read (head, 2) != 2 || head[0] != 'M' || head[1] != 'Z')
            return bad (u8 ("скачался не файл программы"));
    }
    if (r.sha256.isNotEmpty())
    {
        juce::FileInputStream in (part);
        if (juce::SHA256 (in).toHexString().toLowerCase() != r.sha256)
            return bad (u8 ("скачанный файл повреждён (не сошлась контрольная сумма)"));
    }
    target.deleteFile();
    if (! part.moveFileTo (target))
        return bad (u8 ("не получилось сохранить новую версию"));
    return true;
}

bool install (const juce::File& exe, const juce::File& fresh, juce::String& error)
{
    if (! fresh.existsAsFile())
    {
        error = u8 ("новая версия не скачана");
        return false;
    }
    auto old = oldFile (exe);
    old.deleteFile();
    if (exe.existsAsFile() && ! exe.moveFileTo (old))
    {
        error = u8 ("Windows не дал заменить программу (папка только для чтения?)");
        return false;
    }
    if (! fresh.moveFileTo (exe))
    {
        old.moveFileTo (exe);   // вернуть как было
        error = u8 ("не получилось поставить новую версию");
        return false;
    }
    return true;
}

void cleanup (const juce::File& exe)
{
    oldFile (exe).deleteFile();
    auto pending = pendingFile (exe);
    pending.getSiblingFile (pending.getFileName() + ".part").deleteFile();
}
}
