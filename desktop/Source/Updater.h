#pragma once
#include <juce_core/juce_core.h>
#include <functional>

// Обновление программы. Сайт говорит, какая версия последняя
// (/api/desktop/latest, сами файлы -- в релизах GitHub). Новая версия
// скачивается рядом с программой как «… .exe.new», проверяется (размер,
// SHA-256, заголовок MZ) и ставится заменой файла: запущенный .exe в
// Windows нельзя перезаписать, но можно переименовать -- старый уходит
// в «… .exe.old» и удаляется при следующем запуске.
//
// Все вызовы, кроме install/cleanup, блокирующие -- только из фонового потока.
namespace updater
{
struct Release
{
    juce::String version, url, sha256, notes;
    juce::int64 size = 0;
};

// "0.10.0" новее "0.9.3"? (числа, а не строки)
bool newer (const juce::String& candidate, const juce::String& current);

// Спросить сайт. false -- не вышло (error -- почему)
bool check (const juce::String& base, Release& out, juce::String& error);

// Скачать и проверить в target (рядом с exe: «… .exe.new»)
bool fetch (const Release& r, const juce::File& target, juce::String& error,
            const std::function<void (float)>& progress = {});

// Поставить: exe -> exe.old, fresh -> exe. Не вышло -- всё как было.
bool install (const juce::File& exe, const juce::File& fresh, juce::String& error);

// После запуска новой версии -- убрать «.old» и недокачанное
void cleanup (const juce::File& exe);

inline juce::File pendingFile (const juce::File& exe) { return exe.getSiblingFile (exe.getFileName() + ".new"); }
inline juce::File oldFile (const juce::File& exe) { return exe.getSiblingFile (exe.getFileName() + ".old"); }
}
