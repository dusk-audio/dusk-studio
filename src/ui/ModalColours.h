#pragma once

#include <cstdint>

#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "imgui/DuskTheme.h"
#endif

namespace duskstudio::modalcolours
{
enum Role { panel, border, text, muted, button, field, accent, caution, danger };

inline std::uint32_t argb (Role role, std::uint32_t dark)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! imgui::lightAppearance()) return dark;
    const auto& palette = imgui::consolePalette (true);
    const auto& theme = palette.widgets;
    switch (role)
    {
        case panel:    return imgui::opaqueArgb (theme.panelFill);
        case border:   return imgui::opaqueArgb (theme.panelBorder);
        case text:     return imgui::opaqueArgb (theme.textBright);
        case muted:    return imgui::opaqueArgb (theme.textDim);
        case button:   return imgui::opaqueArgb (theme.buttonOff);
        case field:    return imgui::opaqueArgb (theme.fieldFill);
        case accent:   return 0xff305a82;
        case caution:  return 0xff7a4300;
        case danger:   return 0xffa01018;
    }
   #else
    (void) role;
   #endif
    return dark;
}
} // namespace duskstudio::modalcolours
