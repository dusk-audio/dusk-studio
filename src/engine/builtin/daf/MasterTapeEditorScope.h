#pragma once

namespace duskstudio::builtin
{
// DAF constructs the editor synchronously through a parameterless UI factory.
class MasterTapeEditorScope
{
public:
    MasterTapeEditorScope() noexcept : previous (creatingMasterEditor) { creatingMasterEditor = true; }
    ~MasterTapeEditorScope() { creatingMasterEditor = previous; }

    MasterTapeEditorScope (const MasterTapeEditorScope&) = delete;
    MasterTapeEditorScope& operator= (const MasterTapeEditorScope&) = delete;

    static bool isActive() noexcept { return creatingMasterEditor; }

private:
    inline static thread_local bool creatingMasterEditor = false;
    const bool previous;
};
}
