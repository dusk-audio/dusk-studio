#include "DuskTheme.h"

#include <algorithm>
#include <cstdint>

namespace duskstudio::imgui
{
namespace
{
bool useLightAppearance = false;
unsigned int lightTint = kDefaultLightTint;

constexpr unsigned int argb (std::uint32_t value)
{
    return IM_COL32 ((value >> 16) & 0xff, (value >> 8) & 0xff, value & 0xff,
                     (value >> 24) & 0xff);
}

ConsolePalette buildPalette()
{
    ConsolePalette p {};

    // Panels and shell: ChannelStripComponent::paint() and the look-and-feel's
    // Slider::backgroundColourId / outline pair.
    p.stripFill   = argb (0xff1a1a1c);
    p.stripBorder = argb (0xff2a2a2e);
    p.consoleBack = argb (0xff121214);
    p.focusRing   = argb (0xffd0a050);
    p.trackColour = argb (0xffc06848);

    // Module panels.
    p.moduleRim    = argb (0xff62686a);
    p.moduleRule   = argb (0xff48564a);
    p.moduleInk    = argb (0xffe4e8e5);
    p.moduleDimInk = argb (0xff8f9793);
    p.moduleKnob   = argb (0xff596064);
    p.eqAccent     = argb (0xff80c090);
    p.compGold     = argb (0xffd09060);  // fourKColors::kCompGold
    p.sendPurple   = argb (0xff9080c0);  // fourKColors::kSendPurple

    // EQ band bodies: sslEqColors.
    p.hfRed       = argb (0xffc44444);
    p.hmGreen     = argb (0xff5fa55f);
    p.lmBlue      = argb (0xff5878b0);
    p.lfGraphite  = argb (0xff5a5a62);
    p.filterWhite = argb (0xffe0e0e4);
    p.lfGreen     = argb (0xff5c9a5c);  // fourKColors::kLfGreen
    p.panRed      = argb (0xffc04040);
    p.panCyan     = argb (0xff70b8c0);  // fourKColors::kPanCyan
    p.panCaption  = argb (0xffe07070);

    p.auxFill[0]    = argb (0xff5a8ad0);
    p.auxFill[1]    = argb (0xff9080c0);
    p.auxFill[2]    = argb (0xffe0c050);
    p.auxFill[3]    = argb (0xff60c060);
    p.auxPreOutline = argb (0xffffc060);

    p.busColour[0] = argb (0xff5a8ad0);
    p.busColour[1] = argb (0xffe0c050);
    p.busColour[2] = argb (0xff60c060);
    p.busColour[3] = argb (0xffc06888);

    p.armOn        = argb (0xffd03030);
    p.armOffText   = argb (0xffd06060);
    p.muteOn       = argb (0xffff4500);  // Colours::orangered
    // Colours::yellow.darker (0.2f), which scales by 1/1.2 rather than by 0.8.
    p.soloOn       = argb (0xffd4d400);
    p.phaseOn      = argb (0xff70c0d0);
    p.printOn      = argb (0xffd09060);
    p.insertText   = argb (0xff9080c0);
    p.ioText       = argb (0xffa0a8b8);
    p.autoReadOn   = argb (0xff20603a);
    p.autoReadText = argb (0xffd0e8d0);
    p.eqTypeChip   = argb (0xff5a3a20);
    p.compLabel    = argb (0xffb07050);

    auto& w = p.widgets;
    w.panelFill   = p.stripFill;
    w.panelBorder = p.stripBorder;
    w.background  = p.consoleBack;

    w.knobFill          = p.filterWhite;
    w.knobOutline       = argb (0xff404048);
    // The tick dots render as grey specks half hidden at the dome's rim, not as the full
    // light marker colour.
    w.knobTick          = argb (0xff8a8a92);
    w.knobPointer       = argb (0xffffffff);
    w.knobPointerShadow = argb (0xff0c0c0e);

    w.textDim      = argb (0xff8e9298);
    w.textValue    = argb (0xffd8d8d8);
    w.textBright   = argb (0xffffffff);
    w.textOn       = argb (0xff121214);
    w.textBypassed = argb (0xff77777f);

    w.buttonOff   = argb (0xff202024);
    w.buttonPanel = argb (0xff222226);

    w.pillFill    = argb (0xff202024);
    w.pillBorder  = argb (0xff55555c);
    w.pillDivider = argb (0xff4a4a50);
    w.ledRing     = argb (0xff09090b);
    w.ledOff      = argb (0xff29292e);

    w.meterBack    = argb (0xff060608);
    w.meterBorder  = argb (0xff2a2a30);
    w.meterSegment = argb (0xff020203);
    w.meterLow     = argb (0xff20d040);
    w.meterMid     = argb (0xfff0e020);
    w.meterHigh    = argb (0xffff2020);
    w.peakTick     = argb (0xfff0f0f0);
    w.peakTickHot  = argb (0xffff8080);

    w.trackFill   = argb (0xff0a0a0c);
    w.trackBorder = p.stripBorder;
    w.capTop      = argb (0xffe2dccb);
    w.capUpper    = argb (0xffcfc8b8);
    w.capMid      = argb (0xff9d958a);
    w.capBottom   = argb (0xffb8b0a0);
    w.capGroove   = argb (0xff202018);
    w.capRim      = argb (0xff0a0a0a);
    w.tickLabel   = argb (0xffb8b8c0);

    w.grBack   = argb (0xff141418);
    w.grLow    = DuskWidgets::brighter (p.compGold, 0.25f);
    w.grHigh   = DuskWidgets::brighter (p.hfRed, 0.10f);
    w.grHandle = p.compGold;

    w.fieldFill = w.buttonOff;
    w.fieldText = w.textBright;

    return p;
}

ConsolePalette buildLightPalette()
{
    ConsolePalette p = buildPalette();
    // Preserve light selections exactly. Mix darker tints towards white to keep
    // the black graduations and muted labels legible.
    const auto lowest = std::min ({ lightTint >> 16, (lightTint >> 8) & 255u, lightTint & 255u });
    const float lift = lowest < 170 ? float (170 - lowest) / float (255 - lowest) : 0.0f;
    p.stripFill    = DuskWidgets::lerpColour (argb (0xff000000u | lightTint), IM_COL32_WHITE, lift);
    p.moduleInk    = argb (0xff141517);
    p.consoleBack  = DuskWidgets::lerpColour (p.stripFill, p.moduleInk, 0.25f);
    p.stripBorder  = argb (0xff6a6a6d);
    p.focusRing    = argb (0xff66420f);
    p.moduleRim    = argb (0xff545658);
    p.moduleRule   = argb (0xff616467);
    p.moduleDimInk = argb (0xff373b3d);
    p.eqAccent     = argb (0xff1b472a);
    p.compGold     = argb (0xff5e3818);
    p.sendPurple   = argb (0xff4b2d68);
    p.lfGreen      = argb (0xff174026);
    p.panCyan      = argb (0xff16454c);
    p.panCaption   = argb (0xff631c24);
    p.armOffText   = argb (0xff651a20);
    p.insertText   = argb (0xff43255c);
    p.ioText       = argb (0xff303941);
    p.compLabel    = argb (0xff5b2b19);

    auto& w = p.widgets;
    w.panelFill    = p.stripFill;
    w.panelBorder  = p.stripBorder;
    w.background   = p.consoleBack;
    w.knobTick     = IM_COL32_BLACK;
    w.textDim      = p.moduleDimInk;
    w.textValue    = p.moduleInk;
    w.textBright   = argb (0xff101113);
    w.textBypassed = argb (0xff404346);
    w.buttonOff    = DuskWidgets::lerpColour (p.stripFill, IM_COL32_WHITE, 0.36f);
    w.buttonPanel  = w.buttonOff;
    w.pillFill     = w.buttonOff;
    w.pillBorder   = p.moduleRim;
    w.pillDivider  = p.moduleRule;
    w.pillTextBare = p.moduleDimInk;
    w.ledOff       = argb (0xff535955);
    w.trackBorder  = p.stripBorder;
    w.tickLabel    = p.moduleInk;
    w.fieldFill    = DuskWidgets::lerpColour (p.stripFill, IM_COL32_WHITE, 0.56f);
    w.fieldText    = w.textBright;
    return p;
}

ConsolePalette& lightPalette()
{
    static ConsolePalette bright = buildLightPalette();
    return bright;
}
} // namespace

const ConsolePalette& consolePalette()
{
    return consolePalette (useLightAppearance);
}

const ConsolePalette& consolePalette (bool light)
{
    static const ConsolePalette dark = buildPalette();
    return light ? lightPalette() : dark;
}

bool lightAppearance() noexcept { return useLightAppearance; }
void setLightAppearance (bool light) noexcept { useLightAppearance = light; }
unsigned int lightTintRgb() noexcept { return lightTint; }

void setLightTintRgb (unsigned int rgb) noexcept
{
    lightTint = rgb & 0xffffffu;
    lightPalette() = buildLightPalette();
}

bool isLightTheme (const DuskWidgets::Theme& theme) noexcept
{
    return &theme == &consolePalette (true).widgets;
}

DuskWidgets::ButtonStyle automationModeStyle (int mode, const DuskWidgets::Theme& theme)
{
    const bool light = isLightTheme (theme);
    const auto& palette = consolePalette (light);
    DuskWidgets::ButtonStyle style;
    style.fontSize = 9.0f;
    switch (mode)
    {
        case 1: style.offFill = palette.autoReadOn; style.offText = palette.autoReadText; break;
        case 2: style.offFill = IM_COL32 (0x80, 0x30, 0x20, 0xff); style.offText = IM_COL32 (0xf0, 0xd0, 0xc8, 0xff); break;
        case 3: style.offFill = IM_COL32 (0x80, 0x60, 0x20, 0xff); style.offText = IM_COL32 (0xf0, 0xe0, 0xc0, 0xff); break;
        default:
            // Clear, not zero: zero would take the kit's default fill.
            style.offFill = IM_COL32 (0xff, 0xff, 0xff, 0x00);
            style.offText = light ? palette.moduleDimInk : IM_COL32 (0x70, 0x70, 0x74, 0xff);
            style.border = false;
            break;
    }
    return style;
}
} // namespace duskstudio::imgui
