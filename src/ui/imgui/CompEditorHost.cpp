#include "CompEditorHost.h"
#include "../../dsp/MultiCompStage.h"
#include "../../engine/builtin/DafPlugin.h"
#include "../../foundation/MessageThread.h"

#include <DearImGui/imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "DuskPanelWindow.h"
#endif

namespace duskstudio::imgui
{
namespace
{
constexpr unsigned int kTrackTitleHeight = 28;

#if DUSKSTUDIO_HAS_NATIVE_UI
class CompTrackTitle final : public DuskPanelView
{
public:
    explicit CompTrackTitle (std::function<std::string()> name) : trackName (std::move (name)) {}

    ImVec2 preferredSize() const override { return { 1.0f, static_cast<float> (kTrackTitleHeight) }; }
    bool wantsPlate() const override { return false; }
    bool drawsBoldCaptions() const override { return true; }
    bool marksMissingGlyphs() const override { return true; }
    GlyphTally nameGlyphsForScenario() const override { return names; }
    std::optional<std::uint64_t> liveStamp() override { return StampHash {}.add (trackName()).value; }

    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override
    {
        // Match Multi-Comp's mode row at the seam between the two surfaces.
        ctx.dl->AddRectFilled (origin, { origin.x + size.x, origin.y + size.y }, IM_COL32 (21, 22, 25, 255));
        const float inset = ctx.s (10.0f);
        const float room = size.x - inset * 2.0f;
        const float fontSize = std::min (ctx.s (14.0f), size.y * 0.8f);
        names = {};
        if (room <= 0.0f || fontSize <= 0.0f) return;
        auto* const font = ctx.fonts->titleBold;
        const auto text = panelText (trackName(), font, fontSize, room, "\xe2\x80\xa6");
        names.add (font, text);
        DuskWidgets::text (ctx, font, fontSize, { origin.x + inset, origin.y + (size.y - fontSize) * 0.5f },
                          room, IM_COL32 (228, 229, 231, 255), text.c_str());
    }

private:
    std::function<std::string()> trackName;
    GlyphTally names;
};
#endif

bool switchTurnedOff (CompParamId id, float value) noexcept
{
    const auto& spec = compParamSpec (id);
    return spec.integer && spec.hostMax - spec.hostMin < 1.5f && value < spec.hostMin + 0.5f;
}

int indexOfSymbol (MultiCompStage& stage, const std::string& symbol)
{
    const auto& params = stage.plugin().params();
    for (std::size_t i = 0; i < params.size(); ++i)
        if (params[i].symbol == symbol)
            return (int) i;
    return -1;
}
} // namespace

float compEditorValue (const MultiCompStage& stage, const CompEditorTarget& target, int index) noexcept
{
    const int mode = target.stripMode != nullptr ? target.stripMode->load (std::memory_order_relaxed) : 0;
    return stage.sessionValue (*target.comp, target.engaged->load (std::memory_order_relaxed), mode, index);
}

void compEditorEdit (const MultiCompStage& stage, const CompEditorTarget& target,
                     int index, float value) noexcept
{
    stage.setSessionValue (*target.comp, *target.engaged, target.stripMode, index, value);
    if (stage.isEngageParam (index))
        return;
    if (stage.isModeParam (index))
    {
        if (target.stripMode != nullptr && target.modePicked != nullptr && std::isfinite (value)
            && target.stripMode->load (std::memory_order_relaxed) == (int) std::lround (value))
            target.modePicked->store (true, std::memory_order_relaxed);
        return;
    }
    const auto id = stage.sessionParam (index);
    if (! id)
        return;
    const bool engages = target.engagedOnlyBy ? *id == *target.engagedOnlyBy
                                              : ! switchTurnedOff (*id, value);
    if (engages)
        target.engaged->store (true, std::memory_order_relaxed);
}

struct CompEditorHost::Impl final : private dusk::Timer
{
    Impl (std::function<MultiCompStage&()> running, CompEditorTarget bound, std::function<std::string()> name)
        : runningStage (std::move (running)), target (bound), trackName (std::move (name)),
          host ("comp-editor", "The compressor editor", firstFrameMarkerPath ("comp-editor"))
    {
        // Every call reads the stage the open editor was built from, never the
        // running one, so the values and the meters always come from one instance.
        DafEditorHost::Unit unit;
        unit.createEditor = [this] (std::uintptr_t parent, std::uint32_t width, std::uint32_t height,
                                    double scale, builtin::DafEditorCallbacks editorCallbacks,
                                    std::string& error) -> std::unique_ptr<builtin::DafEditor>
        {
            if (shown == nullptr)
            {
                error = "no compressor is bound.";
                return nullptr;
            }
            // The editor reads every control back from the plug-in as it draws
            // its first frame.
            const int mode = target.stripMode != nullptr ? target.stripMode->load (std::memory_order_relaxed) : 0;
            shown->seedEditor (*target.comp, target.engaged->load (std::memory_order_relaxed), mode);
            return shown->plugin().createEditor (parent, width, height, scale, std::move (editorCallbacks), error);
        };
        // Reflect edits the fixed-latency strip cannot accept, such as Digital lookahead.
        unit.reflectConformedEdits = true;
        unit.paramCount = [this] { return shown != nullptr ? (int) shown->plugin().params().size() : 0; };
        unit.paramValue = [this] (int index)
            { return shown != nullptr ? compEditorValue (*shown, target, index) : 0.0f; };
        unit.setParam = [this] (int index, float value)
        {
            if (shown != nullptr)
                compEditorEdit (*shown, target, index, value);
        };
        host.setUnit (std::move (unit));
    }

