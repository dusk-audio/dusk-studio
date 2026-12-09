#pragma once

#include "FileBrowserChoice.h"

#include <filesystem>
#include <functional>
#include <string>

// The app's file browser over its main window, for code that names files by path.
// It is the same in-window browser as DuskFileBrowser.h, with the same rules.
namespace duskstudio::filebrowser
{
struct Request
{
    std::string title;             // shown in the browser's header
    std::filesystem::path initial; // the start: a file to select in Save, or a folder; empty is home
    std::string patterns;          // "*.wav;*.aiff"; empty is any file
    Mode mode = Mode::Open;
    bool selectDirectories = false;
};

// `onResult` fires once with the chosen path, or an empty one when the browser
// was cancelled or replaced. False, and no call, when there is no main window.
bool choose (Request request, std::function<void (const std::filesystem::path&)> onResult);
} // namespace duskstudio::filebrowser
