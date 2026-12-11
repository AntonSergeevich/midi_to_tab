#include "Api.h"

juce::String Api::headers() const
{
    return token.isEmpty() ? juce::String() : "Authorization: Bearer " + token;
}

juce::String Api::errorOf (const juce::String& body, int status)
{
    auto json = juce::JSON::parse (body);
    auto detail = json.getProperty ("detail", {}).toString();
    if (detail.isNotEmpty())
        return detail;
    if (status == 0)
        return juce::String::fromUTF8 ("Нет связи с сайтом — проверьте интернет");
    return juce::String::fromUTF8 ("Сайт ответил ошибкой ") + juce::String (status);
}

juce::String Api::login (const juce::String& code, juce::String& error)
{
    int status = 0;
    auto url = juce::URL (base + "/api/app/login")
                   .withParameter ("code", code)
                   .withParameter ("name", juce::SystemStats::getComputerName());
    auto stream = url.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inPostData)
                                             .withConnectionTimeoutMs (15000)
                                             .withStatusCode (&status));
    auto body = stream != nullptr ? stream->readEntireStreamAsString() : juce::String();
    if (status != 200)
    {
        error = errorOf (body, status);
        return {};
    }
    return juce::JSON::parse (body).getProperty ("token", {}).toString();
}

juce::var Api::get (const juce::String& path, juce::String& error, int* statusOut)
{
    int status = 0;
    auto stream = juce::URL (base + path)
                      .createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                              .withExtraHeaders (headers())
                                              .withConnectionTimeoutMs (20000)
                                              .withStatusCode (&status));
    auto body = stream != nullptr ? stream->readEntireStreamAsString() : juce::String();
    if (statusOut != nullptr)
        *statusOut = status;
    if (status != 200)
    {
        error = errorOf (body, status);
        return {};
    }
    return juce::JSON::parse (body);
}

juce::var Api::post (const juce::String& path, const juce::StringPairArray& form, juce::String& error)
{
    int status = 0;
    auto url = juce::URL (base + path);
    for (auto& k : form.getAllKeys())
        url = url.withParameter (k, form[k]);
    auto stream = url.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inPostData)
                                             .withExtraHeaders (headers())
                                             .withConnectionTimeoutMs (15000)
                                             .withStatusCode (&status));
    auto body = stream != nullptr ? stream->readEntireStreamAsString() : juce::String();
    if (status != 200)
    {
        error = errorOf (body, status);
        return {};
    }
    return juce::JSON::parse (body);
}

bool Api::download (const juce::String& path, const juce::File& target, juce::String& error,
                    const std::function<void (float)>& progress)
{
    int status = 0;
    auto stream = juce::URL (base + path)
                      .createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                              .withExtraHeaders (headers())
                                              .withConnectionTimeoutMs (20000)
                                              .withStatusCode (&status));
    if (stream == nullptr || status != 200)
    {
        error = errorOf (stream != nullptr ? stream->readEntireStreamAsString() : juce::String(), status);
        return false;
    }
    auto part = target.getSiblingFile (target.getFileName() + ".part");
    part.deleteFile();
    {
        juce::FileOutputStream out (part);
        if (! out.openedOk())
        {
            error = juce::String::fromUTF8 ("Не получилось записать файл на диск: ") + part.getFullPathName();
            return false;
        }
        auto total = stream->getTotalLength();
        juce::HeapBlock<char> chunk (1 << 16);
        juce::int64 done = 0;
        for (;;)
        {
            auto n = stream->read (chunk, 1 << 16);
            if (n <= 0)
                break;
            out.write (chunk, (size_t) n);
            done += n;
            if (progress && total > 0)
                progress ((float) done / (float) total);
        }
        out.flush();
        if (total > 0 && done < total)
        {
            error = juce::String::fromUTF8 ("Связь оборвалась — файл скачался не целиком");
            part.deleteFile();
            return false;
        }
    }
    target.deleteFile();
    return part.moveFileTo (target);
}
