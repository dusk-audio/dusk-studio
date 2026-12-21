#pragma once

#include "ui/imgui/DuskTheme.h"
#include <catch2/catch_test_macros.hpp>

namespace duskstudio::test
{
template <typename Panel>
void checkModalAppearance (Panel& panel)
{
    REQUIRE (panel.view->followsAppearance());
    const auto painted = [] (ImU32 colour)
    {
        const auto* data = ImGui::GetDrawData();
        for (int i = 0; i < data->CmdListsCount; ++i)
            for (const auto& vertex : data->CmdLists[i]->VtxBuffer)
                if (vertex.col == colour) return true;
        return false;
    };
    const auto& light = imgui::consolePalette (true).widgets;
    panel.frame (true);
    CHECK (painted (light.panelFill));
    CHECK (painted (light.textBright));
    CHECK (painted (light.fieldFill));
    panel.frame (false);
    CHECK_FALSE (painted (light.panelFill));
}
} // namespace duskstudio::test
