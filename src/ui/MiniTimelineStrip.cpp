#include "MiniTimelineStrip.h"

#include "../session/Session.h"
#include "../engine/AudioEngine.h"
#include "EmbeddedModal.h"
#include "ModalColours.h"
#include "NativeEditorEmbedScale.h"
#include "PlatformWindowing.h"
#include "TimelineColours.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "DuskContextMenu.h"
 #include "a11y/AccessibilityBridge.h"
 #include "imgui/DuskTheme.h"
 #include "imgui/MiniTimelineView.h"
 #include "imgui/PanelCover.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace duskstudio
{
struct NativeChildHost::Tooltip final : juce::Component
{
    std::string text;

    Tooltip() { setInterceptsMouseClicks (false, false); }
    void paint (juce::Graphics& g) override
    {
        getLookAndFeel().drawTooltip (g, text, getWidth(), getHeight());
    }
};

NativeChildHost::NativeChildHost() = default;
NativeChildHost::~NativeChildHost() = default;

void NativeChildHost::forwardKeyToShell (const std::string& description, std::function<bool()> handleHere)
{
    // The shell matches '?', '.' and the zoom keys on the character they type,
    // which a description does not carry.
    juce::KeyPress key = juce::KeyPress::createFromDescription (description);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (const auto chord = imgui::parseKeyDescription (description))
        key = { key.getKeyCode(), key.getModifiers(),
                static_cast<juce::juce_wchar> (imgui::shellKeyText (*chord)) };
   #endif
    dusk::callAsync ([this, guard = std::weak_ptr<char> (alive), key, handleHere = std::move (handleHere)]
    {
        if (guard.expired() || ! isShowing() || ! keysReachShell()) return;
        if (handleHere && ! handleHere()) return;
        if (juce::Component* shell = handleHere ? this : getParentComponent())
            shell->keyPressed (key);
    });
}

bool NativeChildHost::keysReachShell() const { return ! PluginEditorHider::hasActiveSurface(); }

void NativeChildHost::returnFocusToShell()
{
    dusk::callAsync ([this, guard = std::weak_ptr<char> (alive)]
    {
        if (guard.expired() || ! isShowing() || PluginEditorHider::hasActiveSurface()) return;
        if (juce::ComponentPeer* peer = getPeer())
        {
            platform::reclaimKeyboardFromChildren (reinterpret_cast<std::uintptr_t> (peer->getNativeHandle()));
            peer->grabFocus();
        }
        if (juce::Component* shell = getParentComponent()) shell->grabKeyboardFocus();
    });
}

void NativeChildHost::hideShellTooltip()
{
    if (shownTooltip.empty()) return;
    shownTooltip.clear();
    if (tooltip != nullptr) tooltip->setVisible (false);
}

void NativeChildHost::showShellTooltip (const std::string& text, float x, float y)
{
    if (text == shownTooltip) return;
    if (text.empty()) { hideShellTooltip(); return; }
    juce::Component* shell = getParentComponent();
    if (shell == nullptr) return;
    shownTooltip = text;
    if (tooltip == nullptr) tooltip = std::make_unique<Tooltip>();
    shell->addAndMakeVisible (*tooltip);
    tooltip->text = text;
    const juce::Point<int> point = shell->getLocalPoint (this,
        juce::Point<int> (static_cast<int> (x), static_cast<int> (y)));
    juce::Rectangle<int> bounds = getLookAndFeel().getTooltipBounds (text, point, shell->getLocalBounds());
    const juce::Rectangle<int> strip = shell->getLocalArea (this, getLocalBounds());
    if (bounds.intersects (strip))
    {
        const int below = std::max (0, shell->getHeight() - strip.getBottom() - 2);
        const int above = std::max (0, strip.getY() - 2);
        const bool useBelow = below >= bounds.getHeight() || below >= above;
        bounds.setHeight (std::min (bounds.getHeight(), useBelow ? below : above));
        bounds.setY (useBelow ? strip.getBottom() + 2 : strip.getY() - bounds.getHeight() - 2);
    }
    tooltip->setBounds (bounds);
    tooltip->toFront (false);
    tooltip->repaint();
}

#if DUSKSTUDIO_HAS_NATIVE_UI
namespace
{
// Where a dialog's child goes, which also sets the scale its accessibility tree reports
// bounds at.
imgui::DuskPanelWindow::Geometry childGeometry (const NativeDialogBody& body, imgui::DuskPanelWindow& window)
{
    juce::Component* top = body.getTopLevelComponent();
    if (top == nullptr || ! body.isShowing())
        return {};
    const auto child = embedscale::childGeometryFor (*top, top->getLocalArea (&body, body.getLocalBounds()));
    window.accessibility().setScaleFactor (child.scale);
    return { child.x, child.y, child.width, child.height, child.scale };
}
} // namespace
#endif

#if DUSKSTUDIO_HAS_NATIVE_UI
NativeDialogBody::NativeDialogBody (Spec shown, std::unique_ptr<imgui::DuskPanelView> view)
    : spec (std::move (shown)),
      window (std::make_unique<imgui::DuskPanelWindow> (spec.className, spec.logTag, spec.title)),
      followsAppearance_ (view != nullptr && view->followsAppearance())
{
    setWantsKeyboardFocus (true);
    proxy.onVisibilityChanged = [this]
    {
        if (window != nullptr)
            window->setShown (proxy.isVisible());
    };
    addAndMakeVisible (proxy);

    if (spec.inlinePanel)
        window->setTakesKeyboardOnOpen (false);
    else
        window->setShellKeys (imgui::PanelShellKeys::dialog);
    window->accessibility().setTitle (spec.title);
    const auto alivePanel = alive;
    const auto dismiss = [this, alivePanel]
    {
        dusk::callAsync ([this, alivePanel]
        {
            if (*alivePanel && spec.dismissed)
                spec.dismissed();
        });
    };
    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.dismissed = dismiss;
    callbacks.closed = dismiss;
    callbacks.shortcut = [] (imgui::ShellShortcut shortcut) { dispatchShellShortcut (shortcut); };
    callbacks.geometry = [this]
    {
        return window != nullptr ? childGeometry (*this, *window) : imgui::DuskPanelWindow::Geometry {};
    };
    window->setCallbacks (std::move (callbacks));
    window->setView (std::move (view));
    followView();
}

NativeDialogBody::~NativeDialogBody()
{
    *alive = false;
    imgui::DuskPanelWindow::retire (std::move (window));
}

void NativeDialogBody::parentHierarchyChanged()
{
    if (getParentComponent() == nullptr && window != nullptr)
    {
        *alive = false;
        imgui::DuskPanelWindow::retire (std::move (window));
    }
}

void NativeDialogBody::resized() { proxy.setBounds (getLocalBounds()); }

bool NativeDialogBody::present()
{
    auto* top = getTopLevelComponent();
    const auto parent = top != nullptr ? embedscale::nativeParentHandle (*top) : 0;
    if (parent == 0 || window == nullptr)
        return false;
    if (! window->open (parent, childGeometry (*this, *window)))
        return false;
    // The scenario step after the one that opened the dialog waits for its first frames.
    window->expectInputForScenario();
    return true;
}

void NativeDialogBody::presentSoon()
{
    dusk::callAsync ([this, guard = std::weak_ptr<bool> (alive)]
    {
        const auto live = guard.lock();
        if (live != nullptr && *live && isShowing() && window != nullptr && ! window->isOpen() && ! present())
            std::fprintf (stderr, "[%s] %s\n", spec.logTag.c_str(), openFailure().c_str());
    });
}

std::string NativeDialogBody::openFailure() const
{
    return window != nullptr ? window->lastOpenFailure() : std::string {};
}

bool NativeDialogBody::followView()
{
    if (window == nullptr)
        return false;
    const auto plate = window->plateSize();
    if (plate.width == getWidth() && plate.height == getHeight())
        return false;
    setSize (plate.width, plate.height);
    return true;
}

imgui::DuskPanelWindow* NativeDialogBody::nativeWindow() const noexcept
{
    return window != nullptr && window->isOpen() ? window.get() : nullptr;
}

a11y::AccessibilityBridge& NativeDialogBody::accessibility() { return window->accessibility(); }

bool NativeDialogBody::lightBackdropColours (std::uint32_t& fillArgb, std::uint32_t& borderArgb) noexcept
{
    if (! imgui::lightAppearance())
        return false;
    const auto& widgets = imgui::consolePalette (true).widgets;
    fillArgb = imgui::opaqueArgb (widgets.panelFill);
    borderArgb = imgui::opaqueArgb (widgets.panelBorder);
    return true;
}

void NativeDialogBody::dropList (dusk::MenuModel menu, int x, int boxTop, int boxBottom, std::function<void (int)> onResult)
{
    showContextMenu (std::move (menu), *this, x, boxBottom + 2, std::move (onResult), boxTop - 2);
}

bool NativeDialogBody::claimsKeyCode (int keyCode) const
{
    const auto* open = nativeWindow();
    if (open == nullptr) return false;
    if (open->capturesKeyboard()) return true;
    return keyCode >= ' ' && keyCode <= '~'
        && open->claimsShellKey (std::string (1, static_cast<char> (keyCode)));
}

bool NativeDialogBody::takeKey (const std::string& description, std::uint32_t character)
{
    auto* open = nativeWindow();
    if (open == nullptr)
        return false;
    if (! open->offerShellKey (description, character) && ! open->takeKeptKey (description, character))
        return false;
    open->expectInputForScenario();
    return true;
}
#endif

MiniTimelineStrip::MiniTimelineStrip (Session& s, AudioEngine& e) : session (s), engine (e)
{
    getProperties().set (kPluginEditorTag, true);
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    latch.openFailed();
   #endif
    startTimerHz (kTimerHz);
    timerCount.set (true);
}

MiniTimelineStrip::~MiniTimelineStrip()
{
    stopTimer();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    window.reset();
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
namespace
{
template <typename Shown, typename Markers>
bool markersMatch (const Shown& shown, const Markers& markers)
{
    if (shown.size() != markers.size()) return false;
    for (size_t i = 0; i < markers.size(); ++i)
    {
        const auto& s = shown[i];
        const auto& m = markers[i];
        if (s.sample != m.timelineSamples || s.colour != m.colour.getARGB()
            || std::strcmp (s.name.c_str(), m.name.toRawUTF8()) != 0)
            return false;
    }
    return true;
}
} // namespace

std::uint64_t MiniTimelineStrip::regionSignature() const noexcept
{
    std::uint64_t signature = 0;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& track = session.track (t);
        signature = signature * 1000003u ^ track.regions.size();
        signature = signature * 1000003u ^ track.midiRegions.edits();
    }
    return signature;
}

std::int64_t MiniTimelineStrip::contentEndSamples() const noexcept
{
    std::int64_t end = 0;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        for (const auto& r : session.track (t).regions)
            end = std::max (end, r.timelineStart + r.lengthInSamples);
        for (const auto& m : session.track (t).midiRegions.current())
            end = std::max (end, m.timelineStart + m.lengthInSamples);
    }
    for (const auto& marker : session.getMarkers()) end = std::max (end, marker.timelineSamples);
    return std::max (end, static_cast<std::int64_t> (engine.getTimelineSampleRate() * 60.0));
}

