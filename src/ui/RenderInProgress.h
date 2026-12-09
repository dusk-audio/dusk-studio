#pragma once

#include <algorithm>
#include <vector>

namespace duskstudio
{
// A modal body whose render runs on a worker thread that owns the transport
// and the audio callback until it stops: bounce, mixdown, mastering export and
// freeze. Anything that would stop the transport or detach audio from the
// message thread has to cancel the render through here and wait for it first.
struct RenderInProgress
{
    virtual ~RenderInProgress() = default;
    virtual bool isRenderRunning() const = 0;
    // Running, or stopped with its result not yet taken in on the message
    // thread (a freeze commits on the dialog's next tick). What a quit waits on.
    virtual bool hasUnfinishedRender() const = 0;
    // What the dialog's Cancel does mid-render. Returns at once: the worker
    // stops at its next block and hands the engine back on the message thread,
    // so the caller must not block that thread waiting for it.
    virtual void cancelRender() = 0;
    // Fills "finish or cancel the <name> first" when something is refused.
    virtual const char* renderName() const = 0;
};

// The renders run from a dialog outside the shell's modal stack, such as the
// console's freeze panel, so the paths that look for renders there find these too.
// Message thread only.
inline std::vector<RenderInProgress*>& hostedRenders()
{
    // Leaked on purpose, as the modal stack is: a host may unregister during static teardown.
    static auto* renders = new std::vector<RenderInProgress*>();
    return *renders;
}

// Lists a render in hostedRenders for as long as it lives.
class HostedRender final
{
public:
    explicit HostedRender (RenderInProgress& render) : listed (&render) { hostedRenders().push_back (listed); }
    ~HostedRender()
    {
        auto& renders = hostedRenders();
        renders.erase (std::remove (renders.begin(), renders.end(), listed), renders.end());
    }
    HostedRender (const HostedRender&) = delete;
    HostedRender& operator= (const HostedRender&) = delete;

private:
    RenderInProgress* listed;
};
} // namespace duskstudio