    ~Impl() override { shutdown(); }

    std::uint32_t designHeight() const
    {
        return runningStage().plugin().editorHeight() + (trackName ? kTrackTitleHeight : 0);
    }

    std::uint32_t titleHeight (DafEditorHost::Geometry frame) const
    {
        if (! trackName || frame.height < 4) return 0;
        const auto height = std::lround (static_cast<double> (frame.height) * kTrackTitleHeight / designHeight());
        return static_cast<std::uint32_t> (std::clamp (height, 2l, static_cast<long> (frame.height - 2)));
    }

    DafEditorHost::Geometry editorGeometry (DafEditorHost::Geometry frame) const
    {
        const auto height = titleHeight (frame);
        frame.y += static_cast<int> (height);
        frame.height -= height;
        return frame;
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    DuskPanelWindow::Geometry titleGeometry (DafEditorHost::Geometry frame) const
    {
        return { frame.x, frame.y, frame.width, titleHeight (frame), frame.scaleFactor };
    }
   #endif

    void retireTitle()
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        DuskPanelWindow::retire (std::move (title));
       #endif
    }

    // The stage the editor draws keeps the session's values in its plug-in,
    // which the editor reads back, and carries the button, for as long as the
    // editor is up.
    void show (MultiCompStage* stage)
    {
        if (stage == shown) return;
        if (shown != nullptr)
        {
            shown->setEditorOpen (false);
            shown->setEditorButton (nullptr);
        }
        shown = stage;
        asked.reset();
        if (shown != nullptr)
        {
            shown->setEditorOpen (true);
            if (button.state) shown->setEditorButton (&nativeButton);
        }
    }

    static bool buttonState (void* context, char* caption, std::size_t size)
    {
        auto& self = *static_cast<Impl*> (context);
        std::string text;
        const bool lit = self.button.state && self.button.state (text);
        if (size > 0)
        {
            const auto length = std::min (text.size(), size - 1);
            text.copy (caption, length);
            caption[length] = '\0';
        }
        self.asked = std::make_pair (std::move (text), lit);
        return lit;
    }

