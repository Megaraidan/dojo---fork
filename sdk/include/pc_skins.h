/* PC-only skin selection toggle. */
#ifndef PC_SKINS_H
#define PC_SKINS_H

#ifdef TARGET_PC
extern int g_pcSkinSelect;
#define PC_SKIN_SELECT (g_pcSkinSelect)
#else
#define PC_SKIN_SELECT 0
#endif

#endif /* PC_SKINS_H */