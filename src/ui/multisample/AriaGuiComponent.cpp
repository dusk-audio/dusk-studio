#include "AriaGuiComponent.h"

#include "../../engine/multisample/AriaBank.h"
#include "../../foundation/DesktopLaunch.h"
#include "../../foundation/Text.h"
#include "../imgui/DuskTheme.h"
#include "../imgui/PanelFontFallback.h"
#include "../imgui/PanelTextItems.h"
#include "../imgui/SfzArtwork.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

namespace duskstudio
{
namespace
{
namespace dw = DuskWidgets;
constexpr std::size_t kSkinPixelBytes = 32 * 1024 * 1024;

ImU32 rgba (std::uint32_t argb) noexcept
{
    return IM_COL32 ((argb >> 16) & 255, (argb >> 8) & 255, argb & 255, argb >> 24);
}

ImVec2 centre (ImVec2 min, ImVec2 max) noexcept
{
    return { (min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f };
}

void caption (dw::Context& ctx, ImVec2 min, ImVec2 max, const std::string& text,
              ImU32 colour, float fontHeight, bool fit = true)
{
    auto* font = ctx.fonts != nullptr ? ctx.fonts->textEntry : ImGui::GetFont();
    if (font == nullptr || text.empty())
        return;
    imgui::requestPanelGlyphs (text);
    const float width = max.x - min.x;
    auto extent = font->CalcTextSizeA (fontHeight, std::numeric_limits<float>::max(), 0.0f, text.c_str());
    if (fit && extent.x > width)
    {
        fontHeight = std::max (ctx.s (9.0f), fontHeight * width / extent.x);
        extent = font->CalcTextSizeA (fontHeight, std::numeric_limits<float>::max(), 0.0f, text.c_str());
    }
    const auto mid = centre (min, max);
    const ImVec4 clip (min.x, min.y, max.x, max.y);
    ctx.dl->AddText (font, fontHeight, { mid.x - std::min (width, extent.x) * 0.5f,
                                       mid.y - extent.y * 0.5f },
                     colour, text.c_str(), nullptr, 0.0f, &clip);
}

float effectiveValue (const AriaSkin::Hdcc& hdcc, int cc, float fallback)
{
    const float value = hdcc.read (cc);
    return std::isfinite (value) && value >= 0.0f ? value : fallback;
}

void publishValue (const AriaSkin::Hdcc& hdcc, int cc, float& local, float value)
{
    local = std::clamp (value, 0.0f, 1.0f);
    hdcc.write (cc, local);
}
}

void AriaSkin::Image::draw (ImDrawList& draw, ImVec2 min, ImVec2 max, AriaBounds source, ImU32 tint) const
{
    if (! atlas.ready() || source.isEmpty())
        return;
    const auto uv0 = atlas.uvMin(), uv1 = atlas.uvMax();
    const float du = (uv1.x - uv0.x) / static_cast<float> (std::max (1, pixels->width - 1));
    const float dv = (uv1.y - uv0.y) / static_cast<float> (std::max (1, pixels->height - 1));
    draw.AddImage (atlas.textureId(), min, max,
                   { uv0.x + du * static_cast<float> (source.x), uv0.y + dv * static_cast<float> (source.y) },
                   { uv0.x + du * static_cast<float> (source.x + source.width - 1),
                     uv0.y + dv * static_cast<float> (source.y + source.height - 1) }, tint);
}

AriaSkin::AriaSkin (AriaGuiDoc document) : AriaSkin (std::move (document), {}) {}

AriaSkin::AriaSkin (AriaGuiDoc document, std::shared_ptr<const sfz::ArtworkPixels> background)
    : doc (std::move (document)), controls (doc.widgets.size())
{
    if (background != nullptr)
    {
        imageBytes = background->rgba.size();
        images.emplace (doc.sourceFile.filename().u8string(), Image { std::move (background), {} });
    }

    for (std::size_t i = 0; i < controls.size(); ++i)
    {
        auto& widget = doc.widgets[i];
        auto& control = controls[i];
        control.image = loadImage (widget.image);
        control.background = loadImage (widget.imageBg);
        control.handle = loadImage (widget.imageHandle);

        if (widget.kind == AriaWidgetKind::StaticImage && control.image != nullptr)
        {
            const auto& pixels = *control.image->pixels;
            if (widget.bounds.width == 0) widget.bounds.width = pixels.width;
            if (widget.bounds.height == 0) widget.bounds.height = pixels.height;
        }
        if (widget.kind != AriaWidgetKind::Knob)
            continue;

        if (control.image != nullptr)
        {
            const auto& pixels = *control.image->pixels;
            widget.frames = std::max (1, widget.frames);
            const float frames = static_cast<float> (widget.frames);
            const float w = static_cast<float> (pixels.width), h = static_cast<float> (pixels.height);
            control.verticalStrip = std::abs (h / frames - w) <= std::abs (w / frames - h);
            control.frame.width = control.verticalStrip ? pixels.width : pixels.width / widget.frames;
            control.frame.height = control.verticalStrip ? pixels.height / widget.frames : pixels.height;
        }
        if (widget.bounds.width <= 0 || widget.bounds.height <= 0)
        {
            const auto width = widget.bounds.width > 0 ? widget.bounds.width : control.frame.width;
            const auto height = widget.bounds.height > 0 ? widget.bounds.height : control.frame.height;
            widget.bounds.width = std::max (20, width);
            widget.bounds.height = std::max (20, height);
        }
    }
}

const AriaSkin::Image* AriaSkin::loadImage (const std::string& name)
{
    if (name.empty())
        return nullptr;
    auto [it, inserted] = images.try_emplace (name);
    auto& entry = it->second;
    if (inserted && imageBytes < kSkinPixelBytes)
    {
        const auto file = AriaBank::resolveResource (doc.resourceDir, name);
        auto pixels = imgui::decodeSkinImage (file, kSkinPixelBytes - imageBytes);
        if (pixels != nullptr)
        {
            imageBytes += pixels->rgba.size();
            entry.pixels = std::move (pixels);
        }
    }
    return entry.pixels != nullptr ? &entry : nullptr;
}

std::unique_ptr<AriaSkin> AriaSkin::autoSkin (const std::filesystem::path& image,
                                            const std::vector<std::pair<int, std::string>>& labels)
{
    auto pixels = imgui::decodeSkinImage (image, kSkinPixelBytes);
    if (pixels == nullptr)
        return std::make_unique<AriaSkin> (AriaGuiDoc::buildAutoSkin (image, labels, 0, 0));
    auto document = AriaGuiDoc::buildAutoSkin (image, labels, pixels->width, pixels->height);
    return std::unique_ptr<AriaSkin> (new AriaSkin (std::move (document), std::move (pixels)));
}

ImVec2 AriaSkin::preferredSize() const noexcept
{
    return { static_cast<float> (doc.width), static_cast<float> (doc.height) };
}

void AriaSkin::reserveAtlasImages (ImFontAtlas& atlas)
{
    const int maxExtent = imgui::AtlasImage::maxTextureSize();
    const int imageExtent = maxExtent - atlas.TexGlyphPadding - 1;
    int widest = 0;
    for (auto& entry : images)
    {
        auto& image = entry.second;
        if (image.pixels == nullptr) continue;
        const auto& pixels = *image.pixels;
        if (pixels.width > imageExtent || pixels.height > imageExtent)
        {
            image.atlas.reserve (atlas, nullptr, 0, 0);
            continue;
        }
        widest = std::max (widest, pixels.width);
        image.atlas.reserve (atlas, pixels.rgba.data(), pixels.width, pixels.height);
    }
    if (widest > 0)
    {
        // The atlas's area heuristic can pick a width narrower than a
        // landscape background or horizontal filmstrip.
        atlas.TexDesiredWidth = std::min (maxExtent, std::max ({ atlas.TexDesiredWidth, 1024,
                                                                 widest + atlas.TexGlyphPadding }));
        atlas.Flags |= ImFontAtlasFlags_NoPowerOfTwoHeight;
    }
}

void AriaSkin::rasteriseAtlasImages (ImFontAtlas& atlas)
{
    for (auto& entry : images)
        if (entry.second.pixels != nullptr)
            entry.second.atlas.rasterise (atlas);
}

void AriaSkin::drawKnob (dw::Context& ctx, const AriaWidget& widget, Control& control,
                        const Hdcc& hdcc)
{
    const float original = effectiveValue (hdcc, widget.paramCC, control.value < 0.0f ? 0.5f : control.value);
    float value = original;
    const bool hovered = dw::hitArea (ctx, "##knob", control.min, control.max);
    const auto& io = ImGui::GetIO();
    if (ImGui::IsItemActive() && ! ImGui::IsItemActivated() && ImGui::IsMouseDown (ImGuiMouseButton_Left))
        value += (io.MouseDelta.x - io.MouseDelta.y) / ctx.s (250.0f);
    if (hovered)
        value += io.MouseWheel * 0.02f;
    value = std::clamp (value, 0.0f, 1.0f);
    if (std::abs (value - original) > std::numeric_limits<float>::epsilon())
        publishValue (hdcc, widget.paramCC, control.value, value);

    const auto mid = centre (control.min, control.max);
    auto frame = control.frame;
    if (control.image != nullptr && ! frame.isEmpty() && control.image->atlas.ready())
    {
        const auto index = static_cast<int> (std::lround (value * static_cast<float> (widget.frames - 1)));
        if (control.verticalStrip) frame.y = index * frame.height;
        else                        frame.x = index * frame.width;
        const float frameWidth = static_cast<float> (frame.width), frameHeight = static_cast<float> (frame.height);
        const float scale = std::min ((control.max.x - control.min.x) / frameWidth,
                                      (control.max.y - control.min.y) / frameHeight);
        const float w = frameWidth * scale * 0.5f, h = frameHeight * scale * 0.5f;
        control.image->draw (*ctx.dl, { mid.x - w, mid.y - h }, { mid.x + w, mid.y + h }, frame);
    }
    else
    {
        const float radius = std::min (control.max.x - control.min.x, control.max.y - control.min.y) * 0.45f;
        dw::drawKnobDome (ctx, mid, radius, value, ctx.theme->knobFill);
    }
}

void AriaSkin::drawSlider (dw::Context& ctx, const AriaWidget& widget, Control& control,
                          const Hdcc& hdcc)
{
    const bool vertical = widget.orient == AriaOrientation::Vertical;
    const auto min = control.min, max = control.max;
    const auto mid = centre (min, max);
    const float begin = vertical ? min.y : min.x;
    const float end = vertical ? max.y : max.x;
    const float inset = std::min (ctx.s (6.0f), (end - begin) * 0.25f);
    const float extent = end - begin - inset * 2.0f;
    const bool hovered = dw::hitArea (ctx, "##slider", min, max);
    const auto& io = ImGui::GetIO();
    const float original = effectiveValue (hdcc, widget.paramCC, control.value < 0.0f ? 0.5f : control.value);
    float value = original;
    if (ImGui::IsItemActive() && ImGui::IsMouseDown (ImGuiMouseButton_Left))
    {
        const float pos = vertical ? io.MousePos.y : io.MousePos.x;
        const float norm = (pos - begin - inset) / extent;
        value = vertical ? 1.0f - norm : norm;
    }
    if (hovered)
        value += io.MouseWheel * 0.02f;
    value = std::clamp (value, 0.0f, 1.0f);
    if (std::abs (value - original) > std::numeric_limits<float>::epsilon())
        publishValue (hdcc, widget.paramCC, control.value, value);

    const float position = begin + inset + extent * (vertical ? 1.0f - value : value);
    const auto imageAt = [&ctx] (const Image* image, ImVec2 at)
    {
        if (image == nullptr || ! image->atlas.ready()) return false;
        const auto& pixels = *image->pixels;
        const float w = ctx.s (static_cast<float> (pixels.width)) * 0.5f;
        const float h = ctx.s (static_cast<float> (pixels.height)) * 0.5f;
        image->draw (*ctx.dl, { at.x - w, at.y - h }, { at.x + w, at.y + h },
                     { 0, 0, pixels.width, pixels.height });
        return true;
    };

    ctx.dl->PushClipRect (min, max, true);
    const ImVec2 handle = vertical ? ImVec2 (mid.x, position) : ImVec2 (position, mid.y);
    if (! imageAt (control.background, mid))
    {
        const ImVec2 a = vertical ? ImVec2 (mid.x, begin + inset) : ImVec2 (begin + inset, mid.y);
        const ImVec2 b = vertical ? ImVec2 (mid.x, end - inset) : ImVec2 (end - inset, mid.y);
        ctx.dl->AddLine (a, b, IM_COL32 (8, 8, 12, 255), ctx.s (3.0f));
    }
    if (! imageAt (control.handle, handle))
        ctx.dl->AddCircleFilled (handle, ctx.s (4.0f), ctx.theme->knobFill);
    ctx.dl->PopClipRect();
}

void AriaSkin::drawMenu (dw::Context& ctx, const AriaWidget& widget, Control& control,
                        const Hdcc& hdcc)
{
    std::size_t selected = 0;
    const float current = effectiveValue (hdcc, widget.paramCC, control.value);
    if (current >= 0.0f)
    {
        float best = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i < widget.options.size(); ++i)
        {
            const float distance = std::abs (widget.options[i].value - current);
            if (distance < best)
            {
                best = distance;
                selected = i;
            }
        }
    }