    // Multi-Comp invokes this inside its button's frame. Read its bounds before
    // returning to the donor, then map the editor pixels to the parent's units.
    static void buttonPressed (void* context, float x, float y, float width, float height)
    {
        auto& self = *static_cast<Impl*> (context);
        if (! self.button.pressed || width <= 0.0f || height <= 0.0f) return;
        const auto g = self.callbacks.geometry ? self.editorGeometry (self.callbacks.geometry())
                                               : DafEditorHost::Geometry {};
        const bool inFrame = ImGui::GetCurrentContext() != nullptr;
        const auto origin = inFrame ? ImGui::GetItemRectMin() : ImVec2 { x, y };
        const auto end = inFrame ? ImGui::GetItemRectMax() : origin;
        const int left = g.x + (int) std::lround ((double) origin.x / width * g.width);
        const int top = g.y + (int) std::lround ((double) origin.y / height * g.height);
        const int bottom = g.y + (int) std::lround ((double) end.y / height * g.height);
        const auto at = buttonWentDown();
        dusk::callAsync ([guard = std::weak_ptr<char> (self.alive), &self, left, top, bottom, at]
        {
            if (! guard.expired() && self.button.pressed) self.button.pressed (left, top, bottom, at);
        });
    }

    // The editor calls pressed on the button's release, inside its frame with its Dear
    // ImGui context current: the press went down as long before as the button was held.
    // None for a press that was not a click.
    static std::optional<std::chrono::steady_clock::time_point> buttonWentDown()
    {
        if (ImGui::GetCurrentContext() == nullptr || ! ImGui::IsMouseReleased (ImGuiMouseButton_Left))
            return std::nullopt;
        const double held = std::max (0.0, ImGui::GetTime() - ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left]);
        return std::chrono::steady_clock::now()
             - std::chrono::duration_cast<std::chrono::steady_clock::duration> (std::chrono::duration<double> (held));
    }

    void setCallbacks (DafEditorHost::Callbacks given, std::function<void()> onTitlePress)
    {
        callbacks = std::move (given);
        titlePressed = std::move (onTitlePress);
        DafEditorHost::Callbacks wrapped;
        wrapped.closed = [this]
        {
            forget();
            if (callbacks.closed) callbacks.closed();
        };
        wrapped.geometry = [this]
        {
            return callbacks.geometry ? editorGeometry (callbacks.geometry()) : DafEditorHost::Geometry {};
        };
        host.setCallbacks (std::move (wrapped));
    }

    bool open (std::uintptr_t parent, DafEditorHost::Geometry geometry)
    {
        stopTimer();
        closing = false;
        titleFailure.clear();
        show (&runningStage());
        if (! host.open (parent, editorGeometry (geometry)))
        {
            show (nullptr);
            return false;
        }
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (trackName)
        {
            title = std::make_unique<DuskPanelWindow> ("dusk-studio-comp-title", "comp-editor-title",
                                                      "The compressor track title");
            title->setTakesKeyboardOnOpen (false);
            title->setView (std::make_unique<CompTrackTitle> (
                [guard = std::weak_ptr<char> (alive), name = trackName]
                { return guard.expired() ? std::string {} : name(); }));
            DuskPanelWindow::Callbacks titleCallbacks;
            titleCallbacks.dismissed = [this] { close(); };
            titleCallbacks.pressed = [this] { if (titlePressed) titlePressed(); };
            titleCallbacks.geometry = [this, geometry]
                { return titleGeometry (callbacks.geometry ? callbacks.geometry() : geometry); };
            title->setCallbacks (std::move (titleCallbacks));
            if (! title->open (parent, titleGeometry (geometry)))
            {
                titleFailure = title->lastOpenFailure();
                if (titleFailure.empty()) titleFailure = "The compressor track title could not open.";
                shutdown();
                return false;
            }
        }
       #endif
        nativeParent = parent;
        startTimerHz (10);
        return true;
    }

    void close()
    {
        if (! host.isOpen()) return;
        closing = true;
        stopTimer();
        retireTitle();
        host.close();
    }

    void shutdown()
    {
        host.shutdown();
        forget();
    }

    void forget()
    {
        stopTimer();
        retireTitle();
        show (nullptr);
        closing = false;
    }

