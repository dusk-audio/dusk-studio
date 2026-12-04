#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "CompressorNeedle.h"
#include "RepaintGate.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace duskstudio
{
using SplitModuleTextButtonBase = juce::TextButton;

class SplitModuleButton final : public juce::Component,
                                public juce::SettableTooltipClient
{
    using Colour = juce::Colour;
    using Gradient = juce::ColourGradient;
    using Font = juce::Font;
    using FontOptions = juce::FontOptions;
    using Graphics = juce::Graphics;
    using Justification = juce::Justification;
    using MouseEvent = juce::MouseEvent;
    using ModifierKeys = juce::ModifierKeys;
    template <typename Coordinate> using Rectangle = juce::Rectangle<Coordinate>;
    using String = juce::String;
    using Slider = juce::Slider;
    using Label = juce::Label;
    using Button = juce::Button;
    using ButtonLookAndFeel = juce::LookAndFeel_V4;
    using Point = juce::Point<float>;

public:
    using StateCallback = std::function<bool()>;
    using ActionCallback = std::function<void()>;

    // Input and accessibility for a button whose face is painted by its parent.
    class ButtonHitTarget : public SplitModuleTextButtonBase
    {
    public:
        using SplitModuleTextButtonBase::SplitModuleTextButtonBase;

    private:
        void paintButton (Graphics&, bool, bool) override {}
    };

    class CompressorKnob final : public Slider
    {
    public:
        CompressorKnob() : Slider (RotaryHorizontalVerticalDrag, NoTextBox) {}

        bool returningToDefault() const noexcept { return resetting; }

        void mouseDown (const MouseEvent& event) override
        {
            resetting = event.mods.withoutMouseButtons() == ModifierKeys::altModifier;
            Slider::mouseDown (event);
            resetting = false;
        }

        void mouseDoubleClick (const MouseEvent& event) override
        {
            resetting = true;
            Slider::mouseDoubleClick (event);
            resetting = false;
        }

    private:
        bool resetting = false;
    };

    struct CompressorPrimary
    {
        CompressorKnob knob;
        Label label;
    };

    explicit SplitModuleButton (String moduleLabel = {})
        : indicatorButton (*this, true, false),
          editorButton (*this, false, true),
          label (std::move (moduleLabel))
    {
        addAndMakeVisible (indicatorButton);
        addAndMakeVisible (editorButton);
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        Component::setTitle (label + " module");
        setAccessibleLabels();

        indicatorButton.onClick = [this]
        {
            const auto callback = toggleBypassFn;
            if (callback) callback();
            refresh();
        };
        editorButton.onClick = [this]
        {
            const auto callback = openEditorFn;
            if (callback) callback();
        };
    }

    void setCallbacks (StateCallback getBypassed,
                       ActionCallback toggleBypass,
                       ActionCallback openEditor,
                       ActionCallback openContextMenu)
    {
        isBypassedFn = std::move (getBypassed);
        toggleBypassFn = std::move (toggleBypass);
        openEditorFn = std::move (openEditor);
        openContextMenuFn = std::move (openContextMenu);
        paintedBypassed.forget();
        refresh();
    }

    void setLabelText (String newLabel)
    {
        if (label == newLabel) return;
        label = std::move (newLabel);
        if (! hasCustomAccessibilityTitle)
            Component::setTitle (label + " module");
        setAccessibleLabels();
        repaint();
    }

    String displayedLabel() const
    {
        return compressorFace ? String (faceColours (*compressorFace).title) : label;
    }

    void setCompressorFace (CompressorFace face)
    {
        if (compressorFace == face) return;
        compressorFace = face;
        repaint();
    }

    static constexpr int kCompressorFaceHeight = 140;

    static constexpr int compactCompressorHeight (int width) noexcept
    {
        return width < 100 ? 32 : 20;
    }

    static Rectangle<int> outputVuBounds (Rectangle<int>& stripArea, bool compact)
    {
        const int height = compact ? 76 : 90;
        const auto slot = stripArea.removeFromTop (height);
        stripArea.removeFromTop (4);
        return slot.reduced (4, 0);
    }

    static Rectangle<int> compressorHeaderBounds (Rectangle<int> plate)
    {
        return plate.reduced (3, 2).withHeight (16);
    }

    static Rectangle<int> compressorMeterBounds (Rectangle<int> plate)
    {
        static constexpr int meterWidth = 96;
        static constexpr int meterHeight = 44;
        const auto slot = plate.reduced (6, 0).withY (plate.getY() + 19).withHeight (47);
        const int width = std::min (slot.getWidth(), meterWidth);
        const int height = (width * meterHeight + meterWidth / 2) / meterWidth;
        return slot.withSizeKeepingCentre (width, height);
    }

    // A new reading changes only the meter's row, which holds the VCA's
    // threshold jewels too, and the footer they move to on a narrow face.
    void repaintCompressorReading (Component& owner, Rectangle<int> plate) const
    {
        const auto meter = compressorMeterBounds (plate);
        owner.repaint (plate.withY (meter.getY()).withHeight (meter.getHeight()));
        if (compressorFace == CompressorFace::vca)
            owner.repaint (compressorFooter (plate));
    }

    static Rectangle<int> compressorControlCell (Rectangle<int> plate, int column, int columns)
    {
        const auto row = plate.reduced (3, 0).withY (plate.getY() + 70).withHeight (44);
        const int start = row.getWidth() * column / columns;
        const int end = row.getWidth() * (column + 1) / columns;
        return { row.getX() + start, row.getY(), end - start, row.getHeight() };
    }

    static Rectangle<int> compressorFooter (Rectangle<int> plate)
    {
        return plate.reduced (6, 0).withY (plate.getY() + 116).withHeight (20);
    }

    static void layoutCompressorRatio (Rectangle<int> plate, Slider& knob, Label& label)
    {
        auto row = compressorFooter (plate);
        label.setBounds (row.removeFromLeft (26));
        knob.setBounds (row);
    }

    static void styleCompressorRatio (Slider& knob, Label& label)
    {
        auto& style = ratioBankStyle();
        knob.setLookAndFeel (&style);
        knob.setTextBoxStyle (Slider::NoTextBox, true, 0, 0);
        knob.setWantsKeyboardFocus (true);
        knob.addMouseListener (&style, false);
        label.setJustificationType (Justification::centredLeft);
    }

    static void layoutCompressorKnob (Rectangle<int> cell, Slider& knob, Label& label, int captionHeight = 10)
    {
        static constexpr int dialHeight = 24;
        label.setBounds (cell.removeFromTop (captionHeight));
        knob.setBounds (cell.removeFromTop (dialHeight + knob.getTextBoxHeight()));
    }

    static void styleOptoLimitSwitch (SplitModuleTextButtonBase& button)
    {
        static OptoLimitLookAndFeel style;
        button.setLookAndFeel (&style);
    }

    static void styleEqModeButton (SplitModuleTextButtonBase& button)
    {
        static EqModeLookAndFeel style;
        button.setRadioGroupId (1, juce::dontSendNotification);
        button.setLookAndFeel (&style);
    }

    // A compact meter is part of this button. The full meter belongs to the
    // faceplate drawn by the strip, which can invalidate just that section.
    bool setCompressorReduction (float signedDb, std::optional<bool> aboveThreshold = std::nullopt,
                                 std::optional<float> needleDb = std::nullopt)
    {
        const bool bypassed = isBypassed();
        const auto nowAbove = ! bypassed && compressorFace == CompressorFace::vca
            ? aboveThreshold : std::nullopt;
        const int reduction = bypassed || ! std::isfinite (signedDb) ? 0
            : static_cast<int> (std::lround (10.0f * std::clamp (-signedDb, 0.0f, 60.0f)));
        int needle = 0;
        if (! framed && compressorFace)
        {
            const auto face = *compressorFace;
            const bool vintage = face == CompressorFace::opto || face == CompressorFace::fet;
            const float fallback = bypassed ? 0.0f
                                  : face == CompressorFace::bus ? -signedDb : signedDb;
            const float db = needleDb.value_or (fallback);
            const float reading = bypassed && face == CompressorFace::fet ? -120.0f
                                : vintage ? std::min (db, 0.0f) : db;
            needle = static_cast<int> (std::lround (kNeedleSteps * compressorNeedlePosition (face, reading)));
        }
        if (meterBypassed == bypassed
            && (framed ? reductionTenths == reduction
                       : std::abs (needleStep - needle) < kNeedleRepaintSteps && vcaAboveThreshold == nowAbove))
            return false;
        reductionTenths = reduction;
        needleStep = needle;
        meterBypassed = bypassed;
        vcaAboveThreshold = nowAbove;
        if (framed && isShowing())
        {
            countGatedRepaint();
            repaint();
        }
        return true;
    }

    CompressorPrimary& addCompressorPrimary (Component& parent, CompressorFace face = CompressorFace::bus)
    {
        auto& controls = primaryControls[static_cast<std::size_t> (face)];
        if (controls == nullptr)
        {
            controls = std::make_unique<CompressorPrimary>();
            parent.addAndMakeVisible (controls->knob);
            parent.addAndMakeVisible (controls->label);
        }
        return *controls;
    }

    CompressorPrimary* compressorPrimary (CompressorFace face = CompressorFace::bus) const noexcept
    {
        return primaryControls[static_cast<std::size_t> (face)].get();
    }

    void styleCompressorKnob (Slider& knob, Label& legend, bool ratioBank = false)
    {
        if (! compressorFace) return;
        const auto colours = faceColours (*compressorFace);
        knob.setColour (Slider::rotarySliderFillColourId, Colour (colours.knob));
        knob.setColour (Slider::textBoxTextColourId, Colour (colours.ink));
        legend.setColour (Label::textColourId, Colour (colours.ink));
        legend.setBorderSize ({ 0, 1, 0, 1 });
        legend.setMinimumHorizontalScale (0.55f);
        if (ratioBank)
            styleCompressorRatio (knob, legend);
        else
        {
            knob.getProperties().set ("dusk_compressorValueText", true);
            knob.setTextBoxStyle (Slider::TextBoxBelow, false, knob.getTextBoxWidth(), 10);
        }
    }

    void paintCompressorFace (Graphics& g, Rectangle<int> plate) const
    {
        if (! compressorFace || plate.isEmpty()) return;
        const auto face = *compressorFace;
        const auto panel = plate.toFloat().reduced (0.5f);
        paintFaceCoat (g, panel, face, false);

        const auto meter = compressorMeterBounds (plate);
        if (face == CompressorFace::vca)
            paintThresholdJewels (g, plate, meter);
        paintNeedleMeter (g, meter.toFloat(), face);
    }

    void setLabelCentreOffset (int offset)
    {
        if (labelCentreOffset == offset) return;
        labelCentreOffset = offset;
        repaint();
    }

    // A header inside a section's own box draws no pill of its own, so it
    // reads as part of that section. A button standing alone keeps its frame.
    void setFramed (bool shouldBeFramed)
    {
        if (framed == shouldBeFramed) return;
        framed = shouldBeFramed;
        repaint();
    }

    void setAccessibilityTitle (const String& newTitle)
    {
        hasCustomAccessibilityTitle = true;
        Component::setTitle (newTitle);
    }

    // Pull externally-mutated model state into the accessibility-facing
    // toggle and the state paint() draws. Owners call this from their
    // existing UI refresh timers.
    void refresh()
    {
        shownBypassed = isBypassed();
        syncIndicatorState();
        if (paintedBypassed.changed (shownBypassed ? 1.0f : 0.0f, 0.0f))
        {
            countGatedRepaint();
            repaint();
        }
    }

    // Compact-mode buttons go unrefreshed while hidden.
    void visibilityChanged() override
    {
        if (isVisible()) refresh();
    }

    void setTooltip (const String& newTooltip) override
    {
        juce::SettableTooltipClient::setTooltip (newTooltip);
        indicatorButton.setTooltip (newTooltip);
        editorButton.setTooltip (newTooltip);
    }

    void paint (Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat().reduced (0.75f);
        if (bounds.isEmpty()) return;

        const bool bypassed = shownBypassed;
        // One colour says "in" on every section, whatever the section's own.
        const Colour accent (0xff60d060);
        const auto indicatorArea = indicatorButton.getBounds().toFloat();
        const auto editorArea = editorButton.getBounds().toFloat();
        const bool compactCompressor = framed && compressorFace.has_value();
        const bool stackedMeter = compactCompressor && compactCompressorHeight (getWidth()) > 20;
        static constexpr float stackedHeaderHeight = 16.0f;

        if (framed && compressorFace)
            paintFaceCoat (g, bounds, *compressorFace, true);
        else if (framed)
        {
            g.setColour (Colour (0xff202024).withAlpha (0.92f));
            g.fillRoundedRectangle (bounds, 4.0f);
        }

        paintHitboxState (g, bounds, indicatorArea, indicatorButton);
        paintHitboxState (g, bounds, editorArea, editorButton);

        if (framed && ! compressorFace)
        {
            g.setColour (Colour (0xff4a4a50).withAlpha (0.55f));
            g.drawVerticalLine (indicatorButton.getRight(),
                                bounds.getY() + 3.0f,
                                bounds.getBottom() - 3.0f);
        }

        const auto indicatorRow = stackedMeter ? indicatorArea.withHeight (stackedHeaderHeight) : indicatorArea;
        auto indicatorSize = std::clamp (
            std::min (indicatorRow.getWidth() - 8.0f,
                      indicatorRow.getHeight() - 6.0f),
            5.0f, 9.0f);
        if (stackedMeter)
            indicatorSize = std::min (indicatorSize, std::max (1.0f, indicatorRow.getWidth() - 2.0f));
        const auto indicator = Rectangle<float> (
            indicatorSize, indicatorSize).withCentre (indicatorRow.getCentre());

        g.setColour (Colour (0xff09090b));
        g.fillEllipse (indicator.expanded (1.0f));
        if (bypassed)
        {
            g.setColour (Colour (0xff29292e));
            g.fillEllipse (indicator);
            g.setColour (Colour (0xff66666e));
            g.drawEllipse (indicator.reduced (0.5f), 1.0f);
        }
        else
        {
            g.setColour (accent);
            g.fillEllipse (indicator);
            g.setColour (accent.brighter (0.8f).withAlpha (0.55f));
            g.fillEllipse (indicator.reduced (indicatorSize * 0.32f)
                                    .translated (-indicatorSize * 0.10f,
                                                 -indicatorSize * 0.10f));
        }

        auto labelSpace = editorArea.reduced (stackedMeter ? 1.5f : 3.0f, 0.0f);
        if (stackedMeter)
        {
            labelSpace = labelSpace.withHeight (stackedHeaderHeight);
            const auto meterRow = bounds.withTrimmedTop (stackedHeaderHeight).reduced (1.25f, 0.35f);
            paintDigitalMeter (g, meterRow.withSizeKeepingCentre (std::min (54.0f, meterRow.getWidth()),
                                                                 meterRow.getHeight()));
        }
        else if (compactCompressor)
        {
            const float meterWidth = std::clamp (bounds.getWidth() * 0.295f, 25.0f, 47.0f);
            paintDigitalMeter (g, labelSpace.removeFromRight (meterWidth).reduced (0.0f, 2.0f));
            labelSpace.removeFromRight (3.0f);
        }

        // With no pill behind it the dim label sits on the section's own
        // colour, which on the master EQ's teal needs a lighter grey to read.
        g.setColour (compressorFace ? Colour (faceColours (*compressorFace).ink)
                                    : Colour (bypassed ? (framed ? 0xff77777f : 0xff9a9aa2) : 0xffffffff));
        g.setFont (Font (FontOptions (stackedMeter && getWidth() < 40 ? 8.0f : 10.5f, Font::bold)));

        // Centre on the strip while keeping the text inside the editor hitbox.
        const Point labelCentre (bounds.getCentreX() + static_cast<float> (labelCentreOffset),
                                 labelSpace.getCentreY());
        const auto labelArea = labelSpace.withCentre (labelCentre)
                                        .reduced (std::abs (labelCentre.x - labelSpace.getCentreX()), 0.0f);
        g.drawFittedText (displayedLabel(),
                          labelArea.toNearestInt(), Justification::centred, 1, stackedMeter ? 0.55f : 0.0f);

        if (framed && ! compressorFace)
        {
            g.setColour (Colour (0xff55555c));
            g.drawRoundedRectangle (bounds, 4.0f, 0.9f);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds();
        const int indicatorWidth = std::max (
            1, juce::roundToInt (static_cast<float> (area.getWidth()) * 0.20f));
        indicatorButton.setBounds (area.removeFromLeft (indicatorWidth));
        editorButton.setBounds (area);
    }

    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override
    {
        return std::make_unique<juce::AccessibilityHandler> (
            *this, juce::AccessibilityRole::group);
    }

private:
    struct FaceColours
    {
        const char* title;
        std::uint32_t top, bottom, rim, ink, knob;
        std::uint32_t glassTop, glassBottom, scale, needle;
    };

    static FaceColours faceColours (CompressorFace face) noexcept
    {
        switch (face)
        {
            case CompressorFace::opto:
                return { "OPTO", 0xffc1c3bc, 0xff969991, 0xffe4e4dc, 0xff20231e, 0xff3b3e36,
                         0xfff6ddaa, 0xffd4ad66, 0xff392e23, 0xff302219 };
            case CompressorFace::fet:
                return { "FET", 0xff30312c, 0xff1a1b17, 0xff57584d, 0xfff3ead7, 0xff4b4e44,
                         0xfff6dba3, 0xffbc8a4d, 0xff3b2c1d, 0xff35261a };
            case CompressorFace::vca:
                return { "VCA", 0xff363735, 0xff222422, 0xffaeb1a6, 0xfff0eee5, 0xffb8bcb6,
                         0xfff5db9e, 0xffcc9b53, 0xff125780, 0xff342b23 };
            case CompressorFace::bus:
            default:
                return { "COMP", 0xff646b61, 0xff42493f, 0xff949d8e, 0xfff0f1e9, 0xffb1baaa,
                         0xff282d26, 0xff111610, 0xffe2e9d9, 0xfff9f7dd };
        }
    }

    static void paintScrew (Graphics& g, float x, float y, Colour light)
    {
        g.setColour (Colour (0xff484c45));
        g.fillEllipse (x - 2.0f, y - 2.0f, 4.0f, 4.0f);
        g.setColour (light);
        g.fillEllipse (x - 1.5f, y - 1.5f, 3.0f, 3.0f);
        g.setColour (Colour (0xff4e514a));
        g.drawLine (x - 0.9f, y + 0.9f, x + 0.9f, y - 0.9f, 0.7f);
    }

    static void paintFaceCoat (Graphics& g, Rectangle<float> panel, CompressorFace face, bool compact)
    {
        const auto colours = faceColours (face);
        g.setGradientFill (Gradient (Colour (colours.top), panel.getX(), panel.getY(),
                                     Colour (colours.bottom), panel.getX(), panel.getBottom(), false));
        g.fillRoundedRectangle (panel, 2.0f);

        if (! compact && (face == CompressorFace::opto || face == CompressorFace::fet))
        {
            const auto step = face == CompressorFace::opto ? 2 : 4;
            for (int y = static_cast<int> (panel.getY()) + step; y < static_cast<int> (panel.getBottom()); y += step)
            {
                g.setColour (Colour (y % (step * 2) == 0 ? 0x13ffffff : 0x14000000));
                g.drawHorizontalLine (y, panel.getX() + 2.0f, panel.getRight() - 2.0f);
            }
        }

        if (face == CompressorFace::vca)
        {
            const auto sideWidth = compact ? 3.0f : 5.0f;
            for (float side : { panel.getX(), panel.getRight() - sideWidth })
            {
                g.setGradientFill (Gradient (Colour (0xffb17a47), side, panel.getY(),
                                             Colour (0xff593923), side + sideWidth, panel.getY(), false));
                g.fillRect (side, panel.getY(), sideWidth, panel.getHeight());
                g.setColour (Colour (0xff774a2d));
                g.fillRect (side + sideWidth * 0.38f, panel.getY() + 1.0f, 0.7f, panel.getHeight() - 2.0f);
            }
            g.setColour (Colour (0xffc2c3b7));
            g.fillRect (panel.getX() + sideWidth, panel.getY() + 0.5f, panel.getWidth() - 2.0f * sideWidth, 1.2f);
            g.fillRect (panel.getX() + sideWidth, panel.getBottom() - 1.7f, panel.getWidth() - 2.0f * sideWidth, 1.2f);
        }
        else
        {
            g.setColour (Colour (colours.rim));
            g.drawRoundedRectangle (panel, 2.0f, 0.9f);
        }

        if (compact) return;
        const auto inset = panel.reduced (6.0f, 0.0f);
        g.setColour (Colour (face == CompressorFace::opto ? 0xff81857c : 0xff696d61));
        g.drawHorizontalLine (static_cast<int> (panel.getY()) + 17, inset.getX(), inset.getRight());

        if (face == CompressorFace::opto)
        {
            for (float x : { inset.getX(), inset.getRight() })
            {
                paintScrew (g, x, panel.getY() + 24.0f, Colour (0xffa6aaa1));
                paintScrew (g, x, panel.getBottom() - 6.0f, Colour (0xffa6aaa1));
            }
        }
        else if (face == CompressorFace::bus)
        {
            g.setColour (Colour (0xffabb3a4).withAlpha (0.55f));
            g.drawRoundedRectangle (panel.reduced (3.0f, 3.0f), 1.5f, 0.8f);
        }
    }

    void paintDigitalMeter (Graphics& g, Rectangle<float> meter) const
    {
        if (meter.getWidth() < 14.0f || meter.getHeight() < 10.0f) return;
        g.setColour (Colour (0xff1a201a));
        g.fillRoundedRectangle (meter, 1.6f);
        g.setColour (Colour (0xff6a7567));
        g.drawRoundedRectangle (meter, 1.6f, 0.7f);

        const int amount = shownBypassed ? 0 : reductionTenths;
        auto inside = meter.reduced (2.0f, 2.0f);
        auto digits = inside.removeFromTop (inside.getHeight() - 3.0f);
        g.setColour (Colour (shownBypassed ? 0xffa5ada2 : 0xfff6f3e5));
        g.setFont (Font (FontOptions (8.0f, Font::bold)));
        if (digits.getWidth() >= 38.0f)
            g.drawFittedText ("GR", digits.removeFromLeft (12.0f).toNearestInt(), Justification::centredLeft, 1);
        const String reading = String (static_cast<double> (amount) / 10.0, 1) + " dB";
        g.drawFittedText (reading, digits.toNearestInt(), Justification::centredRight, 1,
                          digits.getWidth() < 25.0f ? 0.6f : 0.0f);

        static constexpr int segmentCount = 6;
        const float width = inside.getWidth() / static_cast<float> (segmentCount);
        const float progress = std::min (1.0f, static_cast<float> (amount) / 200.0f);
        for (int segment = 0; segment < segmentCount; ++segment)
        {
            const auto part = inside.removeFromLeft (width).withWidth (width - 0.7f);
            g.setColour (Colour (0xff4c554a));
            g.fillRect (part);
            const float fill = std::clamp (progress * segmentCount - static_cast<float> (segment), 0.0f, 1.0f);
            g.setColour (Colour (0xffefc574));
            g.fillRect (part.withWidth (part.getWidth() * fill));
        }
    }

    void paintNeedleMeter (Graphics& g, Rectangle<float> bezel, CompressorFace face) const
    {
        if (bezel.getWidth() < 26.0f || bezel.getHeight() < 20.0f) return;
        const auto colours = faceColours (face);
        g.setColour (Colour (0xff151713));
        g.fillRoundedRectangle (bezel, 2.0f);
        g.setColour (Colour (face == CompressorFace::opto ? 0xff56564d : 0xff717467));
        g.drawRoundedRectangle (bezel.reduced (0.5f), 1.8f, 0.9f);

        const auto glass = bezel.reduced (2.5f);
        const float light = meterBypassed ? 0.82f : 1.0f;
        g.setGradientFill (Gradient (Colour (colours.glassTop).withMultipliedBrightness (light),
                                     glass.getX(), glass.getY(),
                                     Colour (colours.glassBottom).withMultipliedBrightness (light),
                                     glass.getX(), glass.getBottom(), false));
        g.fillRoundedRectangle (glass, 1.0f);
        g.setColour (Colour (0x45473622));
        g.drawRoundedRectangle (glass.reduced (0.45f), 0.8f, 0.7f);

        const Point pivot (glass.getCentreX(), glass.getBottom() - 3.2f);
        const float halfSweep = compressorNeedleHalfSweep (face) * 0.01745329252f;
        const float spread = glass.getWidth() * 0.39f / std::sin (halfSweep);
        const float height = std::max (1.0f, glass.getHeight() - 15.0f);
        const auto point = [pivot, spread, height, halfSweep] (float fraction, float radius)
        {
            const float angle = (2.0f * fraction - 1.0f) * halfSweep;
            return Point (pivot.x + std::sin (angle) * spread * radius,
                          pivot.y - std::cos (angle) * height * radius);
        };

        auto previous = point (0.0f, 1.0f);
        g.setColour (Colour (colours.scale));
        for (int i = 1; i <= 20; ++i)
        {
            const auto p = point (static_cast<float> (i) / 20.0f, 1.0f);
            g.drawLine (previous.x, previous.y, p.x, p.y, 0.7f);
            previous = p;
        }

        g.setFont (Font (FontOptions (std::clamp (glass.getWidth() * 0.085f, 5.0f, 7.0f), Font::bold)));
        const auto drawTick = [&] (float db, const char* caption)
        {
            const auto p = point (compressorNeedlePosition (face, db), 1.0f);
            const float tickLength = caption != nullptr ? 3.1f : 1.7f;
            g.drawLine (p.x, p.y, p.x, p.y - tickLength, 0.7f);
            if (caption != nullptr)
            {
                const auto labelArea = Rectangle<float> (11.0f, 7.0f).withCentre ({ p.x, p.y - 6.5f });
                g.drawFittedText (caption, labelArea.toNearestInt(), Justification::centred, 1);
            }
        };
        if (face == CompressorFace::bus)
        {
            drawTick (0, "0"); drawTick (4, "4"); drawTick (8, "8");
            drawTick (12, "12"); drawTick (16, "16"); drawTick (20, "20");
        }
        else if (face == CompressorFace::vca)
        {
            drawTick (-40, "-40"); drawTick (-30, nullptr); drawTick (-20, "-20");
            drawTick (-10, nullptr); drawTick (0, "0"); drawTick (10, nullptr); drawTick (20, "+20");
        }
        else
        {
            drawTick (-20, "-20"); drawTick (-10, nullptr); drawTick (-5, "-5");
            drawTick (-3, nullptr); drawTick (0, "0"); drawTick (1, nullptr); drawTick (3, "+3");
        }

        g.setColour (Colour (colours.scale).withAlpha (0.82f));
        g.setFont (Font (FontOptions (7.0f, Font::bold)));
        const auto meterLabel = glass.withY (pivot.y - 9.5f).withHeight (7.0f);
        g.drawFittedText ("GR", meterLabel.toNearestInt(), Justification::centred, 1);

        const auto needle = point (static_cast<float> (needleStep) / kNeedleSteps, 0.93f);
        g.setColour (Colour (colours.needle));
        g.drawLine (pivot.x, pivot.y, needle.x, needle.y, 1.1f);
        g.fillEllipse (pivot.x - 1.3f, pivot.y - 1.3f, 2.6f, 2.6f);
    }

    void paintThresholdJewels (Graphics& g, Rectangle<int> plate, Rectangle<int> meter) const
    {
        const auto jewel = [&](auto cell, const char* mark, bool active, std::uint32_t on, std::uint32_t off)
        {
            cell = cell.withSizeKeepingCentre (cell.getWidth(), 18);
            g.setColour (Colour (faceColours (CompressorFace::vca).ink));
            g.setFont (Font (FontOptions (7.0f, Font::bold)));
            g.drawFittedText (mark, cell.removeFromTop (8), Justification::centred, 1, 0.55f);
            const auto lamp = Rectangle<float> (5.7f, 5.7f).withCentre (cell.getCentre().toFloat());
            g.setColour (Colour (0xff191b17));
            g.fillEllipse (lamp.expanded (0.65f));
            g.setColour (Colour (active ? on : off));
            g.fillEllipse (lamp);
            if (active)
            {
                g.setColour (Colour (0x8afff2cf));
                g.fillEllipse (lamp.reduced (1.6f).translated (-0.6f, -0.7f));
            }
        };
        const auto row = plate.reduced (5, 0).withY (meter.getY()).withHeight (meter.getHeight());
        auto below = row.withRight (meter.getX() - 2);
        auto above = row.withLeft (meter.getRight() + 2);
        if (std::min (below.getWidth(), above.getWidth()) < 17)
        {
            above = compressorFooter (plate);
            below = above.removeFromLeft (above.getWidth() / 2);
        }
        jewel (below, "BELOW", vcaAboveThreshold == false, 0xffffd159, 0xff615132);
        jewel (above, "ABOVE", vcaAboveThreshold == true, 0xffff5941, 0xff5b322b);
    }

    class EqModeLookAndFeel final : public ButtonLookAndFeel
    {
    public:
        void drawButtonBackground (Graphics& g, Button& button, const Colour&, bool over, bool down) override
        {
            if (over || down || button.hasKeyboardFocus (false))
            {
                g.setColour (Colour (down ? 0xff455847 : 0xff364237));
                g.fillRoundedRectangle (button.getLocalBounds().toFloat().reduced (1.0f), 2.0f);
            }
        }

        void drawButtonText (Graphics& g, SplitModuleTextButtonBase& button, bool, bool) override
        {
            const bool selected = button.getToggleState();
            auto cell = button.getLocalBounds().reduced (1, 0);
            const bool stacked = cell.getWidth() < 17;
            g.setFont (Font (FontOptions (stacked ? 8.5f : 10.0f, Font::bold)));
            const auto textWidth = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), button.getButtonText());
            const int width = std::min (cell.getWidth(), static_cast<int> (std::ceil (textWidth)) + 12);
            cell = cell.withSizeKeepingCentre (width, cell.getHeight());
            const auto lampCell = stacked ? cell.removeFromTop (7) : cell.removeFromLeft (9);
            const auto lamp = lampCell.toFloat().withSizeKeepingCentre (5.0f, 5.0f);
            g.setColour (Colour (selected ? 0xffa5e7aa : 0xff6e796d));
            if (selected) g.fillEllipse (lamp);
            else          g.drawEllipse (lamp, 0.8f);
            g.setColour (Colour (selected ? 0xfff3f5e9 : 0xffadb7a9));
            g.drawFittedText (button.getButtonText(), cell,
                              stacked ? Justification::centred : Justification::centredLeft, 1, 0.80f);
        }
    };

    class OptoLimitLookAndFeel final : public ButtonLookAndFeel
    {
    public:
        void drawButtonBackground (Graphics& g, Button& button, const Colour&, bool over, bool down) override
        {
            const auto bounds = button.getLocalBounds();
            const auto slot = bounds.withSizeKeepingCentre (32, 11).toFloat();
            const bool limit = button.getToggleState();
            g.setColour (Colour (0xff343737));
            g.fillRoundedRectangle (slot, 2.0f);
            g.setColour (Colour (0xff62665f));
            g.drawRoundedRectangle (slot.reduced (0.4f), 1.6f, 0.8f);

            const auto travel = slot.reduced (2.0f);
            const auto cap = limit ? travel.withLeft (travel.getCentreX()) : travel.withRight (travel.getCentreX());
            const Colour top (down ? 0xffbebfb4 : (over ? 0xfff4f4e9 : 0xffdfdfd2));
            g.setGradientFill (Gradient (top, cap.getX(), cap.getY(), Colour (0xff9b9d92),
                                         cap.getX(), cap.getBottom(), false));
            g.fillRoundedRectangle (cap, 1.0f);
            if (button.hasKeyboardFocus (false))
            {
                g.setColour (Colour (0xff20231e));
                g.drawRoundedRectangle (slot.expanded (1.5f), 2.0f, 0.8f);
            }

            const auto legend = [&] (const char* text, Rectangle<int> area, bool selected)
            {
                g.setColour (Colour (selected ? 0xff20231e : 0xff464a44));
                g.setFont (Font (FontOptions (8.5f, Font::bold)));
                g.drawFittedText (text, area.reduced (2, 0), Justification::centred, 1, 0.60f);
            };
            legend ("COMPRESS", bounds.withRight (slot.toNearestInt().getX()), ! limit);
            legend ("LIMIT", bounds.withLeft (slot.toNearestInt().getRight()), limit);
        }

        void drawButtonText (Graphics&, SplitModuleTextButtonBase&, bool, bool) override {}
    };

    class RatioBankLookAndFeel final : public ButtonLookAndFeel, public juce::MouseListener
    {
    public:
        void drawRotarySlider (Graphics& g, int x, int y, int width, int height,
                               float, float, float, Slider& slider) override
        {
            static constexpr std::array fetCaptions { "4:1", "8:1", "12:1", "20:1", "ALL" };
            static constexpr std::array compactFetCaptions { "4", "8", "12", "20", "ALL" };
            static constexpr std::array busCaptions { "2:1", "4:1", "10:1" };
            const bool isBus = slider.getMaximum() < 3.0;
            const int count = choiceCount (slider);
            const auto area = bankBounds ({ x, y, width, height });
            const auto selectedRatio = std::lround (slider.getValue());
            const float cellWidth = area.getWidth() / static_cast<float> (count);
            const auto& channelCaptions = cellWidth < 20.0f ? compactFetCaptions : fetCaptions;
            g.setFont (Font (FontOptions (8.5f, Font::bold)));
            for (int i = 0; i < count; ++i)
            {
                const bool selected = selectedRatio == i;
                const auto keycap = area.withX (area.getX() + static_cast<float> (i) * cellWidth)
                                        .withWidth (cellWidth).reduced (0.6f, 0.5f);
                g.setColour (Colour (selected ? 0xffe7dfc4 : 0xff353b34));
                g.fillRoundedRectangle (keycap, 0.8f);
                g.setColour (Colour (selected ? 0xff242720 : 0xfff0ecde));
                const auto caption = isBus ? busCaptions[static_cast<std::size_t> (i)]
                                           : channelCaptions[static_cast<std::size_t> (i)];
                g.drawFittedText (caption, keycap.toNearestInt(), Justification::centred, 1, 0.55f);
            }
            if (slider.hasKeyboardFocus (false))
            {
                g.setColour (Colour (0xfff0ecde));
                g.drawRoundedRectangle (area.reduced (0.4f), 1.0f, 0.8f);
            }
        }

        void mouseUp (const MouseEvent& event) override
        {
            if (event.source.hasMovedSignificantlySincePressed() || ! event.mods.isLeftButtonDown() || event.mods.isAltDown()
                || event.mods.isPopupMenu() || event.getNumberOfClicks() != 1)
                return;

            auto& slider = *static_cast<Slider*> (event.eventComponent);
            const auto area = bankBounds (slider.getLocalBounds());
            if (area.isEmpty() || ! slider.isEnabled() || ! area.contains (event.position)) return;

            const int count = choiceCount (slider);
            const float proportion = (event.position.x - area.getX()) / area.getWidth();
            const int selection = std::clamp (static_cast<int> (proportion * static_cast<float> (count)), 0, count - 1);
            slider.setValue (selection, juce::sendNotificationSync);
        }

    private:
        static int choiceCount (const Slider& slider) noexcept { return slider.getMaximum() < 3.0 ? 3 : 5; }

        static Rectangle<float> bankBounds (Rectangle<int> bounds)
        {
            return bounds.toFloat().reduced (2.0f, 1.0f);
        }
    };

    static RatioBankLookAndFeel& ratioBankStyle()
    {
        static RatioBankLookAndFeel style;
        return style;
    }

    class HitboxButton final : public ButtonHitTarget
    {
    public:
        HitboxButton (SplitModuleButton& ownerIn, bool isToggle, bool suppressRepeatedClicksIn)
            : owner (ownerIn), suppressRepeatedClicks (suppressRepeatedClicksIn)
        {
            setClickingTogglesState (isToggle);
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
            onStateChange = [this] { owner.repaint(); };
        }

        void mouseDown (const MouseEvent& e) override
        {
            if (e.mods.isPopupMenu())
            {
                owner.openContextMenu();
                return;
            }
            if (suppressRepeatedClicks && e.getNumberOfClicks() != 1)
                return;
            SplitModuleTextButtonBase::mouseDown (e);
        }

        void mouseUp (const MouseEvent& e) override
        {
            if (e.mods.isPopupMenu()
                || (suppressRepeatedClicks && e.getNumberOfClicks() != 1))
            {
                setState (isMouseOver() ? buttonOver : buttonNormal);
                return;
            }
            SplitModuleTextButtonBase::mouseUp (e);
        }

        void mouseDrag (const MouseEvent& e) override
        {
            if (e.mods.isPopupMenu()
                || (suppressRepeatedClicks && e.getNumberOfClicks() != 1))
                return;
            SplitModuleTextButtonBase::mouseDrag (e);
        }

    private:
        SplitModuleButton& owner;
        bool suppressRepeatedClicks = false;
    };

    bool isBypassed() const
    {
        return isBypassedFn ? isBypassedFn() : true;
    }

    void syncIndicatorState()
    {
        const bool engaged = ! shownBypassed;
        if (indicatorButton.getToggleState() != engaged)
            indicatorButton.setToggleState (engaged, juce::dontSendNotification);
    }

    void openContextMenu()
    {
        const auto callback = openContextMenuFn;
        if (callback) callback();
    }

    void setAccessibleLabels()
    {
        indicatorButton.setButtonText (label + " enabled");
        indicatorButton.setTitle (label + " enabled");
        indicatorButton.setHelpText ("Toggle " + label + " bypass");
        editorButton.setButtonText ("Open " + label + " editor");
        editorButton.setTitle ("Open " + label + " editor");
        editorButton.setHelpText ("Open the " + label + " editor");
    }

    static void paintHitboxState (Graphics& g,
                                  Rectangle<float> shell,
                                  Rectangle<float> area,
                                  const HitboxButton& button)
    {
        float alpha = 0.0f;
        if (button.isDown()) alpha = 0.18f;
        else if (button.isOver()) alpha = 0.09f;
        if (alpha <= 0.0f) return;

        g.saveState();
        g.reduceClipRegion (area.getSmallestIntegerContainer());
        g.setColour (Colour (0xffffffff).withAlpha (alpha));
        g.fillRoundedRectangle (shell, 4.0f);
        g.restoreState();
    }

    HitboxButton indicatorButton;
    HitboxButton editorButton;
    StateCallback isBypassedFn;
    ActionCallback toggleBypassFn;
    ActionCallback openEditorFn;
    ActionCallback openContextMenuFn;
    String label;
    std::optional<CompressorFace> compressorFace;
    std::array<std::unique_ptr<CompressorPrimary>, 4> primaryControls;
    int reductionTenths = 0;
    static constexpr int kNeedleSteps = 1024;
    // kSubPixelRepaint of needle tip travel on the widest meter.
    static constexpr int kNeedleRepaintSteps = 4;
    int needleStep = 0;
    bool meterBypassed = true;
    std::optional<bool> vcaAboveThreshold;
    int labelCentreOffset = 0;
    bool hasCustomAccessibilityTitle = false;
    bool shownBypassed = true;
    bool framed = true;
    PaintedValue paintedBypassed;
};
} // namespace duskstudio