#endif

void MiniTimelineStrip::updateState()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (view == nullptr || closing) return;
    auto& state = view->state;
    const auto& markers = session.getMarkers();
    const bool markersMoved = ! markersMatch (state.markers, markers);
    if (markersMoved)
    {
        state.markers.clear();
        for (const auto& marker : markers)
            state.markers.push_back ({ marker.name.toStdString(), marker.timelineSamples, marker.colour.getARGB() });
    }
    const auto rate = engine.getTimelineSampleRate();
    const auto regions = regionSignature();
    const auto edits = session.regionEditCount();
    if (! contentScanned || markersMoved || std::abs (rate - scannedRate) > 0.0
        || regions != scannedRegions || edits != scannedEdits)
    {
        contentEnd = contentEndSamples();
        scannedRate = rate;
        scannedRegions = regions;
        scannedEdits = edits;
        contentScanned = true;
    }
    state.playhead = engine.getTransport().getPlayhead();
    state.end = std::max (contentEnd, state.playhead);
   #endif
}

void MiniTimelineStrip::syncWindow (bool allowOpen)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    auto* top = getTopLevelComponent();
    const auto parent = top != nullptr ? embedscale::nativeParentHandle (*top) : 0;
    const auto live = platform::describeEmbeddedParent (parent);
    if (latch.isLatched() && ! latch.blocks (live)) repaint();
    const bool wanted = isShowing() && ! getLocalBounds().isEmpty() && parent != 0
                     && (int) getProperties().getWithDefault ("dusk_modalHideCount", 0) == 0
                     && ! PluginEditorHider::hasActiveSurface();
    if (! wanted) hideShellTooltip();
    if (window != nullptr && window->isOpen())
    {
        if (! wanted || live != latch.parent())
        {
            closing = true;
            window->close();
        }
        return;
    }
    if (! allowOpen || ! wanted || closing || latch.isLatched()) return;
    window = std::make_unique<imgui::DuskPanelWindow> ("dusk-studio-mini-timeline", "mini-timeline", "Mini timeline");
    window->setTakesKeyboardOnOpen (false);
    juce::Component::SafePointer<MiniTimelineStrip> safe (this);
    imgui::DuskPanelWindow::Callbacks callbacks;
    callbacks.geometry = [safe]
    {
        auto* self = safe.getComponent();
        if (self == nullptr) return imgui::DuskPanelWindow::Geometry {};
        auto* topLevel = self->getTopLevelComponent();
        const auto g = embedscale::childGeometryFor (*topLevel, topLevel->getLocalArea (self, self->getLocalBounds()));
        return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scale };
    };
    callbacks.closed = [safe]
    {
        if (auto* self = safe.getComponent())
        {
            self->view = nullptr;
            self->latch.closed (std::exchange (self->closing, false),
                                platform::isEmbeddedParentAlive (self->latch.parent()));
            self->hideShellTooltip();
            self->repaint();
            // Closing a focused native child can clear the covering modal's OS focus.
            const auto& modals = EmbeddedModal::activeModalStack();
            if (! modals.empty())
                if (auto* body = modals.back()->getBody())
                {
                    if (auto* peer = body->getPeer(); peer != nullptr && ! peer->isFocused())
                        peer->grabFocus();
                    if (! body->hasKeyboardFocus (true))
                        body->grabKeyboardFocus();
                }
        }
    };
    // The strip lies under every cover, one that was up before this window opened
    // included: at launch the startup dialog is.
    callbacks.coverDim = [] { return imgui::PanelCover::darkest(); };
    const auto geometry = callbacks.geometry();
    window->setCallbacks (std::move (callbacks));
    auto content = std::make_unique<imgui::MiniTimelineView>();
    view = content.get();
    view->shellKey = [this] (std::string description) { forwardKeyToShell (description); };
    view->seek = [this] (std::int64_t sample)
    {
        engine.getTransport().locate (sample);
        // The strip has no keyboard controls; keep the shell's full shortcut set after a click.
        returnFocusToShell();
    };
    view->editMarker = [safe] (int index)
    {
        dusk::callAsync ([safe, index]
        {
            if (auto* self = safe.getComponent(); self != nullptr && self->onMarkerEdit)
                self->onMarkerEdit (index);
        });
    };
    view->tooltip = [this] (const std::string& text, float x, float y)
    {
        showShellTooltip (imgui::PanelCover::darkest() > 0.0f ? std::string {} : text, x, y);
    };
    updateState();
    window->setView (std::move (content));
    latch.opening (live);
    if (! window->open (parent, geometry))
    {
        view = nullptr;
        latch.openFailed();
        repaint();
    }
   #endif
}

