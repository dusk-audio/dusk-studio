#include <catch2/catch_test_macros.hpp>

#include "ui/AlertLayout.h"
#include "ui/imgui/AlertView.h"
#include "ui/imgui/DuskTheme.h"
#include "ModalAppearance.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

// The alerts' rules, their layout and the native view that draws them, with no window
// and no GL: a frame is submitted, pointer and key events go through Dear ImGui's own
// input queue, and what is asserted is which button the view reports pressed.

namespace al = duskstudio::alerts;
namespace dw = DuskWidgets;
using duskstudio::imgui::AlertContent;
using duskstudio::imgui::DuskPanelView;
using duskstudio::imgui::KeyChord;

namespace
{
// One unit per character, whatever the size.
float characters (const std::string& text, float)
{
    float count = 0.0f;
    for (const char c : text)
        if ((static_cast<unsigned char> (c) & 0xc0) != 0x80) count += 1.0f;
    return count;
}

// Seven pixels a character, roughly a 13 px face.
float sevenEach (const std::string& text, float size)
{
    return characters (text, size) * 7.0f;
}

struct Press
{
    int button = -1;
    std::string text;
};

class HeadlessAlert
{
public:
    explicit HeadlessAlert (al::Spec spec)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.DisplaySize = ImVec2 (800.0f, 800.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;

        AlertContent content;
        content.spec = std::move (spec);
        content.pressed = [this] (int button, const std::string& text) { presses.push_back ({ button, text }); };
        view = duskstudio::imgui::makeAlertView (std::move (content));
        frame();
        frame();
    }

    ~HeadlessAlert()
    {
        view.reset();
        ImGui::DestroyContext (context);
    }

    void frame (bool light = false)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##panel", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                                              | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &duskstudio::imgui::consolePalette (light).widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.scale = 1.0f;
        view->draw (ctx, ImVec2 (0.0f, 0.0f), view->preferredSize());
        ImGui::End();
        ImGui::Render();
    }

    void key (ImGuiKey key, bool shift = false)
    {
        auto& io = ImGui::GetIO();
        if (shift) io.AddKeyEvent (ImGuiMod_Shift, true);
        io.AddKeyEvent (key, true);
        frame();
        io.AddKeyEvent (key, false);
        if (shift) io.AddKeyEvent (ImGuiMod_Shift, false);
        frame();
    }

    void type (const std::string& text)
    {
        ImGui::GetIO().AddInputCharactersUTF8 (text.c_str());
        frame();
    }

    void pointer (ImVec2 point)
    {
        ImGui::GetIO().AddMousePosEvent (point.x, point.y);
        frame();
    }

    void button (bool down)
    {
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, down);
        frame();
    }

    bool click (const std::string& control)
    {
        ImVec2 point;
        if (! view->controlPointForScenario (control, point))
            return false;
        pointer (point);
        button (true);
        button (false);
        return true;
    }

    std::unique_ptr<DuskPanelView> view;
    std::vector<Press> presses;

private:
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
};

std::vector<al::Button> threeChoices()
{
    return { { "Cancel", false }, { "Discard", true }, { "Save", false } };
}
} // namespace

TEST_CASE ("Alert rules: what Return, Escape and an outside press mean for each kind", "[alerts]")
{
    const auto info = al::infoSpec ("Saved", "Done.");
    CHECK (al::defaultButton (info) == 0);
    CHECK (al::cancelButton (info) == 0);

    const auto confirm = al::confirmSpec ("Retime?", "Body", "Apply", "Cancel", false);
    REQUIRE (confirm.buttons.size() == 2);
    CHECK (confirm.buttons[0].label == "Cancel");
    CHECK (confirm.buttons[1].label == "Apply");
    CHECK (al::defaultButton (confirm) == 1);
    CHECK (al::cancelButton (confirm) == 0);

    const auto destructive = al::confirmSpec ("Delete?", "Body", "Delete", "Cancel", true);
    CHECK (destructive.buttons[1].destructive);
    CHECK_FALSE (destructive.buttons[0].destructive);
    CHECK (al::defaultButton (destructive) == 1);
    CHECK (al::cancelButton (destructive) == -1);

    const auto decision = al::decisionSpec ("Unsaved", "Body", threeChoices());
    CHECK (al::defaultButton (decision) == -1);
    CHECK (al::cancelButton (decision) == -1);

    const auto text = al::textSpec ("Rename", "Name:", "Take 1");
    CHECK (text.buttons[0].label == "Cancel");
    CHECK (text.buttons[1].label == "OK");
    CHECK (al::defaultButton (text) == 1);
    CHECK (al::cancelButton (text) == 0);
    CHECK (al::acceptsText (text, 1));
    CHECK_FALSE (al::acceptsText (text, 0));
    CHECK_FALSE (al::acceptsText (confirm, 1));
}

