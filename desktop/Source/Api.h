#pragma once
#include <juce_core/juce_core.h>
#include <functional>

// Связь с сайтом: вход по коду из «Аккаунта», список треков, файлы.
// Все вызовы блокирующие -- только из фонового потока.
class Api
{
public:
    explicit Api (juce::String baseUrl = "https://naslux.ru") : base (std::move (baseUrl)) {}

    juce::String token;

    // Код вида ABCD-EFGH -> токен программы (пусто и error -- если не вышло)
    juce::String login (const juce::String& code, juce::String& error);
    // GET пути сайта с токеном -> JSON (void -- ошибка, текст в error)
    juce::var get (const juce::String& path, juce::String& error, int* status = nullptr);
    // POST формы с токеном (звёздочка) -> JSON
    juce::var post (const juce::String& path, const juce::StringPairArray& form, juce::String& error);
    // Скачать файл сайта; progress -- 0..1
    bool download (const juce::String& path, const juce::File& target, juce::String& error,
                   const std::function<void (float)>& progress = {});

private:
    juce::String base;
    juce::String headers() const;
    static juce::String errorOf (const juce::String& body, int status);
};
