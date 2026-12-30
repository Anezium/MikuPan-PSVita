#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_MIKUPAN_I18N_H
#define MIKUPAN_MIKUPAN_I18N_H

#if defined(__cplusplus) && defined(MIKUPAN_VITA_EMBEDDED_CHINESE_UI)
#include <vector>
#endif

MIKUPAN_NAMESPACE_BEGIN

#ifdef __cplusplus
MIKUPAN_EXTERN_C {
#endif

/* Returns the translation for msgid in the current UI language (see
 * MikuPan_GetUiLanguage). Translations are loaded on first use from
 * resources/lang/<code>.po (fr/de/es/it) and cached in memory.
 *
 * Falls back to msgid itself when the current language is English, the
 * .po file for that language is missing, or msgid has no entry in it -
 * so callers can always pass the English string as msgid and get a sane
 * result even before every language is fully translated.
 */
const char *MikuPan_Translate(const char *msgid);

/* Drops every cached translation table so the next MikuPan_Translate call
 * reloads the .po files from disk. Useful for iterating on translations
 * without restarting the game.
 */
void MikuPan_TranslationsReset(void);

#ifdef __cplusplus
}
#ifdef MIKUPAN_VITA_EMBEDDED_CHINESE_UI
bool MikuPan_LoadEmbeddedChineseAsset(const char *relative_path,
                                      std::vector<unsigned char> &out);
#endif
#endif


MIKUPAN_NAMESPACE_END
#endif