TEST_CASE ("Alert Tab walks the buttons round from either end", "[alerts]")
{
    const auto decision = al::decisionSpec ("Unsaved", "Body", threeChoices());
    CHECK (al::stepFocus (decision, -1, 1) == 0);
    CHECK (al::stepFocus (decision, -1, -1) == 2);
    CHECK (al::stepFocus (decision, 2, 1) == 0);
    CHECK (al::stepFocus (decision, 0, -1) == 2);
    CHECK (al::stepFocus (al::decisionSpec ("t", "m", {}), -1, 1) == -1);
}

TEST_CASE ("Alert messages wrap at newlines, between words and inside a long word", "[alerts]")
{
    using Lines = std::vector<std::string>;
    CHECK (al::wrap ("aaa bbb ccc", 7.0f, 13.0f, characters) == Lines { "aaa bbb", "ccc" });
    CHECK (al::wrap ("one\n\ntwo", 20.0f, 13.0f, characters) == Lines { "one", "", "two" });
    CHECK (al::wrap ("one\r\ntwo", 20.0f, 13.0f, characters) == Lines { "one", "two" });
    CHECK (al::wrap ("    indented words here", 12.0f, 13.0f, characters) == Lines { "    indented", "words here" });
    CHECK (al::wrap ("abcdefghij", 4.0f, 13.0f, characters) == Lines { "abcd", "efgh", "ij" });
    CHECK (al::wrap ("go abcdefghij", 4.0f, 13.0f, characters) == Lines { "go", "abcd", "efgh", "ij" });
    CHECK (al::wrap ("\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9", 2.0f, 13.0f, characters)
           == Lines { "\xc3\xa9\xc3\xa9", "\xc3\xa9\xc3\xa9", "\xc3\xa9" });
    CHECK (al::wrap ("", 10.0f, 13.0f, characters) == Lines { "" });
}

