#pragma once
#include "util.h"

// Cores da interface. São variáveis para que o tema mude sem reiniciar o app.
namespace vf {

struct Theme {
    const wchar_t *name, *desc;
    bool light;
    UINT32 bg, panel, panel2, line, text, dim, accent, violet, cyan, warn, bad, ink;
    UINT32 edge, muted, off, knob, side, pick, accent2, shade, soft, onViolet;
};

// ink: texto sobre accent e bad. onViolet: texto sobre violet.
inline const Theme kThemes[] = {
    {L"Volt", L"O visual original: azul-noite com verde elétrico.", false,
     0x080B14, 0x10162A, 0x18203A, 0x26304F, 0xE9EDF7, 0x94A0BE, 0xC8FF3D, 0x8468FF, 0x4DDCFF, 0xFFB454, 0xFF5C78, 0x0A0D18,
     0x3A466E, 0x66718F, 0x34405F, 0xC4CCE0, 0x0B101E, 0x1B2244, 0x6F8F2A, 0x04060C, 0xB9C3DB, 0xFFFFFF},
    {L"Escuro", L"Cinza neutro, com cores discretas.", false,
     0x121316, 0x1C1D21, 0x282A30, 0x383B43, 0xECEDEF, 0xA0A4AE, 0x4CC38A, 0x6E74E0, 0x6CC7E8, 0xF0B35A, 0xF2707F, 0x08130D,
     0x4B4F5A, 0x747986, 0x454953, 0xCDD0D6, 0x17181B, 0x25262F, 0x3A7A5B, 0x060607, 0xC3C6CD, 0xFFFFFF},
    {L"Claro", L"Fundo claro, para ambientes bem iluminados.", true,
     0xF3F5FA, 0xFFFFFF, 0xE8ECF4, 0xCBD2E1, 0x161B2C, 0x525C75, 0x2B7518, 0x5B3FD6, 0x0A7391, 0x985200, 0xBF2039, 0xFFFFFF,
     0xA3AEC6, 0x7A849B, 0xA3ACC0, 0xFFFFFF, 0xE9EDF5, 0xEEEBFC, 0x9CC48F, 0x1A2033, 0x3B4560, 0xFFFFFF},
    {L"Neon", L"Roxo profundo com ciano e magenta.", false,
     0x0B0414, 0x170A28, 0x24103D, 0x47206E, 0xF6EDFF, 0xB49CD0, 0x19F0FF, 0xD020A8, 0x9D8CFF, 0xFFC24B, 0xFF5C7A, 0x05121A,
     0x63309A, 0x8A6FA8, 0x4B2B70, 0xDCC8F2, 0x10061D, 0x331452, 0x12808A, 0x05010A, 0xD3BFE8, 0xFFFFFF}};
constexpr int kThemeCount = 4, kThemeDefault = 1, kThemeWindows = 4;  // kThemeWindows: segue o modo claro ou escuro do Windows

inline UINT32 BG, PANEL, PANEL2, LINE, TEXT, DIM, VOLT, VIOLET, CYAN, WARN, BAD, INK, EDGE, MUTED, OFF, KNOB, SIDE, PICK, VOLT2, SHADE, SOFT, ON_VIOLET;

inline int resolveTheme(int choice) {
    if (choice != kThemeWindows) return choice >= 0 && choice < kThemeCount ? choice : kThemeDefault;
    DWORD light = 0;
    regGetDword(L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", light);
    return light ? 2 : 1;
}

inline const Theme& useTheme(int choice) {
    const Theme& t = kThemes[resolveTheme(choice)];
    BG = t.bg; PANEL = t.panel; PANEL2 = t.panel2; LINE = t.line; TEXT = t.text; DIM = t.dim; VOLT = t.accent; VIOLET = t.violet; CYAN = t.cyan; WARN = t.warn; BAD = t.bad; INK = t.ink;
    EDGE = t.edge; MUTED = t.muted; OFF = t.off; KNOB = t.knob; SIDE = t.side; PICK = t.pick; VOLT2 = t.accent2; SHADE = t.shade; SOFT = t.soft; ON_VIOLET = t.onViolet;
    return t;
}

}  // namespace vf
