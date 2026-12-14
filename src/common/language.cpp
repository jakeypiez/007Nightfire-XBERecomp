#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>
#include <cstring>
#endif

#include <iterator>

#include "common/options.h"

namespace {

// in game::Options::language order after its 0, automatic
constexpr game::Language kLanguages[] = {game::kEnglish, game::kFrench, game::kGerman, game::kItalian,
                                         game::kSpanish, game::kDutch, game::kSwedish};

// the system display language when the game has it, else English
game::Language SystemLanguage() {
#ifdef _WIN32
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
        case LANG_FRENCH: return game::kFrench;
        case LANG_GERMAN: return game::kGerman;
        case LANG_ITALIAN: return game::kItalian;
        case LANG_SPANISH: return game::kSpanish;
        case LANG_DUTCH: return game::kDutch;
        case LANG_SWEDISH: return game::kSwedish;
        default: return game::kEnglish;
    }
#else
    int count = 0;
    SDL_Locale** locales = SDL_GetPreferredLocales(&count);
    game::Language lang = game::kEnglish;
    if (locales) {
        for (int i = 0; i < count; i++) {
            if (!locales[i] || !locales[i]->language) continue;
            const char* l = locales[i]->language;
            if (std::strncmp(l, "fr", 2) == 0) { lang = game::kFrench; break; }
            if (std::strncmp(l, "de", 2) == 0) { lang = game::kGerman; break; }
            if (std::strncmp(l, "it", 2) == 0) { lang = game::kItalian; break; }
            if (std::strncmp(l, "es", 2) == 0) { lang = game::kSpanish; break; }
            if (std::strncmp(l, "nl", 2) == 0) { lang = game::kDutch; break; }
            if (std::strncmp(l, "sv", 2) == 0) { lang = game::kSwedish; break; }
            if (std::strncmp(l, "en", 2) == 0) { lang = game::kEnglish; break; }
        }
        SDL_free(locales);
    }
    return lang;
#endif
}

}  // namespace

uint32_t game::LanguageId(uint32_t setting) {
    if (setting == 0) return SystemLanguage();
    return setting <= std::size(kLanguages) ? kLanguages[setting - 1] : kEnglish;
}

uint32_t game::BootLanguage() {
    static const uint32_t language = LanguageId(Opt().language);
    return language;
}