    // A rebuild keeps the dim and everything else the popup put up: only a
    // rebuild that cannot open reports the editor closed.
    void timerCallback() override
    {
        if (closing || shown == nullptr || ! host.isOpen()) return;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (title != nullptr && ! title->isOpen())
        {
            close();
            return;
        }
       #endif
        auto& running = runningStage();
        if (&running == shown) return;
        show (&running);
        const auto geometry = callbacks.geometry ? callbacks.geometry() : DafEditorHost::Geometry {};
        if (host.open (nativeParent, editorGeometry (geometry))) return;
        forget();
        if (callbacks.closed) callbacks.closed();
    }

    std::function<MultiCompStage&()> runningStage;
    CompEditorTarget target;
    std::function<std::string()> trackName;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<DuskPanelWindow> title;
   #endif
    std::string titleFailure;
    CompEditorButton button;
    builtin::MultiComp2HostButton nativeButton { this, &Impl::buttonState, &Impl::buttonPressed };
    std::optional<std::pair<std::string, bool>> asked;
    std::shared_ptr<char> alive = std::make_shared<char>();
    DafEditorHost host;
    DafEditorHost::Callbacks callbacks;
    std::function<void()> titlePressed;
    MultiCompStage* shown = nullptr;
    std::uintptr_t nativeParent = 0;
    bool closing = false;
};

CompEditorHost::CompEditorHost (std::function<MultiCompStage&()> runningStage, CompEditorTarget target,
                                std::function<std::string()> trackName)
    : impl (std::make_unique<Impl> (std::move (runningStage), target, std::move (trackName)))
{
}

CompEditorHost::~CompEditorHost() = default;

void CompEditorHost::setCallbacks (DafEditorHost::Callbacks callbacks, std::function<void()> titlePressed)
{
    impl->setCallbacks (std::move (callbacks), std::move (titlePressed));
}

void CompEditorHost::setButton (CompEditorButton button)
{
    impl->button = std::move (button);
}

std::uint32_t CompEditorHost::designWidth() const { return impl->runningStage().plugin().editorWidth(); }

std::uint32_t CompEditorHost::designHeight() const { return impl->designHeight(); }

bool CompEditorHost::open (std::uintptr_t nativeParent, DafEditorHost::Geometry geometry)
{
    return impl->open (nativeParent, geometry);
}

const std::string& CompEditorHost::lastOpenFailure() const noexcept
{
    return impl->titleFailure.empty() ? impl->host.lastOpenFailure() : impl->titleFailure;
}

void CompEditorHost::close() { impl->close(); }

void CompEditorHost::shutdown() { impl->shutdown(); }

bool CompEditorHost::isOpen() const noexcept { return impl->host.isOpen(); }

bool CompEditorHost::hasRenderedFrame() const noexcept { return impl->host.hasRenderedFrame(); }

std::uintptr_t CompEditorHost::nativeWindow() const noexcept { return impl->host.nativeWindow(); }

const MultiCompStage* CompEditorHost::shownStage() const noexcept
{
    return impl->host.isOpen() ? impl->shown : nullptr;
}

bool CompEditorHost::typingForScenario() const { return impl->host.typingForScenario(); }

bool CompEditorHost::editForScenario (const std::string& symbol, float value)
{
    if (impl->shown == nullptr) return false;
    const int index = indexOfSymbol (*impl->shown, symbol);
    return index >= 0 && impl->host.editForScenario (index, value);
}

std::optional<float> CompEditorHost::shownValueForScenario (const std::string& symbol) const
{
    if (impl->shown == nullptr) return std::nullopt;
    const int index = indexOfSymbol (*impl->shown, symbol);
    return index >= 0 ? impl->host.shownValueForScenario (index) : std::nullopt;
}

std::optional<std::pair<std::string, bool>> CompEditorHost::buttonForScenario() const
{
    return impl->host.isOpen() ? impl->asked : std::nullopt;
}

std::optional<DafEditorHost::Geometry> CompEditorHost::geometryForScenario() const
{
    if (! impl->host.isOpen() || ! impl->callbacks.geometry) return std::nullopt;
    return impl->editorGeometry (impl->callbacks.geometry());
}
} // namespace duskstudio::imgui