void MiniTimelineStrip::timerCallback()
{
    syncWindow (true);
    if (isShowing())
    {
        updateState();
        return;
    }
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (closing || (window != nullptr && window->isOpen())) return;
   #endif
    // A minimised window still counts as shown, as restoring it tells no component.
    if (! shownInLayout (*this))
    {
        stopTimer();
        timerCount.set (false);
    }
}

void MiniTimelineStrip::showStateChanged()
{
    // Creating the GL window during layout delays the console's resize frame.
    syncWindow (false);
    if (isTimerRunning() || ! shownInLayout (*this)) return;
    startTimerHz (kTimerHz);
    timerCount.set (true);
}

void MiniTimelineStrip::resized() { hideShellTooltip(); showStateChanged(); }
void MiniTimelineStrip::visibilityChanged() { showStateChanged(); }
void MiniTimelineStrip::parentHierarchyChanged() { showStateChanged(); }

void MiniTimelineStrip::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (TimelineColours::current().ribbon));
    if (latch.isLatched())
    {
        g.setColour (juce::Colour (modalcolours::argb (modalcolours::text, 0xffe0e0e6)));
        g.drawText ("Mini timeline unavailable", getLocalBounds(), juce::Justification::centred, false);
    }
}

std::vector<scenario::MiniMarkerPaint> MiniTimelineStrip::markerPaintForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (capturePaint && view != nullptr && ! closing) return view->markerPaint;
   #endif
    return {};
}

std::int64_t MiniTimelineStrip::shownEndForScenario() const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (view != nullptr && ! closing) return view->state.end;
   #endif
    return -1;
}

bool MiniTimelineStrip::clickSampleForScenario (std::int64_t sample)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return window != nullptr && ! closing && window->clickControlForScenario ("sample:" + std::to_string (sample));
   #else
    (void) sample;
    return false;
   #endif
}

bool MiniTimelineStrip::clickMarkerForScenario (int index)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return window != nullptr && ! closing && window->clickControlForScenario ("marker:" + std::to_string (index));
   #else
    (void) index;
    return false;
   #endif
}

bool MiniTimelineStrip::pressKeyForScenario (const std::string& description)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return window != nullptr && ! closing && window->inputForScenario (description);
   #else
    (void) description;
    return false;
   #endif
}
} // namespace duskstudio
