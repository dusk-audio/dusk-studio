#pragma once

#include <DuskWidgets.hpp>
#include <cstdint>

namespace duskstudio::imgui
{
// The console palette, as the widget kit's theme tokens plus the accents the kit has
// no opinion about (band colours, aux fills, transport states).
//
// The values are the ones DuskStudioLookAndFeel paints with. They are written out here
// rather than read from it because that class is a JUCE LookAndFeel_V4 and this side of
// the tower is JUCE-free: reading it would couple a new file to the framework the tower
// is removing. The constant each value comes from is named beside it, so a palette
// change has one place to be mirrored to until the JUCE strip is gone and this becomes
// the only copy.
struct ConsolePalette
{
    DuskWidgets::Theme widgets;

    unsigned int stripFill;
    unsigned int stripBorder;
    unsigned int consoleBack;
    unsigned int focusRing;
    unsigned int trackColour;

    // A module draws no fill of its own: it sits on the strip, inside this rim.
    unsigned int moduleRim;
    unsigned int moduleRule;
    unsigned int moduleInk;
    unsigned int moduleDimInk;
    unsigned int moduleKnob;
    unsigned int eqAccent;
    unsigned int compGold;
    unsigned int sendPurple;

    unsigned int hfRed;
    unsigned int hmGreen;
    unsigned int lmBlue;
    unsigned int lfGraphite;
    unsigned int filterWhite;
    unsigned int lfGreen;
    unsigned int panRed;
    unsigned int panCyan;
    unsigned int panCaption;

    unsigned int auxFill[4];
    unsigned int auxPreOutline;
    unsigned int busColour[4];

    unsigned int armOn;
    unsigned int armOffText;
    unsigned int muteOn;
    unsigned int soloOn;
    unsigned int phaseOn;
    unsigned int printOn;
    unsigned int insertText;
    unsigned int ioText;
    unsigned int autoReadOn;
    unsigned int autoReadText;
    unsigned int eqTypeChip;
    unsigned int compLabel;
};

const ConsolePalette& consolePalette();
const ConsolePalette& consolePalette (bool light);
bool lightAppearance() noexcept;
void setLightAppearance (bool light) noexcept;
inline constexpr unsigned int kDefaultLightTint = 0xc9cfd1;
unsigned int lightTintRgb() noexcept;
void setLightTintRgb (unsigned int rgb) noexcept;
// Whether a panel draws with the Light palette. A panel that does not follow the
// Appearance setting stays dark while the console is Light, so a helper shared
// with one asks the theme it draws with, not lightAppearance().
bool isLightTheme (const DuskWidgets::Theme& theme) noexcept;

inline std::uint32_t opaqueArgb (ImU32 colour) noexcept
{
    return 0xff000000u | (((colour >> IM_COL32_R_SHIFT) & 255u) << 16)
                       | (((colour >> IM_COL32_G_SHIFT) & 255u) << 8)
                       | ((colour >> IM_COL32_B_SHIFT) & 255u);
}

// A strip's automation mode switch, the same on every strip: OFF reads as a plain
// label, so the foot of the strip stays uncrowded, and the other modes fill.
DuskWidgets::ButtonStyle automationModeStyle (int mode, const DuskWidgets::Theme& theme);
} // namespace duskstudio::imgui
