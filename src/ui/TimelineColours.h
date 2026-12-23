#pragma once

#include "../foundation/Argb.h"

#include <cstdint>

#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "imgui/DuskTheme.h"
#endif

namespace duskstudio
{
// The timeline's colours as ARGB, expanded and folded into its ribbon. The values
// written here are Dark's; Light starts from the console's light palette.
struct TimelineColours
{
    bool light = false;
    std::uint32_t background = 0xff0e0e10;
    std::uint32_t ruler = 0xff181820;
    std::uint32_t rulerEdge = 0xff2a2a30;
    std::uint32_t barTick = 0xff707074;
    std::uint32_t beatTick = 0xff3a3a40;
    std::uint32_t evenRow = 0xff141418;
    std::uint32_t oddRow = 0xff101014;
    std::uint32_t columnEdge = 0xff2a2a32;
    std::uint32_t name = 0xffd0d0d0;
    std::uint32_t selectedName = 0xffffffff;
    std::uint32_t nameField = 0xff15151c;
    std::uint32_t button = 0xff3c3c48;
    std::uint32_t buttonText = 0xffffffff;
    std::uint32_t badge = 0x8c000000;
    std::uint32_t badgeText = 0xffa0c0e0;
    std::uint32_t gainUp = 0xffffd060;
    std::uint32_t gainDown = 0xff70c0ff;
    std::uint32_t waveform = 0xffe7eff7;
    std::uint32_t label = 0xebffffff;
    std::uint32_t labelShadow = 0x8c000000;
    std::uint32_t selectedRim = 0xd9ffffff;
    std::uint32_t fade = 0xd9ffff00;
    std::uint32_t crossfade = 0xe6ffff00;
    std::uint32_t crossfadeFill = 0x22ffffff;
    std::uint32_t automation = 0xd97fdfff;
    std::uint32_t loop = 0xff3aa860;
    std::uint32_t punch = 0xffd05a5a;
    std::uint32_t rulerSelection = 0xffd0d0d8;
    std::uint32_t playhead = 0xffe04040;
    std::uint32_t fadeGuide = 0xd95ad6e0;
    std::uint32_t accent = 0xff70b0e0;
    std::uint32_t tempo = 0xffd0a050;
    float markerLineAlpha = 0.35f;

    std::uint32_t ribbon = 0xff15151a;
    std::uint32_t ribbonEdge = 0xff32323a;
    std::uint32_t ribbonLine = 0xff3a3a44;
    std::uint32_t ribbonEnd = 0xff90a0b0;

    TimelineColours() = default;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    explicit TimelineColours (const DuskWidgets::Theme& theme)
        : light (imgui::isLightTheme (theme))
    {
        if (! light) return;
        background = imgui::opaqueArgb (theme.panelFill);
        ruler = background;
        rulerEdge = columnEdge = imgui::opaqueArgb (theme.panelBorder);
        barTick = imgui::opaqueArgb (theme.textDim);
        beatTick = imgui::opaqueArgb (theme.pillDivider);
        evenRow = imgui::opaqueArgb (theme.fieldFill);
        oddRow = imgui::opaqueArgb (theme.buttonOff);
        name = imgui::opaqueArgb (theme.textDim);
        selectedName = imgui::opaqueArgb (theme.textBright);
        nameField = 0xff2f5d86;
        button = imgui::opaqueArgb (theme.buttonOff);
        buttonText = imgui::opaqueArgb (theme.textBright);
        badge = 0xb4ffffff;
        badgeText = 0xff22558a;
        gainUp = 0xff7a4300;
        gainDown = 0xff22558a;
        waveform = 0xff22303c;
        label = 0xf0101113;
        labelShadow = 0x99ffffff;
        selectedRim = 0xe6101113;
        fade = crossfade = 0xff9a4a00;
        crossfadeFill = 0x22000000;
        automation = 0xff0f6a86;
        loop = 0xff1f7a40;
        punch = 0xffb03030;
        rulerSelection = 0xff30343a;
        playhead = 0xffc01818;
        fadeGuide = 0xff0b7285;
        accent = 0xff22558a;
        tempo = 0xff704810;
        markerLineAlpha = 0.75f;
        ribbon = evenRow;
        ribbonEdge = rulerEdge;
        ribbonLine = beatTick;
        ribbonEnd = barTick;
    }
    static TimelineColours current() { return TimelineColours (imgui::consolePalette().widgets); }
   #else
    static TimelineColours current() { return {}; }
   #endif

    // A region's body, from its own colour or its track's. MIDI is paler than audio.
    std::uint32_t regionFill (std::uint32_t colour, bool midi, bool selected, bool muted) const noexcept
    {
        using namespace dusk::argb;
        auto fill = scaleHsv (colour, light ? (midi ? 0.6f : 1.0f) : (midi ? 0.5f : 0.85f), 1.0f);
        if (light)
            fill = mix (fill, 0xffffffff, selected ? 0.15f : 0.45f);
        else
        {
            fill = scaleHsv (fill, 1.0f, midi ? 0.55f : 0.65f);
            if (selected) fill = brighter (fill, 0.30f);
        }
        return muted ? withAlpha (scaleHsv (fill, 0.20f, 1.0f), 0.45f) : fill;
    }
    std::uint32_t regionRim (std::uint32_t colour, bool midi, bool muted) const noexcept
    {
        return dusk::argb::withAlpha (light ? dusk::argb::scaleHsv (colour, 1.0f, 0.65f) : colour,
                                      ! midi ? 0.9f : muted ? 0.45f : 0.85f);
    }

    // A marker's tick or name on the folded timeline. The last one the playhead
    // passed stands out from the others.
    std::uint32_t ribbonMarker (std::uint32_t colour, bool current, float lift, float alpha) const noexcept
    {
        using namespace dusk::argb;
        if (light) return scaleHsv (colour, 1.0f, current ? 0.40f : 0.60f);
        return current ? brighter (colour, lift) : withAlpha (colour, alpha);
    }
};
} // namespace duskstudio
