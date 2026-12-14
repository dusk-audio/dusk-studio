#pragma once

#include "../imgui/DuskPanelWindow.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace duskstudio
{
class DuskMultisampleProcessor;

namespace imgui
{
struct SoundfontLoadStatus
{
    std::string target;
    std::string error;
};

struct SoundfontEditorActions
{
    std::function<DuskMultisampleProcessor*()> processor;
    std::shared_ptr<SoundfontLoadStatus> status;
    std::function<bool()> loadPending;
    std::function<void()> openLibrary;
    std::function<void (std::function<void (const std::filesystem::path&)>)> browse;
    std::function<void (std::filesystem::path, int, std::function<void (bool, std::string)>)> replace;
    std::function<void()> clear;
};

std::unique_ptr<DuskPanelView> makeSoundfontEditor (SoundfontEditorActions actions);
} // namespace imgui
} // namespace duskstudio
