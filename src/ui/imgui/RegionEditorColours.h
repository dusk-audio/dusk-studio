#pragma once

#include "DuskTheme.h"
#include <cstdint>

namespace duskstudio::imgui
{
// Both region editors use ARGB for drawing and for session colours.
struct RegionEditorColours
{
    std::uint32_t background = 0xff181820;
    std::uint32_t iconRowFill = 0xff20202c;
    std::uint32_t headerFill = 0xff202028;
    std::uint32_t headerText = 0xffb0b0b8;
    std::uint32_t barLine = 0xff5a5a64;
    std::uint32_t beatLine = 0xff3c3c46;
    std::uint32_t waveformFill = 0xff80b0e0;
    std::uint32_t gainLine = 0xff80e070;
    std::uint32_t fadeStroke = 0xffe0c060;
    std::uint32_t editCursor = 0xffffd060;
    std::uint32_t playhead = 0xffffe8c0;
    std::uint32_t iconDisc = 0xff262630;
    std::uint32_t iconRim = 0xff3a3a44;
    std::uint32_t iconGlyph = 0xffd0d0d0;
    std::uint32_t readoutText = 0xffd0d0d8;
    std::uint32_t chaseOff = 0xff222226;
    std::uint32_t chaseTextOff = 0xff909094;
    std::uint32_t autoFill = 0xff282830;
    std::uint32_t scrollTrack = 0xff15151b;
    std::uint32_t scrollThumb = 0xff4a4a54;
    std::uint32_t range = 0xffffd060;
    std::uint32_t selection = 0xff80c0ff;
    std::uint32_t laneFill = 0xff1c1c24;
    std::uint32_t laneHeaderFill = 0xff24242e;
    std::uint32_t audition = 0xff60b0e0;
    std::uint32_t notice = 0xffe0a050;

    RegionEditorColours() = default;
    explicit RegionEditorColours (const DuskWidgets::Theme& theme)
    {
        if (! isLightTheme (theme)) return;
        background = opaqueArgb (theme.panelFill);
        iconRowFill = opaqueArgb (theme.panelFill);
        headerFill = opaqueArgb (theme.buttonOff);
        headerText = opaqueArgb (theme.textValue);
        barLine = opaqueArgb (theme.panelBorder);
        beatLine = opaqueArgb (theme.background);
        waveformFill = 0xff245581;
        gainLine = 0xff235e27;
        fadeStroke = 0xff84591a;
        editCursor = 0xff873f00;
        playhead = 0xff152a45;
        iconDisc = opaqueArgb (theme.fieldFill);
        iconRim = opaqueArgb (theme.pillBorder);
        iconGlyph = opaqueArgb (theme.textBright);
        readoutText = opaqueArgb (theme.textBright);
        chaseOff = opaqueArgb (theme.buttonOff);
        chaseTextOff = opaqueArgb (theme.textDim);
        autoFill = opaqueArgb (theme.buttonOff);
        scrollTrack = opaqueArgb (theme.buttonOff);
        scrollThumb = opaqueArgb (theme.pillBorder);
        range = 0xff9a5905;
        selection = 0xff22558a;
        laneFill = opaqueArgb (theme.fieldFill);
        laneHeaderFill = opaqueArgb (theme.buttonOff);
        audition = 0xff23557b;
        notice = 0xff633907;
    }
};
} // namespace duskstudio::imgui
