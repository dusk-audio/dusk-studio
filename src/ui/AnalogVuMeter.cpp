#include "AnalogVuMeter.h"
#include <algorithm>
#include <cmath>

namespace duskstudio
{
namespace
{
using Colour = juce::Colour;
using ColourGradient = juce::ColourGradient;
using Font = juce::Font;
using FontOptions = juce::FontOptions;
using Justification = juce::Justification;
using Line = juce::Line<float>;
using Point = juce::Point<float>;
using Stroke = juce::PathStrokeType;

const Colour kFaceTop        { 0xfff5f5f0 };
const Colour kFaceBottom     { 0xffe2e2dc };
const Colour kBezelOuter     { 0xff1a1410 };  // warm dark brown - TEAC look
const Colour kBezelInner     { 0xff2a2218 };  // mid brown highlight ring
const Colour kInk            { 0xff111114 };
const Colour kInkSoft        { 0xff5a5a60 };
const Colour kRedZone        { 0xffb02020 };
const Colour kNeedle         { 0xff141418 };
const Colour kNeedleR        { 0xff8a2828 };
const Colour kPivotHousing   { 0xff1c1c20 };
const Colour kPeakLedOff     { 0xff5a1a1a };
const Colour kPeakLedOn      { 0xffff3030 };

// Warm-cream "rich" palette (TEAC/Tascam look), used only when richStyle is on.
const Colour kCreamCore      { 0xfff6f1e3 };  // lit ivory centre
const Colour kCreamRim       { 0xffe6dcc4 };  // aged cream at the edges
const Colour kVignette       { 0x33000000 };  // corner darken (aging)
const Colour kBezelHi        { 0xff4a4038 };  // top/left frame lip (lit)
const Colour kBezelLo        { 0xff120d09 };  // bottom/right frame lip
const Colour kGlassSheen     { 0xffffffff };  // specular reflection (low alpha)
const Colour kHubHi          { 0xffe8e8ee };  // chrome dome highlight
const Colour kHubMid         { 0xff8e8e96 };
const Colour kHubLo          { 0xff2a2a30 };  // chrome dome shadow
const Colour kRedWashCol     { 0xffb02020 };  // ink-wash under the 0..+3 arc

const Colour kTapeInk        { 0xff262018 };
const Colour kTapeHot        { 0xffc42a22 };
const Colour kTapeNeedle     { 0xff1c1812 };
constexpr float kTapeFaceInset = 2.5f;
constexpr float kTapeSweepStart = -2.70f;
constexpr float kTapeSweepEnd   = -0.44f;
constexpr float kHalfPi = 1.5707963268f;

// Scale endpoints in VU dB (mirrors TapeMachine clamp).
constexpr float kVuMin = -20.0f;
constexpr float kVuMax =   3.0f;

// IEC 60268-17 ballistics (300 ms rise to 99 % via 65 ms RC) and mechanical
// spring overshoot for the generic console meters.
constexpr float kRefreshHz         = 60.0f;
// A settled needle only has to notice a level arriving, and stepping it at the
// refresh rate would keep a 60 Hz deadline running in an idle app.
constexpr int   kSettledHz         = 30;
constexpr float kVuTimeConstantMs  = 65.0f;
constexpr float kOvershootDamping  = 0.78f;
constexpr float kOvershootStiff    = 180.0f;
constexpr float kDegToRad          = 3.14159265358979f / 180.0f;

// Below this face width the numeric scale labels are suppressed - they
// collide on narrow bus strips, ticks alone read clearly. Matches the
// existing width-aware pattern.
constexpr int   kLabelMinWidth   = 88;
constexpr float kPeakHoldMs      = 600.0f;
constexpr float kPeakTriggerVuDb = 4.0f;

// Scale anchor: where on the swept arc a given VU dB lands. angleFrac is
// [-1, +1] = leftmost to rightmost edge of the half-sweep. Mirrors the
// non-linear spacing of a real analog VU face: the −20..−10 stretch
// covers a lot of arc, the run from −3 to 0 is much tighter, the red
// 0..+3 zone takes up the right ~⅓ of the sweep. The needle reads the
// same anchors so its rest-to-peak motion lands on the right labels.
struct ScaleAnchor { float vuDb; float angleFrac; };
const ScaleAnchor kAnchors[] = {
    { -20.0f, -1.000f },
    { -10.0f, -0.560f },
    {  -7.0f, -0.380f },
    {  -5.0f, -0.230f },
    {  -3.0f, -0.080f },
    {   0.0f,  0.210f },
    {   3.0f,  1.000f },
};
constexpr int kNumAnchors = sizeof (kAnchors) / sizeof (kAnchors[0]);

float vuDbToAngleFrac (float vuDb) noexcept
{
    if (vuDb <= kAnchors[0].vuDb)                 return kAnchors[0].angleFrac;
    if (vuDb >= kAnchors[kNumAnchors - 1].vuDb)   return kAnchors[kNumAnchors - 1].angleFrac;
    for (int i = 1; i < kNumAnchors; ++i)
    {
        if (vuDb <= kAnchors[i].vuDb)
        {
            const auto& a = kAnchors[i - 1];
            const auto& b = kAnchors[i];
            const float t = (vuDb - a.vuDb) / (b.vuDb - a.vuDb);
            return a.angleFrac + t * (b.angleFrac - a.angleFrac);
        }
    }
    return kAnchors[kNumAnchors - 1].angleFrac;
}

// Tape Machine 2's broadcast scale is linear in signal level with +3 at full sweep.
float tapeVuDbToAngleFrac (float db) noexcept
{
    return 2.0f * std::clamp (std::pow (10.0f, (db - kVuMax) / 20.0f), 0.0f, 1.0f) - 1.0f;
}

float tapeScreenAngle (float angleFrac) noexcept
{
    return kTapeSweepStart + (angleFrac + 1.0f) * 0.5f * (kTapeSweepEnd - kTapeSweepStart);
}

struct ScaleMark
{
    float       vuDb;       // tap point; angleFrac derived through vuDbToAngleFrac
    const char* label;      // nullptr = unlabelled minor tick
    bool        red;        // 0 VU and above paints red
    bool        primary;    // primary = numbered, longer + thicker tick
};

// Major (numbered) ticks + minor sub-ticks. The minor ticks fill out the
// scale between numbered marks the way a hardware face does. Reds turn on
// at 0 VU; everything below stays black.
const ScaleMark kMarks[] =
{
    { -20.0f, "-20", false, true  },
    { -15.0f, nullptr, false, false },
    { -12.0f, nullptr, false, false },
    { -10.0f, "10",  false, true  },
    {  -8.5f, nullptr, false, false },
    {  -7.0f,  "7",  false, true  },
    {  -6.0f, nullptr, false, false },
    {  -5.0f,  "5",  false, true  },
    {  -4.0f, nullptr, false, false },
    {  -3.0f,  "3",  false, true  },
    {  -2.0f, nullptr, false, false },
    {  -1.0f, nullptr, false, false },
    {   0.0f,  "0",  false, true  },   // "0" numeral is black; the red zone arc still starts here
    {   1.0f, nullptr, true,  false },
    {   2.0f, nullptr, true,  false },
    {   3.0f,  "+3", true,  true  },
};
} // namespace

AnalogVuMeter::AnalogVuMeter (const std::atomic<float>* l, const std::atomic<float>* r)
    : leftRms (l), rightRms (r)
{
    setInterceptsMouseClicks (false, false);
    setOpaque (false);
    timerHz = (int) kRefreshHz;
    startTimerHz (timerHz);
    timerCount.set (true);
}

AnalogVuMeter::~AnalogVuMeter() { stopTimer(); }

void AnalogVuMeter::setReferenceLevelDb (float refDb)
{
    if (std::abs (referenceDbFs - refDb) < 0.01f) return;
    referenceDbFs = refDb;
    rebuildCachedFace();
    repaint();
}

void AnalogVuMeter::setCompactScale (bool compact)
{
    if (compactScale == compact) return;
    compactScale = compact;
    if (! tapeMachineFace) rebuildCachedFace();
    repaint();
}

void AnalogVuMeter::setTapeMachineFace (bool enabled)
{
    if (tapeMachineFace == enabled) return;
    tapeMachineFace = enabled;
    snapNeedles = true;
    peakHoldUntilMs = 0;
    peakLit = false;
    resized();
    repaint();
}

void AnalogVuMeter::setRichStyle (bool rich)
{
    if (richStyle == rich) return;
    richStyle = rich;
    rebuildCachedFace();
    repaint();
}

namespace
{
// Display scale the cache should rasterise at, so the baked face stays crisp on
// HiDPI screens (the cache was previously allocated in logical px and softened
// when the OS upscaled it). Uses the scale of the monitor the component is
// actually on (not the primary) so a meter dragged to a different-DPI screen
// re-rasterises at the right resolution. Falls back to the primary, then 1x.
float currentDisplayScale (const juce::Component& comp) noexcept
{
    auto& displays = juce::Desktop::getInstance().getDisplays();
    if (auto* d = displays.getDisplayForRect (comp.getScreenBounds()))
        return std::clamp ((float) d->scale, 1.0f, 4.0f);
    if (auto* d = displays.getPrimaryDisplay())
        return std::clamp ((float) d->scale, 1.0f, 4.0f);
    return 1.0f;
}
} // namespace

void AnalogVuMeter::resized()
{
    if (tapeMachineFace)
    {
        const auto face = getLocalBounds().toFloat().reduced (kTapeFaceInset);
        pivot = { face.getCentreX(), face.getBottom() - 2.5f };
        arcRadius = std::max (1.0f, face.getHeight() - 5.5f);
        arcWidthScale = std::max (1.0f, face.getWidth() * 0.44f) / arcRadius;
        halfArcDeg = (kTapeSweepEnd - kTapeSweepStart) * 0.5f / kDegToRad;
        rebuildCachedFace();
        return;
    }

    const auto safe = getLocalBounds().toFloat().reduced (6.0f, 4.0f);
    pivot.x = safe.getCentreX();
    pivot.y = safe.getBottom() - 4.0f;
    // Shallow arc - matches Sifam/TEAC hardware VU geometry where the
    // arc occupies a thin band near the top of the face and most of
    // the visible area below the arc is empty (mechanical galvo).
    // 55-60° half-sweep gives the right vertical depth = r * (1 - cos)
    // ≈ 35-50 % of the radius. Tighter sweep on the master so its
    // numbered labels keep their breathing room.
    halfArcDeg = compactScale ? 60.0f : 55.0f;

    const float halfArcRad = juce::degreesToRadians (halfArcDeg);
    const float sinH = std::sin (halfArcRad);
    // Label margin reserved past arc tips. Numeric labels need ~14 px;
    // compact-mode "-" / "+" endpoint glyphs need only ~4 px. Wider
    // labels are also suppressed under kLabelMinWidth on the master
    // face for narrow strips.
    const float lblMargin = compactScale
                              ? 4.0f
                              : (getWidth() >= kLabelMinWidth ? 14.0f : 2.0f);
    const float rByWidth  = (safe.getWidth() * 0.5f - lblMargin)
                             / std::max (0.001f, sinH);
    // The arc's TOP (angleFrac=0) is exactly arcRadius above pivot - it
    // is NOT divided by cosH. Earlier division by cosH let the dial
    // extend past the top edge whenever the face was short relative to
    // its width. Reserve a band at the top: bigger when the face draws
    // numbered labels (master), smaller for the compact "−" / "+" face
    // on bus strips.
    const float topHeadroom = compactScale ? 6.0f : 14.0f;
    const float rByHeight   = std::max (1.0f, safe.getHeight() - topHeadroom);
    arcRadius = std::max (10.0f, std::min (rByWidth, rByHeight));
    arcWidthScale = 1.0f;
    rebuildCachedFace();
}

void AnalogVuMeter::showStateChanged()
{
    if (isTimerRunning() || ! shownInLayout (*this)) return;
    snapNeedles = true;
    timerHz = (int) kRefreshHz;
    startTimerHz (timerHz);
    timerCount.set (true);
    timerCallback();
}

void AnalogVuMeter::timerCallback()
{
    if (leftRms == nullptr) return;
    if (! shownInLayout (*this))
    {
        // The next paint draws the needles where the level is when the meter shows again.
        paintedNeedleL.forget();
        paintedNeedleR.forget();
        paintedPeakLed.forget();
        stopTimer();
        timerCount.set (false);
        return;
    }

    const float dt      = 1.0f / kRefreshHz;
    const float vuCoeff = 1.0f - std::exp (-1000.0f * dt / kVuTimeConstantMs);
    const float critDamp = kOvershootDamping * 2.0f * std::sqrt (kOvershootStiff);

    auto tickChannel = [&] (const std::atomic<float>* atom, float& pos, float& vel, float& rawVu)
    {
        const float floor = tapeMachineFace ? 1.0e-4f : 1.0e-6f;
        const float level = std::max (floor, atom->load (std::memory_order_relaxed));
        rawVu = 20.0f * std::log10 (level) - referenceDbFs;
        const float target = tapeMachineFace ? tapeVuDbToAngleFrac (rawVu) : vuDbToAngleFrac (rawVu);
        if (snapNeedles)
        {
            pos = target;
            vel = 0.0f;
            return true;
        }

        if (tapeMachineFace)
        {
            // The donor already applies the meter envelope. Match the display's 25 ms smoothing.
            pos += (target - pos) * (1.0f - std::exp (-40.0f / static_cast<float> (timerHz)));
            return std::abs (target - pos) < 0.001f;
        }

        const float springForce  = (target - pos) * kOvershootStiff;
        const float dampingForce = -vel * critDamp;
        vel += (springForce + dampingForce) * dt;
        pos += vel * dt;
        pos += vuCoeff * (target - pos) * 0.3f;
        pos  = std::clamp (pos, -1.0f, 1.0f);

        const bool settled = std::abs (vel) < 0.001f && std::abs (target - pos) < 0.001f;
        if (settled)
            vel = 0.0f;
        return settled;
    };

    float rawL = kVuMin, rawR = kVuMin;
    bool settled = tickChannel (leftRms, needlePosL, needleVelL, rawL);
    if (rightRms != nullptr)
        settled = tickChannel (rightRms, needlePosR, needleVelR, rawR) && settled;
    snapNeedles = false;

    const int wantedHz = settled ? kSettledHz : (int) kRefreshHz;
    if (wantedHz != timerHz)
    {
        timerHz = wantedHz;
        startTimerHz (timerHz);
    }

    if (! tapeMachineFace)
    {
        const auto nowMs = juce::Time::getMillisecondCounter();
        if (std::max (rawL, rawR) >= kPeakTriggerVuDb)
            peakHoldUntilMs = nowMs + (std::uint32_t) kPeakHoldMs;
        // Signed remaining time stays right across the millisecond counter wrap.
        peakLit = peakHoldUntilMs != 0 && (std::int32_t) (peakHoldUntilMs - nowMs) > 0;
    }

    // Re-bake the cache if the window moved to a different-DPI monitor so the
    // face stays crisp (resize already rebuilds for size changes).
    bool faceRebuilt = false;
    if (cachedFace.isValid() && std::abs (currentDisplayScale (*this) - lastScale) > 0.01f)
    {
        rebuildCachedFace();
        faceRebuilt = true;
    }

    // Pixels the needle tip travels per unit of angleFrac.
    const float tipRadius = tapeMachineFace ? arcRadius * 0.95f : baselineRad - arcRadius * 0.02f;
    const float tipTravelPx = tipRadius * halfArcDeg * kDegToRad
                              * std::max (1.0f, arcWidthScale);
    const float needleEps = tipTravelPx > 0.0f ? kSubPixelRepaint / tipTravelPx : 0.0f;
    const bool movedL = paintedNeedleL.changed (needlePosL, needleEps);
    const bool movedR = rightRms != nullptr && paintedNeedleR.changed (needlePosR, needleEps);
    const bool ledFlipped = paintedPeakLed.changed (peakLit ? 1.0f : 0.0f, 0.0f);
    if (faceRebuilt || movedL || movedR || ledFlipped)
    {
        countGatedRepaint();
        repaint();
    }
}

void AnalogVuMeter::rebuildCachedFace()
{
    const auto w = getWidth();
    const auto h = getHeight();
    if (w <= 0 || h <= 0)
    {
        cachedFace = juce::Image();
        return;
    }

    // Rasterise the cache at the display's physical resolution, then draw in
    // logical coords via a scale transform. paint() blits it back 1:1 so the
    // baked face (ticks, labels, gradients, glass) stays sharp on HiDPI.
    lastScale = currentDisplayScale (*this);
    const int pw = std::max (1, juce::roundToInt ((float) w * lastScale));
    const int ph = std::max (1, juce::roundToInt ((float) h * lastScale));
    cachedFace = juce::Image (juce::Image::ARGB, pw, ph, true);
    juce::Graphics g (cachedFace);
    g.addTransform (juce::AffineTransform::scale (lastScale));
    const auto bounds = FaceBounds (0.0f, 0.0f, (float) w, (float) h);
    if (tapeMachineFace)
    {
        rebuildTapeMachineFace (g, bounds);
        return;
    }

    // Bezel + face. Two-tone outline + cream paper fill with a vertical
    // gradient so the face has a faint analog patina.
    const float corner = std::min (3.0f, std::min (bounds.getWidth(), bounds.getHeight()) * 0.06f);
    g.setColour (kBezelOuter);
    g.fillRoundedRectangle (bounds, corner);
    g.setColour (kBezelInner);
    g.fillRoundedRectangle (bounds.reduced (1.0f), corner * 0.85f);

    auto faceRect = bounds.reduced (2.0f);
    if (richStyle)
    {
        // Warm cream lit from just above the pivot: ivory core radiating out to
        // an aged-cream rim, then a second radial pass darkening the corners
        // (aging vignette). TEAC/Tascam look.
        juce::ColourGradient cream (kCreamCore, pivot.x, pivot.y - arcRadius * 0.35f,
                                     kCreamRim, faceRect.getX(), faceRect.getY(), true);
        g.setGradientFill (cream);
        g.fillRoundedRectangle (faceRect, corner * 0.7f);

        juce::ColourGradient vig (juce::Colours::transparentBlack,
                                   faceRect.getCentreX(), faceRect.getCentreY(),
                                   kVignette, faceRect.getX(), faceRect.getBottom(), true);
        g.setGradientFill (vig);
        g.fillRoundedRectangle (faceRect, corner * 0.7f);

        // Recessed inner shadow along the top/left so the face reads as set
        // behind the bezel lip.
        juce::ColourGradient innerTop (kBezelLo.withAlpha (0.45f), faceRect.getX(), faceRect.getY(),
                                        juce::Colours::transparentBlack,
                                        faceRect.getX(), faceRect.getY() + arcRadius * 0.18f, false);
        g.setGradientFill (innerTop);
        g.fillRoundedRectangle (faceRect, corner * 0.7f);
    }
    else
    {
        juce::ColourGradient grad (kFaceTop, faceRect.getX(), faceRect.getY(),
                                    kFaceBottom, faceRect.getX(), faceRect.getBottom(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (faceRect, corner * 0.7f);
    }

    auto angleFracToScreenAngleRad = [this] (float angleFrac)
    {
        const float deg = angleFrac * halfArcDeg - 90.0f;
        return juce::degreesToRadians (deg);
    };
    auto pointOnArc = [&] (float angleFrac, float radius)
    {
        const float a = angleFracToScreenAngleRad (angleFrac);
        return juce::Point<float> (pivot.x + std::cos (a) * radius,
                                     pivot.y + std::sin (a) * radius);
    };

    const float jucePi = juce::MathConstants<float>::pi;

    // Layout (smallest -> largest from pivot):
    //   baselineRad   curved scale arc + bottom of every tick
    //   tick top       baselineRad + tickLenMaj  (numbered) / + tickLenMin (sub)
    //   labelRad       baselineRad + tickLenMaj + labelInset
    //
    // Compact-scale mode (bus VUs, Mixbus / Sifam-style): force-off
    // numeric labels + shrink ticks regardless of face width so the bus
    // face reads as the simpler member of the visual family. The
    // master VU keeps the full numbered scale.
    const bool  showLabels  = (! compactScale) && (w >= kLabelMinWidth);
    const float labelFont   = std::clamp (arcRadius * 0.13f, 6.0f, 11.0f);
    const float tickLenMaj  = arcRadius * 0.12f;
    const float tickLenMin  = arcRadius * 0.06f;
    baselineRad             = arcRadius * 0.78f;

    // Curved baseline arc - one continuous black stroke spanning the full
    // sweep, with a red overlay over the 0..+3 segment. Drawing black
    // underneath gives the red a clean start without a rounded-end bulge
    // at the junction (which is what made the two-stroke version look
    // crooked at 0 VU).
    const float arcStrokeW = std::max (1.0f, arcRadius * 0.025f);
    const float angleZero  = vuDbToAngleFrac (0.0f);
    {
        juce::Path arcBlack;
        arcBlack.addCentredArc (pivot.x, pivot.y, baselineRad, baselineRad, 0.0f,
                                  angleFracToScreenAngleRad (-1.0f) + jucePi * 0.5f,
                                  angleFracToScreenAngleRad ( 1.0f) + jucePi * 0.5f,
                                  true);
        g.setColour (juce::Colours::black);
        g.strokePath (arcBlack, juce::PathStrokeType (arcStrokeW,
                                                        juce::PathStrokeType::curved,
                                                        juce::PathStrokeType::rounded));

        juce::Path arcRed;
        arcRed.addCentredArc (pivot.x, pivot.y, baselineRad, baselineRad, 0.0f,
                                angleFracToScreenAngleRad (angleZero) + jucePi * 0.5f,
                                angleFracToScreenAngleRad ( 1.0f)     + jucePi * 0.5f,
                                true);
        g.setColour (juce::Colours::red);
        g.strokePath (arcRed, juce::PathStrokeType (arcStrokeW,
                                                       juce::PathStrokeType::curved,
                                                       juce::PathStrokeType::rounded));
    }

    // Radial tick marks. Each tick line runs along the radius from the
    // pivot, sitting flush on the baseline arc and growing outward by
    // tickLenMaj (numbered) or tickLenMin (sub-tick). Drawn after the
    // arc so they paint on top of the baseline.
    for (const auto& m : kMarks)
    {
        const float af   = vuDbToAngleFrac (m.vuDb);
        const float len  = m.primary ? tickLenMaj : tickLenMin;
        const auto pIn   = pointOnArc (af, baselineRad);
        const auto pOut  = pointOnArc (af, baselineRad + len);

        g.setColour (m.red ? juce::Colours::red : juce::Colours::black);
        const float thickness = m.primary ? 1.5f : 1.0f;
        g.drawLine (juce::Line<float> (pIn, pOut), thickness);
    }

    // Numeric labels - upright sans-serif horizontally centred above the
    // tick outer end (Justification::centredBottom anchors the text just
    // above the tick). Suppressed under kLabelMinWidth.
    if (showLabels)
    {
        g.setFont (juce::Font (juce::FontOptions (labelFont, juce::Font::bold)));
        const float boxW = labelFont * 2.6f;
        const float boxH = labelFont * 1.25f;
        for (const auto& m : kMarks)
        {
            if (m.label == nullptr) continue;
            const float af = vuDbToAngleFrac (m.vuDb);
            const auto pTickTop = pointOnArc (af, baselineRad + tickLenMaj);
            const float textCx  = pTickTop.x;
            const float textBaseY = pTickTop.y - 1.5f;
            g.setColour (m.red ? juce::Colours::red : juce::Colours::black);
            g.drawText (juce::String (m.label),
                         juce::Rectangle<float> (textCx - boxW * 0.5f,
                                                    textBaseY - boxH,
                                                    boxW, boxH),
                         juce::Justification::centredBottom, false);
        }
    }

    // Compact-scale (bus VU) endpoint glyphs: "-" at the left endstop and
    // "+" at the right. Mixbus / Sifam meters use these as a minimal
    // sense-of-direction cue in place of full numbered scales.
    if (compactScale)
    {
        const float glyphFont = std::clamp (arcRadius * 0.18f, 7.0f, 12.0f);
        g.setFont (juce::Font (juce::FontOptions (glyphFont, juce::Font::bold)));
        const float boxW = glyphFont * 1.6f;
        const float boxH = glyphFont * 1.2f;
        auto drawEnd = [&] (float af, const juce::String& glyph, juce::Colour col)
        {
            const auto pTickTop = pointOnArc (af, baselineRad + tickLenMaj);
            g.setColour (col);
            g.drawText (glyph,
                         juce::Rectangle<float> (pTickTop.x - boxW * 0.5f,
                                                    pTickTop.y - boxH,
                                                    boxW, boxH),
                         juce::Justification::centredBottom, false);
        };
        // U+2212 MINUS SIGN. Must construct via CharPointer_UTF8 - juce::String's
        // const char* ctor uses the system locale, which mangles multi-byte
        // UTF-8 into Latin-1 garbage on Linux ("â\x86" instead of "−").
        drawEnd (-1.0f, juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92")),
                 juce::Colours::black);
        drawEnd ( 1.0f, juce::String ("+"), juce::Colours::red);
    }

    // Semicircular pivot hub centred exactly on (pivot.x, pivot.y) - the
    // same point every other element radiates from. Top half of a circle
    // of radius arcRadius * 0.10, so it scales with the dial without
    // dominating narrow bus faces.
    {
        const float hubR = std::max (4.0f, arcRadius * 0.10f);
        juce::Path hub;
        hub.startNewSubPath (pivot.x - hubR, pivot.y);
        hub.addArc (pivot.x - hubR, pivot.y - hubR,
                     hubR * 2.0f, hubR * 2.0f,
                     -jucePi * 0.5f, jucePi * 0.5f, false);
        hub.lineTo (pivot.x + hubR, pivot.y);
        hub.closeSubPath();
        if (richStyle)
        {
            // Chrome screw dome: radial steel highlight -> shadow.
            juce::ColourGradient chrome (kHubHi, pivot.x - hubR * 0.4f, pivot.y - hubR * 0.7f,
                                          kHubLo, pivot.x + hubR * 0.7f, pivot.y, true);
            chrome.addColour (0.55, kHubMid);
            g.setGradientFill (chrome);
            g.fillPath (hub);
            g.setColour (kHubLo);
            g.strokePath (hub, juce::PathStrokeType (0.8f));
        }
        else
        {
            g.setColour (kPivotHousing);
            g.fillPath (hub);
            g.setColour (juce::Colour (0xff3a3a40));
            g.strokePath (hub, juce::PathStrokeType (0.8f));
        }
    }

    // PEAK indicator - small LED in the upper-right corner of the face,
    // matching the SSL-style placement. Caption dropped since the dot is
    // self-explanatory in that corner and there's no clean room for text
    // without crowding the +3 label.
    {
        const float ledR = std::max (2.0f, arcRadius * 0.05f);
        const float margin = std::max (4.0f, arcRadius * 0.06f);
        const float ledCx = faceRect.getRight()  - margin - ledR;
        const float ledCy = faceRect.getY()      + margin + ledR;
        peakLedRect = juce::Rectangle<float> (ledCx - ledR, ledCy - ledR,
                                                ledR * 2.0f, ledR * 2.0f);

        // Faint recessed well so the LED reads as a physical hole even when
        // unlit (visible against the bright face).
        g.setColour (juce::Colour (0xff909094));
        g.fillEllipse (peakLedRect.expanded (1.0f));
        g.setColour (kPeakLedOff);
        g.fillEllipse (peakLedRect);
        g.setColour (juce::Colour (0xff201010));
        g.drawEllipse (peakLedRect, 0.5f);
    }

    // "VU" badge - plain sans-serif above the pivot hub. Suppressed on
    // narrow bus faces (same threshold as the numeric labels) where the
    // badge would collide with the hub and the +3 label.
    if (showLabels)
    {
        const float vuFont = std::clamp (arcRadius * 0.18f, 10.0f, 18.0f);
        g.setFont (juce::Font (juce::FontOptions (vuFont, juce::Font::plain)));
        g.setColour (juce::Colours::black);
        const float vuBoxW = vuFont * 2.6f;
        const float vuBoxH = vuFont * 1.15f;
        const float hubR   = std::max (4.0f, arcRadius * 0.10f);
        const float vuCx = pivot.x;
        const float vuCy = pivot.y - hubR - vuBoxH * 0.5f - arcRadius * 0.04f;
        g.drawText ("VU",
                     juce::Rectangle<float> (vuCx - vuBoxW * 0.5f,
                                                vuCy - vuBoxH * 0.5f,
                                                vuBoxW, vuBoxH),
                     juce::Justification::centred, false);

        // Rich master face adds the small "OUTPUT LEVEL" sub-caption under the
        // VU badge, matching the TEAC/Tascam face.
        if (richStyle)
        {
            const float subFont = std::clamp (arcRadius * 0.085f, 5.0f, 9.0f);
            g.setFont (juce::Font (juce::FontOptions (subFont, juce::Font::plain)));
            g.setColour (kInkSoft);
            g.drawText ("OUTPUT LEVEL",
                         juce::Rectangle<float> (vuCx - vuBoxW,
                                                    vuCy + vuBoxH * 0.5f,
                                                    vuBoxW * 2.0f, subFont * 1.4f),
                         juce::Justification::centred, false);
        }
    }

    // Glass specular - drawn LAST so the printed scale reads as if under convex
    // glass. Rich face only; baked into the cache (zero per-frame cost).
    if (richStyle)
    {
        g.saveState();
        g.reduceClipRegion (faceRect.toNearestInt());
        juce::Path sweep;
        sweep.startNewSubPath (faceRect.getX(), faceRect.getY());
        sweep.lineTo (faceRect.getX() + faceRect.getWidth()  * 0.62f, faceRect.getY());
        sweep.lineTo (faceRect.getX(), faceRect.getY() + faceRect.getHeight() * 0.62f);
        sweep.closeSubPath();
        juce::ColourGradient sheen (kGlassSheen.withAlpha (0.18f), faceRect.getX(), faceRect.getY(),
                                     juce::Colours::transparentBlack,
                                     faceRect.getCentreX(), faceRect.getCentreY(), false);
        g.setGradientFill (sheen);
        g.fillPath (sweep);
        g.setColour (kGlassSheen.withAlpha (0.12f));   // top meniscus streak
        g.drawLine (faceRect.getX() + corner, faceRect.getY() + 1.2f,
                     faceRect.getRight() - corner, faceRect.getY() + 1.2f, 1.0f);
        g.restoreState();
    }
}

void AnalogVuMeter::rebuildTapeMachineFace (Graphics& g, FaceBounds bounds)
{
    const auto face = bounds.reduced (kTapeFaceInset);
    g.setColour (Colour (0xff5c482c));
    g.fillRoundedRectangle (bounds, 2.0f);
    g.setGradientFill (ColourGradient (Colour (0xffaa8e64), bounds.getX(), bounds.getY(),
                                       Colour (0xff78603c), bounds.getRight(), bounds.getBottom(), false));
    g.fillRoundedRectangle (bounds.reduced (0.7f), 1.5f);
    g.setColour (Colour (0xff382c1e));
    g.fillRoundedRectangle (bounds.reduced (1.5f), 1.1f);
    if (face.isEmpty()) return;

    g.setGradientFill (ColourGradient (Colour (0xfff6eed6), face.getX(), face.getY(),
                                       Colour (0xffe0d4b6), face.getX(), face.getBottom(), false));
    g.fillRoundedRectangle (face, 0.8f);

    baselineRad = arcRadius * 0.90f;
    const auto point = [&] (float radius, float angle)
    {
        return Point (pivot.x + std::cos (angle) * radius * arcWidthScale,
                      pivot.y + std::sin (angle) * radius);
    };

    // The donor has a red overload arc and independent ticks on the ivory scale.
    decltype (needlePath) overloadArc;
    overloadArc.addCentredArc (pivot.x, pivot.y, baselineRad * arcWidthScale, baselineRad, 0.0f,
                               tapeScreenAngle (tapeVuDbToAngleFrac (0.0f)) + kHalfPi,
                               kTapeSweepEnd + kHalfPi, true);
    g.setColour (kTapeHot);
    g.strokePath (overloadArc, Stroke (1.35f, Stroke::curved, Stroke::rounded));

    // Keep the donor's tick positions. Omit tightly spaced numerals and the
    // percent row at this scale so the low end remains readable.
    static constexpr ScaleMark ticks[] = {
        { -20.0f, "20", false, true }, { -10.0f, "10", false, true },
        {  -7.0f, nullptr, false, true }, { -5.0f, nullptr, false, true },
        {  -3.0f, "3", false, true }, { -2.0f, nullptr, false, false },
        {  -1.0f, nullptr, false, true }, { 0.0f, "0", false, true },
        {   1.0f, "1", true, true }, { 2.0f, nullptr, true, false },
        {   3.0f, "3", true, true },
    };
    const float labelSize = std::clamp (arcRadius * 0.16f, 4.8f, 6.5f);
    g.setFont (Font (FontOptions (labelSize, Font::bold)));
    for (const auto& tick : ticks)
    {
        const float angle = tapeScreenAngle (tapeVuDbToAngleFrac (tick.vuDb));
        g.setColour (tick.red ? kTapeHot : kTapeInk);
        g.drawLine (Line (point (baselineRad, angle),
                          point (baselineRad + (tick.primary ? 2.0f : 1.2f), angle)),
                    tick.primary ? 0.85f : 0.55f);
        if (tick.label != nullptr)
        {
            const auto position = point (arcRadius * 0.73f, angle);
            g.drawText (tick.label, FaceBounds (0.0f, 0.0f, 12.0f, labelSize + 1.0f).withCentre (position),
                        Justification::centred, false);
        }
    }

    g.setFont (Font (FontOptions (labelSize + 0.5f, Font::bold)));
    g.setColour (kTapeInk);
    const auto mark = FaceBounds (face.getX() + 2.0f, face.getY() + 1.0f, 8.0f, labelSize + 2.0f);
    g.drawText ("-", mark, Justification::centred, false);
    g.setColour (kTapeHot);
    g.drawText ("+", mark.withRightX (face.getRight() - 2.0f), Justification::centred, false);
    g.setColour (kTapeInk);
    g.drawText ("VU", FaceBounds (0.0f, 0.0f, 18.0f, labelSize + 2.0f)
                         .withCentre ({ pivot.x, pivot.y - arcRadius * 0.42f }), Justification::centred, false);
}

void AnalogVuMeter::paint (juce::Graphics& g)
{
    // Blit the physical-resolution cache back to logical bounds so it stays crisp on
    // HiDPI. Derive the inverse scale from the cache's ACTUAL pixel dimensions vs the
    // logical size - the cache size was rounded to integer px in rebuildCachedFace, so
    // 1/lastScale would be slightly off at fractional DPI and soften the blit.
    if (cachedFace.isValid() && getWidth() > 0 && getHeight() > 0)
        g.drawImageTransformed (cachedFace, juce::AffineTransform::scale (
            (float) getWidth()  / (float) cachedFace.getWidth(),
            (float) getHeight() / (float) cachedFace.getHeight()));

    auto drawNeedle = [&] (float angleFrac, juce::Colour c, float thickness)
    {
        const float deg = angleFrac * halfArcDeg - 90.0f;
        const float rad  = juce::degreesToRadians (deg);
        // Needle starts EXACTLY at the pivot and radiates outward to the
        // baseline. No baseR offset - using a non-zero base distance made
        // the line look like it continued past the pivot when the segment
        // was extrapolated visually by the eye through the hub.
        const float tipR  = baselineRad - arcRadius * 0.02f;
        const auto base = pivot;
        const auto tip  = juce::Point<float> (pivot.x + std::cos (rad) * tipR,
                                                 pivot.y + std::sin (rad) * tipR);
        g.setColour (c);
        g.drawLine (juce::Line<float> (base, tip), thickness);
    };

    // Rich needle: a tapered blade (wide at the hub, fine point at the tip)
    // with a soft offset shadow so it reads as a physical pointer above the
    // face. Built into the hoisted needlePath (clear()'d each frame) and
    // rotated with a single AffineTransform - allocation- and trig-per-point-
    // free. Canonical needle points straight up (angleFrac 0); rotate by the
    // angle so the tip lands on the scale.
    auto drawRichNeedle = [&] (float angleFrac, juce::Colour c)
    {
        const float tipR  = tapeMachineFace ? arcRadius * 0.95f : baselineRad - arcRadius * 0.02f;
        const float halfW = tapeMachineFace ? std::max (0.45f, arcRadius * 0.015f)
                                            : std::max (1.1f, arcRadius * 0.020f);
        const float px = pivot.x, py = pivot.y;
        needlePath.clear();
        needlePath.startNewSubPath (px, py - tipR);   // fine tip
        needlePath.lineTo (px + halfW, py);           // base right
        needlePath.lineTo (px - halfW, py);           // base left
        needlePath.closeSubPath();
        const float angle = tapeMachineFace ? tapeScreenAngle (angleFrac) + kHalfPi
                                            : juce::degreesToRadians (angleFrac * halfArcDeg);
        const auto rot = juce::AffineTransform::rotation (angle, px, py);
        const auto dial = tapeMachineFace ? rot.scaled (arcWidthScale, 1.0f, px, py) : rot;
        g.setColour (juce::Colour (0x33000000));      // soft shadow
        const auto shadow = tapeMachineFace ? Point (0.65f, 0.5f) : Point (1.0f, 1.5f);
        g.fillPath (needlePath, dial.followedBy (juce::AffineTransform::translation (shadow.x, shadow.y)));
        g.setColour (c);                              // body
        g.fillPath (needlePath, dial);
    };

    if (tapeMachineFace)
    {
        if (rightRms != nullptr) drawRichNeedle (needlePosR, kNeedleR);
        drawRichNeedle (needlePosL, kTapeNeedle);

        const auto cap = FaceBounds (0.0f, 0.0f, 2.7f, 2.7f).withCentre (pivot);
        g.setColour (Colour (0x5a282016));
        g.fillEllipse (cap.expanded (0.6f));
        g.setColour (kTapeNeedle);
        g.fillEllipse (cap);
        g.setColour (Colour (0x96968c78));
        g.fillEllipse (cap.reduced (0.9f).translated (-0.25f, -0.25f));
        return;
    }

    // Right needle slightly behind the left one (drawn first) so a centred-
    // pan stereo signal shows the mono read-out cleanly with the L on top.
    if (richStyle)
    {
        if (rightRms != nullptr) drawRichNeedle (needlePosR, kNeedleR);
        drawRichNeedle (needlePosL, kNeedle);

        // Chrome hub cap over the needle bases (dynamic counterpart of the
        // baked dome) so the bases tuck under a polished pivot.
        const float capR = std::max (3.0f, arcRadius * 0.085f);
        juce::ColourGradient capG (kHubHi, pivot.x - capR * 0.4f, pivot.y - capR * 0.5f,
                                    kHubLo, pivot.x + capR * 0.5f, pivot.y, true);
        capG.addColour (0.55, kHubMid);
        g.setGradientFill (capG);
        g.fillEllipse (pivot.x - capR, pivot.y - capR, capR * 2.0f, capR * 2.0f);
        g.setColour (kHubLo);
        g.drawEllipse (pivot.x - capR, pivot.y - capR, capR * 2.0f, capR * 2.0f, 0.7f);
        g.setColour (kGlassSheen.withAlpha (0.6f));   // specular dot
        g.fillEllipse (pivot.x - capR * 0.35f, pivot.y - capR * 0.55f, capR * 0.5f, capR * 0.5f);
    }
    else
    {
        if (rightRms != nullptr)
            drawNeedle (needlePosR, kNeedleR, 1.2f);
        drawNeedle (needlePosL, kNeedle, 1.4f);
    }

    // PEAK LED overlay, lit while the hold the timer last sampled runs.
    if (peakLit && ! peakLedRect.isEmpty())
    {
        g.setColour (kPeakLedOn);
        g.fillEllipse (peakLedRect);
        // Soft glow so the lit state pops against the cream face.
        g.setColour (kPeakLedOn.withAlpha (0.35f));
        g.fillEllipse (peakLedRect.expanded (peakLedRect.getWidth() * 0.25f));
    }
}
} // namespace duskstudio