    ImGui::SetCursorScreenPos (control.min);
    ImGui::SetNextItemWidth (control.max.x - control.min.x);
    const float pad = std::max (0.0f, (control.max.y - control.min.y - ImGui::GetFontSize()) * 0.5f);
    ImGui::PushStyleVar (ImGuiStyleVar_FramePadding, ImVec2 (ctx.s (4.0f), pad));
    ImGui::PushStyleVar (ImGuiStyleVar_FrameRounding, ctx.s (2.0f));
    ImGui::PushStyleVar (ImGuiStyleVar_FrameBorderSize, ctx.s (1.0f));
    const bool dark = ! imgui::isLightTheme (*ctx.theme);
    if (dark)
    {
        ImGui::PushStyleColor (ImGuiCol_FrameBg, rgba (0xcc101014));
        ImGui::PushStyleColor (ImGuiCol_Border, rgba (0x80ffffff));
    }
    const char* preview = widget.options.empty() ? "" : widget.options[selected].text.c_str();
    const bool expanded = imgui::beginTextCombo ("##option-list");
    if (dark) ImGui::PopStyleColor (2);
    ImGui::PopStyleVar (3);
    if (! expanded)
    {
        imgui::comboPreviewText (preview);
        return;
    }

    popupOpen = true;
    for (std::size_t i = 0; i < widget.options.size(); ++i)
    {
        ImGui::PushID (static_cast<int> (i));
        if (imgui::textSelectable ("##option", widget.options[i].text, i == selected))
            publishValue (hdcc, widget.paramCC, control.value, widget.options[i].value);
        if (i == selected) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    ImGui::EndCombo();
    imgui::comboPreviewText (preview);
}

void AriaSkin::draw (dw::Context& ctx, ImVec2 origin, const Hdcc& hdcc, float fitScale)
{
    auto skin = ctx;
    skin.scale *= fitScale;
    popupOpen = false;
    const auto size = preferredSize();
    const ImVec2 end (origin.x + skin.s (size.x), origin.y + skin.s (size.y));
    auto& draw = *skin.dl;
    draw.AddRectFilled (origin, end, rgba (0xff1a1a20));
    ImGui::PushClipRect (origin, end, true);
    const auto cursor = ImGui::GetCursorScreenPos();

    for (std::size_t i = 0; i < controls.size(); ++i)
    {
        const auto& bounds = doc.widgets[i].bounds;
        auto& control = controls[i];
        control.min = { origin.x + skin.s (static_cast<float> (bounds.x)),
                        origin.y + skin.s (static_cast<float> (bounds.y)) };
        control.max = { control.min.x + skin.s (static_cast<float> (bounds.width)),
                        control.min.y + skin.s (static_cast<float> (bounds.height)) };
    }

    for (std::size_t i = controls.size(); i > 0; --i)
    {
        const auto& widget = doc.widgets[i - 1];
        const auto& control = controls[i - 1];
        if (widget.kind == AriaWidgetKind::StaticImage && ! widget.bounds.isEmpty() && control.image != nullptr)
        {
            const auto& pixels = *control.image->pixels;
            control.image->draw (draw, control.min, control.max, { 0, 0, pixels.width, pixels.height });
        }
    }

    for (std::size_t i = 0; i < controls.size(); ++i)
    {
        const auto& widget = doc.widgets[i];
        auto& control = controls[i];
        if (widget.bounds.isEmpty() || control.min.x >= control.max.x || control.min.y >= control.max.y)
            continue;

        ImGui::PushID (static_cast<int> (i));
        switch (widget.kind)
        {
            case AriaWidgetKind::StaticImage:
                break;
            case AriaWidgetKind::StaticText:
                caption (skin, control.min, control.max, widget.text, rgba (widget.textColour),
                         skin.s (std::max (10.0f, static_cast<float> (widget.bounds.height) - 4.0f)));
                break;
            case AriaWidgetKind::Slider:
                drawSlider (skin, widget, control, hdcc);
                break;
            case AriaWidgetKind::Knob:
                drawKnob (skin, widget, control, hdcc);
                break;
            case AriaWidgetKind::CommandButton:
            {
                const bool hovered = dw::hitArea (skin, "##command", control.min, control.max);
                if (hovered && ImGui::IsItemDeactivated() && ImGui::IsMouseReleased (ImGuiMouseButton_Left)
                    && widget.command == "launch_url")
                    dusk::desktop::openHttpsUrl (widget.data0);
                if (control.image != nullptr)
                {
                    const auto& pixels = *control.image->pixels;
                    const auto tint = hovered ? IM_COL32 (255, 255, 255, 217) : IM_COL32_WHITE;
                    control.image->draw (draw, control.min, control.max,
                                         { 0, 0, pixels.width, pixels.height }, tint);
                }
                break;
            }
            case AriaWidgetKind::OptionMenu:
                drawMenu (skin, widget, control, hdcc);
                break;
            case AriaWidgetKind::Unknown:
                draw.AddRect (control.min, control.max, IM_COL32 (255, 164, 20, 102));
                caption (skin, control.min, control.max, widget.tagName,
                         IM_COL32 (255, 164, 20, 255), skin.s (10.0f), false);
                break;
        }
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos (cursor);
    ImGui::PopClipRect();
    ctx.widgets = skin.widgets;
}

bool AriaSkin::controlRectForScenario (std::string_view name, ImVec2& min, ImVec2& max) const
{
    if (! dusk::text::startsWith (name, "cc:"))
        return false;
    const auto end = name.data() + name.size();
    int cc = -1;
    const auto parsed = std::from_chars (name.data() + 3, end, cc);
    if (parsed.ec != std::errc{} || parsed.ptr != end || cc < 0)
        return false;
    for (std::size_t i = 0; i < controls.size(); ++i)
    {
        const auto& control = controls[i];
        if (doc.widgets[i].paramCC == cc && control.max.x > control.min.x && control.max.y > control.min.y)
        {
            min = control.min;
            max = control.max;
            return true;
        }
    }
    return false;
}
} // namespace duskstudio
