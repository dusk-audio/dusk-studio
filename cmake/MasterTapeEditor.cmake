function(duskstudio_replace_master_tape_editor_text old new)
    string(FIND "${source}" "${old}" found)
    if(found LESS 0)
        message(FATAL_ERROR "The Tape Machine 2 editor no longer matches its console profile: ${old}")
    endif()
    string(REPLACE "${old}" "${new}" source "${source}")
    set(source "${source}" PARENT_SCOPE)
endfunction()

function(duskstudio_master_tape_editor_ui out plugin_dir)
    set(input "${plugin_dir}/TapeMachineUI.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
    file(READ "${input}" source)
    string(REPLACE "\r\n" "\n" source "${source}")

    duskstudio_replace_master_tape_editor_text([=[#include "DafUI.hpp"]=] [=[#include "DafUI.hpp"
#include "MasterTapeEditorScope.h"]=])
    duskstudio_replace_master_tape_editor_text([=[class TapeMachineUI : public duskdaf::RestingEditor<UI>, public duskdaf::ParamHost
{
public:]=] [=[class TapeMachineUI : public duskdaf::RestingEditor<UI>, public duskdaf::ParamHost
{
    const bool masterEditor = duskstudio::builtin::MasterTapeEditorScope::isActive();

public:]=])
    duskstudio_replace_master_tape_editor_text([=[    void drawHeader(ImDrawList* dl)
    {]=] [=[    void drawHeader(ImDrawList* dl)
    {
        if (masterEditor)
            text(dl, 42, 17, 15, kColInk, "MASTER", -1, true);
        else
            drawNameplate(dl);
]=])

    set(start "        // Title nameplate + machine badge")
    set(end "        // preset browser, centred between the title")
    string(FIND "${source}" "${start}" begin_nameplate)
    string(FIND "${source}" "${end}" end_nameplate)
    if(begin_nameplate LESS 0 OR end_nameplate LESS_EQUAL begin_nameplate)
        message(FATAL_ERROR "Cannot locate the Tape Machine 2 nameplate")
    endif()
    math(EXPR nameplate_length "${end_nameplate} - ${begin_nameplate}")
    string(SUBSTRING "${source}" ${begin_nameplate} ${nameplate_length} nameplate)
    duskstudio_replace_master_tape_editor_text("${nameplate}" "")
    duskstudio_replace_master_tape_editor_text(
        "    void drawHeader(ImDrawList* dl)"
        "    void drawNameplate(ImDrawList* dl)\n    {\n${nameplate}    }\n\n    void drawHeader(ImDrawList* dl)")

    set(output "${CMAKE_CURRENT_BINARY_DIR}/generated/master-tape-editor/TapeMachineUI.cpp")
    file(CONFIGURE OUTPUT "${output}" CONTENT "${source}" @ONLY)
    set(${out} "${output}" PARENT_SCOPE)
endfunction()