TEST_CASE ("Alert layout keeps the buttons bottom right and sizes the panel to its message", "[alerts]")
{
    SECTION ("an info alert")
    {
        const auto laid = al::layout (al::infoSpec ("Saved", "Done."), sevenEach);
        CHECK (laid.width == 460);
        CHECK (laid.height == al::kMinHeight);
        REQUIRE (laid.buttons.size() == 1);
        CHECK (laid.buttons[0].x + laid.buttons[0].width == laid.width - al::kPad);
        CHECK (laid.buttons[0].y + laid.buttons[0].height == laid.height - al::kPad);
        CHECK (laid.lines == std::vector<std::string> { "Done." });
    }
    SECTION ("an empty message")
    {
        const auto laid = al::layout (al::infoSpec ("Saved", ""), sevenEach);
        CHECK (laid.lines == std::vector<std::string> { al::kNoMessage });
    }
    SECTION ("a confirm puts its primary rightmost")
    {
        const auto laid = al::layout (al::confirmSpec ("Retime?", "Body", "Apply", "Cancel", false), sevenEach);
        CHECK (laid.width == 480);
        REQUIRE (laid.buttons.size() == 2);
        CHECK (laid.buttons[1].width == 110);
        CHECK (laid.buttons[0].x + laid.buttons[0].width + al::kButtonGap == laid.buttons[1].x);
        CHECK (al::buttonAt (laid, laid.buttons[1].x + 2, laid.buttons[1].y + 2) == 1);
        CHECK (al::buttonAt (laid, laid.buttons[0].x + 2, laid.buttons[0].y + 2) == 0);
        CHECK (al::buttonAt (laid, 2, 2) == -1);
    }
    SECTION ("a long message grows the panel up to its cap")
    {
        std::string message;
        for (int line = 0; line < 12; ++line)
            message += "line\n";
        const auto taller = al::layout (al::infoSpec ("t", message), sevenEach);
        CHECK (taller.height > al::kMinHeight);
        CHECK (taller.body.height >= static_cast<int> (taller.lines.size()) * al::kLineHeight);
        for (int line = 0; line < 60; ++line)
            message += "line\n";
        CHECK (al::layout (al::infoSpec ("t", message), sevenEach).height == al::kMaxHeight);
    }
    SECTION ("a decision widens for its labels")
    {
        const auto laid = al::layout (al::decisionSpec ("t", "m", { { "Keep the recording and carry on", false },
                                                                    { "Discard everything recorded so far", true },
                                                                    { "Save", false } }), sevenEach);
        REQUIRE (laid.buttons.size() == 3);
        CHECK (laid.buttons[0].x >= al::kPad);
        CHECK (laid.buttons[0].width >= 31 * 7 + al::kButtonTextPad);
        CHECK (laid.buttons[2].width == 110);
    }
    SECTION ("a text input has its field under the prompt")
    {
        const auto laid = al::layout (al::textSpec ("Rename", "Name:", "x"), sevenEach);
        CHECK (laid.height == al::kMinHeight);
        CHECK (laid.field.y > laid.body.y);
        CHECK (laid.field.y + laid.field.height < laid.buttons[0].y);
        CHECK (laid.field.width == laid.width - 2 * al::kPad);
    }
    SECTION ("a window that cuts the panel down keeps the buttons on its bottom edge")
    {
        const auto laid = al::layout (al::infoSpec ("t", "m"), sevenEach, 300, 150);
        CHECK (laid.buttons[0].y + laid.buttons[0].height == 150 - al::kPad);
        CHECK (laid.buttons[0].x + laid.buttons[0].width == 300 - al::kPad);
    }
}

TEST_CASE ("Alert view presses a button that is clicked and released on it", "[alerts][imgui]")
{
    HeadlessAlert alert (al::confirmSpec ("Retime?", "Body", "Apply", "Cancel", false));
    REQUIRE (alert.click ("Apply"));
    REQUIRE (alert.presses.size() == 1);
    CHECK (alert.presses[0].button == 1);

    HeadlessAlert dragged (al::confirmSpec ("Retime?", "Body", "Apply", "Cancel", false));
    ImVec2 apply, cancel;
    REQUIRE (dragged.view->controlPointForScenario ("Apply", apply));
    REQUIRE (dragged.view->controlPointForScenario ("Cancel", cancel));
    dragged.pointer (apply);
    dragged.button (true);
    dragged.pointer (cancel);
    dragged.button (false);
    CHECK (dragged.presses.empty());
    CHECK_FALSE (dragged.view->controlPointForScenario ("Delete", apply));
}

TEST_CASE ("Alert view takes Return, Tab and Escape by the alert's rules", "[alerts][imgui]")
{
    SECTION ("Return presses the default")
    {
        HeadlessAlert alert (al::confirmSpec ("Retime?", "Body", "Apply", "Cancel", false));
        alert.key (ImGuiKey_Enter);
        REQUIRE (alert.presses.size() == 1);
        CHECK (alert.presses[0].button == 1);
        alert.key (ImGuiKey_Enter);
        CHECK (alert.presses.size() == 1);
    }
    SECTION ("Tab moves Return to another button")
    {
        HeadlessAlert alert (al::confirmSpec ("Retime?", "Body", "Apply", "Cancel", false));
        alert.key (ImGuiKey_Tab);
        alert.key (ImGuiKey_KeypadEnter);
        REQUIRE (alert.presses.size() == 1);
        CHECK (alert.presses[0].button == 0);
    }
    SECTION ("a decision takes Return only on the button Tab moved to")
    {
        HeadlessAlert alert (al::decisionSpec ("Unsaved", "Body", threeChoices()));
        alert.key (ImGuiKey_Enter);
        alert.key (ImGuiKey_Escape);
        CHECK (alert.presses.empty());
        alert.key (ImGuiKey_Tab, true);
        alert.key (ImGuiKey_Tab, true);
        alert.key (ImGuiKey_Enter);
        REQUIRE (alert.presses.size() == 1);
        CHECK (alert.presses[0].button == 1);
    }
    SECTION ("Escape presses the cancel button")
    {
        HeadlessAlert alert (al::confirmSpec ("Retime?", "Body", "Apply", "Cancel", false));
        alert.key (ImGuiKey_Escape);
        REQUIRE (alert.presses.size() == 1);
        CHECK (alert.presses[0].button == 0);

        HeadlessAlert info (al::infoSpec ("Saved", "Done."));
        info.key (ImGuiKey_Escape);
        REQUIRE (info.presses.size() == 1);
        CHECK (info.presses[0].button == 0);
    }
    SECTION ("a destructive confirm ignores Escape")
    {
        HeadlessAlert alert (al::confirmSpec ("Delete?", "Body", "Delete", "Cancel", true));
        alert.key (ImGuiKey_Escape);
        CHECK (alert.presses.empty());
    }
    SECTION ("the keys the view keeps")
    {
        HeadlessAlert alert (al::infoSpec ("Saved", "Done."));
        CHECK (alert.view->keepsKey (KeyChord { ImGuiKey_Enter }));
        CHECK (alert.view->keepsKey (KeyChord { ImGuiKey_Tab, false, false, true }));
        CHECK (alert.view->keepsKey (KeyChord { ImGuiKey_Escape }));
        CHECK_FALSE (alert.view->keepsKey (KeyChord { ImGuiKey_Space }));
        CHECK_FALSE (alert.view->keepsKey (KeyChord { ImGuiKey_Z, true }));
        CHECK_FALSE (alert.view->capturesKeyboard());
        CHECK_FALSE (alert.view->escapeDismisses());
    }
}

TEST_CASE ("Alert text input opens with its text selected and returns what was typed", "[alerts][imgui]")
{
    SECTION ("typing replaces the selected text, and Return accepts it")
    {
        HeadlessAlert alert (al::textSpec ("Rename", "Name:", "Take 1"));
        duskstudio::test::checkModalAppearance (alert);
        CHECK (alert.view->capturesKeyboard());
        alert.type ("Verse 2");
        alert.key (ImGuiKey_Enter);
        REQUIRE (alert.presses.size() == 1);
        CHECK (alert.presses[0].button == 1);
        CHECK (alert.presses[0].text == "Verse 2");
    }
    SECTION ("OK carries the text and Cancel does not")
    {
        HeadlessAlert accepted (al::textSpec ("Rename", "Name:", "Take 1"));
        REQUIRE (accepted.click ("OK"));
        REQUIRE (accepted.presses.size() == 1);
        CHECK (accepted.presses[0].text == "Take 1");

        HeadlessAlert cancelled (al::textSpec ("Rename", "Name:", "Take 1"));
        cancelled.type ("x");
        REQUIRE (cancelled.click ("Cancel"));
        REQUIRE (cancelled.presses.size() == 1);
        CHECK (cancelled.presses[0].button == 0);
        CHECK (cancelled.presses[0].text.empty());
    }
    SECTION ("Escape cancels the edit")
    {
        HeadlessAlert alert (al::textSpec ("Rename", "Name:", "Take 1"));
        alert.type ("abc");
        alert.key (ImGuiKey_Escape);
        REQUIRE (alert.presses.size() == 1);
        CHECK (alert.presses[0].button == 0);
    }
    SECTION ("a press elsewhere on the alert leaves the field the keyboard")
    {
        HeadlessAlert alert (al::textSpec ("Rename", "Name:", ""));
        alert.click ("at:0.5,0.1");
        alert.frame();
        CHECK (alert.view->capturesKeyboard());
        alert.type ("ab");
        alert.key (ImGuiKey_Enter);
        REQUIRE (alert.presses.size() == 1);
        CHECK (alert.presses[0].text == "ab");
    }
}
