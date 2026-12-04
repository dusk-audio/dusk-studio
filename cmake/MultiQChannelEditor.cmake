function(duskstudio_replace_channel_eq_text old new)
    string(FIND "${source}" "${old}" found)
    if(found LESS 0)
        message(FATAL_ERROR "The Multi-Q 2 editor no longer matches its channel EQ profile: ${old}")
    endif()
    string(REPLACE "${old}" "${new}" source "${source}")
    set(source "${source}" PARENT_SCOPE)
endfunction()

function(duskstudio_channel_eq_section out first next)
    string(FIND "${source}" "${first}" begin)
    if(begin LESS 0)
        message(FATAL_ERROR "The Multi-Q 2 editor no longer matches its channel EQ profile: ${first}")
    endif()
    string(SUBSTRING "${source}" ${begin} -1 tail)
    string(FIND "${tail}" "${next}" end)
    if(end LESS_EQUAL 0)
        message(FATAL_ERROR "The Multi-Q 2 editor no longer matches its channel EQ profile: ${next}")
    endif()
    string(SUBSTRING "${tail}" 0 ${end} section)
    set(${out} "${section}" PARENT_SCOPE)
endfunction()

function(duskstudio_replace_channel_eq_section first next replacement)
    duskstudio_channel_eq_section(section "${first}" "${next}")
    duskstudio_replace_channel_eq_text("${section}" "${replacement}")
    set(source "${source}" PARENT_SCOPE)
endfunction()

function(duskstudio_channel_eq_ui out plugin_dir)
    set(input "${plugin_dir}/MultiQUI.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
    file(READ "${input}" source)
    string(REPLACE "\r\n" "\n" source "${source}")

    # The embedded editor receives a view, whose Digital core supplies the live taps.
    duskstudio_replace_channel_eq_text("#include \"MultiQAccess.hpp\""
            "#include \"MultiQChannelEditor.h\"\n#include \"MultiQChannelUiAccess.h\"\n#include <core/MultiQParams.hpp>")
    duskstudio_replace_channel_eq_text("getPluginInstancePointer()" "studioPluginPointer()")
    duskstudio_replace_channel_eq_text("getSampleRate()" "studioSampleRate()")
    duskstudio_replace_channel_eq_section("    void onImGuiDisplay() override" "    // Control-area vertical remap" [=[    #include "MultiQChannelFace.inc"

]=])

    string(FIND "${source}" "    void drawRackHeader(ImDrawList* dl, int mode, float winW)" rack)
    if(rack GREATER_EQUAL 0)
        duskstudio_replace_channel_eq_text("        setGeometryConstraints(kMinWidth, kMinHeight, false);\n" "")
        duskstudio_replace_channel_eq_section("    void drawRackHeader(ImDrawList* dl, int mode, float winW)"
            "    void drawBritishHeader(ImDrawList* dl)" "")
    else()
        duskstudio_replace_channel_eq_text("        setGeometryConstraints(624, 408, false);\n" "")
    endif()

    duskstudio_replace_channel_eq_text([=[            values[i] = kMqParams[i].def;]=] [=[            values[i] = kMqParams[i].def;
        values[mqidx::enabled(3)] = values[mqidx::enabled(5)] = 0.f;]=])
    duskstudio_replace_channel_eq_text("        if (index >= kParamCount) return;"
            "        if (index >= kParamCount || studioHiddenParameter(index)) return;")
    duskstudio_replace_channel_eq_text([=[    void setParamNotify(uint32_t id, float v)
    {]=] [=[    void setParamNotify(uint32_t id, float v)
    {
        if (studioHiddenParameter(id) || id == kParamHqEnabled) return;]=])
    duskstudio_replace_channel_eq_text([=[    static bool abSkipParam(uint32_t i) { return i == (uint32_t)kParamEqType; }]=] [=[    static bool abSkipParam(uint32_t i)
    {
        return i == kParamEqType || i == kParamHqEnabled || i == kBypass || studioHiddenParameter(i)
            || (i >= kParamBritishHpfFreq && i <= kParamBritishOutputGain);
    }]=])
    duskstudio_replace_channel_eq_text([=[            if (load[i] != values[i])
                setParamNotify(i, load[i]);   // pushes host + updates values[] now
        }]=] [=[            if (load[i] != values[i])
                setParamNotify(i, load[i]);
        }
        // Restoring a control can auto-engage the filter section.
        setParamNotify(kBypass, load[kBypass]);]=])
    duskstudio_replace_channel_eq_text([=[    void applyDigitalPreset(int pi)
    {
        auto setP = [&](uint32_t id, float v) {
            editParameter(id, true); values[id] = v; setParameterValue(id, v); editParameter(id, false); };]=]
            [=[    void applyDigitalPreset(int pi)
    {
        auto setP = [&](uint32_t id, float v) { setParamNotify(id, v); };]=])
    duskstudio_replace_channel_eq_text("        for (int i = 2; i <= 5; ++i)"
            "        for (const int i : { 2, 4 })")
    duskstudio_replace_channel_eq_text([=[        for (int i = 0; i < 8; ++i)
        {
            if (pressed((ImGuiKey)(ImGuiKey_1 + i)) || pressed((ImGuiKey)(ImGuiKey_Keypad1 + i)))
            {
                if (io.KeyShift) toggleEnabled(i);
                else             selectedBand_ = i;]=] [=[        for (int i = 0; i < static_cast<int>(kStudioDigitalBands.size()); ++i)
        {
            if (pressed((ImGuiKey)(ImGuiKey_1 + i)) || pressed((ImGuiKey)(ImGuiKey_Keypad1 + i)))
            {
                const int band = kStudioDigitalBands[static_cast<size_t>(i)];
                if (io.KeyShift) toggleEnabled(band);
                else             selectedBand_ = band;]=])
    duskstudio_replace_channel_eq_text([=[            if (io.KeyShift) selectedBand_ = (selectedBand_ < 0) ? 7 : (selectedBand_ + 7) % 8;
            else             selectedBand_ = (selectedBand_ + 1) % 8;]=]
            [=[            const int count = static_cast<int>(kStudioDigitalBands.size());
            const int current = studioBandNumber(selectedBand_) - 1;
            const int step = io.KeyShift ? count - 1 : 1;
            selectedBand_ = kStudioDigitalBands[static_cast<size_t>((current + step) % count)];]=])
    duskstudio_replace_channel_eq_text("{\"1-8\", \"Select band\"}, {\"Shift+1-8\", \"Toggle band on/off\"}"
                                       "{\"1-6\", \"Select band\"}, {\"Shift+1-6\", \"Toggle band on/off\"}")
    duskstudio_replace_channel_eq_text("{\"Scroll wheel\", \"Adjust Q\"}, {\"Cmd+0\", \"Reset window size\"},"
                                       "{\"Scroll wheel\", \"Adjust Q\"},")
    duskstudio_replace_channel_eq_text([=[        const float cw = (DSTRIP_X1 - DSTRIP_X0) / 8.f;
        const int soloB = digSoloBand();   // >=0 while a band is soloed
        for (int b = 0; b < 8; ++b)
        {
            const float x0 = DSTRIP_X0 + b * cw, x1 = x0 + cw;]=] [=[        const float cw = (DSTRIP_X1 - DSTRIP_X0) / static_cast<float>(kStudioDigitalBands.size());
        const int soloB = digSoloBand();   // >=0 while a band is soloed
        for (size_t i = 0; i < kStudioDigitalBands.size(); ++i)
        {
            const int b = kStudioDigitalBands[i];
            const float x0 = DSTRIP_X0 + static_cast<float>(i) * cw, x1 = x0 + cw;]=])
    duskstudio_replace_channel_eq_section("    // band face colours" "    // Master-knob tick rings" [=[    constexpr ImU32 C_LF_BROWN  = IM_COL32(90, 90, 98, 255);
    constexpr ImU32 C_LMF_BLUE  = IM_COL32(88, 120, 176, 255);
    constexpr ImU32 C_HMF_GREEN = IM_COL32(95, 165, 95, 255);
    constexpr ImU32 C_HF_RED    = IM_COL32(196, 68, 68, 255);

]=])
    duskstudio_replace_channel_eq_section("    // Per-band colours" "    // Digital response plot rect" [=[    constexpr ImU32 kDigitalBandCol[8] = {
        IM_COL32(224, 224, 228, 255), IM_COL32(154, 154, 164, 255),
        C_LMF_BLUE, 0, C_HMF_GREEN, 0, C_HF_RED, IM_COL32(224, 224, 228, 255)
    };
    constexpr const char* kDigitalBandShort[8] = { "HP", "LF", "LM", "", "HM", "", "HF", "LP" };

]=])
    duskstudio_replace_channel_eq_text("std::to_string(b + 1)" "std::to_string(studioBandNumber(b))")
    duskstudio_replace_channel_eq_text("b + 1, digBandTypeName(b)" "studioBandNumber(b), digBandTypeName(b)")
    duskstudio_replace_channel_eq_text("b + 1, kDigitalBandShort[b]" "studioBandNumber(b), kDigitalBandShort[b]")

    duskstudio_replace_channel_eq_text([=[        const float gain = values[mqidx::gain(b)] + gainOffset;
        const float q    = values[mqidx::q(b)];]=] [=[        const float staticGain = studioGainPolarity(b) * values[mqidx::gain(b)];
        const float gain = staticGain + gainOffset;
        const float q = duskaudio::getQCoupledValue(values[mqidx::q(b)], staticGain,
                       static_cast<duskaudio::QCoupleMode>(choiceIdx(kParamQCoupleMode)));]=])
    duskstudio_replace_channel_eq_text("const float gainVal  = showGain ? values[mqidx::gain(b)] : 0.f;"
                                       "const float gainVal  = showGain ? studioGainPolarity(b) * values[mqidx::gain(b)] : 0.f;")
    duskstudio_replace_channel_eq_text("setG(digDragStartGain_ + gainDelta);" "setG(digDragStartGain_ + studioGainPolarity(b) * gainDelta);")
    duskstudio_replace_channel_eq_text("const float gv = values[mqidx::gain(b)];"
                                       "const float gv = studioGainPolarity(b) * values[mqidx::gain(b)];")

    # Share one frequency grid across the donor's static and dynamic traces so
    # high-Q peaks land on their exact centers.
    duskstudio_channel_eq_section(old_plot "        // per-band ghost curves (dim) then composite (bright)"
                                  "        // DYN threshold")
    string(REPLACE "        const int N = 300;" [=[        const auto samples = studioPlotPositions(sr);
        const int N = samples.count;]=] new_plot "${old_plot}")
    string(REPLACE "const float lx = (float)i / (N - 1);"
                   "const float lx = samples.positions[static_cast<size_t>(i)];" new_plot "${new_plot}")
    duskstudio_replace_channel_eq_text("${old_plot}" "${new_plot}")

    duskstudio_channel_eq_section(old_knob "    void detailKnob(" "    // Compact click-to-cycle choice box")
    string(REPLACE "            if (act && !stepModReset_)"
                   "            else if (act && !stepModReset_ && ImGui::GetIO().MouseDelta.y != 0.f)"
                   new_knob "${old_knob}")
    if(old_knob STREQUAL new_knob)
        message(FATAL_ERROR "The Multi-Q 2 editor no longer matches its Digital knob drag profile")
    endif()
    duskstudio_replace_channel_eq_text("${old_knob}" "${new_knob}")

    duskstudio_replace_channel_eq_section("        if (showFft)\n            drawSpectrum(dl, GX0" "        dl->PopClipRect();" [=[        drawStudioResponse(dl, GX0, GX1, 2.f, [&](float db) { return GY0 + dbToNy(db) * (GY1 - GY0); },
                           studioResponse_, IM_COL32(236, 236, 236, 255));

]=])
    duskstudio_replace_channel_eq_text("constexpr float COL[7] = { 40, 186, 331, 477, 622, 768, 920 };" "constexpr float COL[6] = { 40, 216, 392, 568, 744, 920 };")
    duskstudio_replace_channel_eq_text("panel.P(COL[6], cY(662))" "panel.P(COL[5], cY(662))")
    duskstudio_replace_channel_eq_text([=[        const char* names[6] = { "FILTERS", "LF", "LMF", "HMF", "HF", "MASTER" };
        for (int i = 0; i < 6; ++i)]=] [=[        const char* names[5] = { "FILTERS", "LF", "LM", "HM", "HF" };
        for (int i = 0; i < 5; ++i)]=])
    duskstudio_replace_channel_eq_text([=[{ "OUT", "20", "70", "120", "200", "300", "350" }]=] [=[{ "OUT", "16", "70", "120", "200", "300", "350" }]=])
    duskstudio_replace_channel_eq_text([=[{ 20.f, 20.f, 70.f, 120.f, 200.f, 300.f, 350.f }]=] [=[{ 16.f, 16.f, 70.f, 120.f, 200.f, 300.f, 350.f }]=])
    duskstudio_replace_channel_eq_text([=[{ "OUT", "12", "8", "5", "4", "3.5", "3" }]=] [=[{ "OUT", "15.2", "8", "5", "4", "3.5", "3" }]=])
    duskstudio_replace_channel_eq_text([=[{ 12000.f, 12000.f, 8000.f, 5000.f, 4000.f, 3500.f, 3000.f }]=] [=[{ 15201.f, 15201.f, 8000.f, 5000.f, 4000.f, 3500.f, 3000.f }]=])
    duskstudio_replace_channel_eq_text([=[        colMetalKnob(dl, "input", kInputGain, -12.f, 12.f, fcx, cY(568), 26, "INPUT", MK_GAIN_V, MK_GAIN_L, 5, "%.1f", " dB");]=] "")
    duskstudio_replace_channel_eq_section("        // MASTER\n" "    // knob + name label below" "    }\n\n")

    set(directory "${CMAKE_CURRENT_BINARY_DIR}/generated/channel-eq")
    file(MAKE_DIRECTORY "${directory}")
    set(output "${directory}/MultiQUI.cpp")
    file(WRITE "${output}.tmp" "${source}\n" [=[
#include "DafExporterBridge.hpp"

namespace duskstudio::builtin
{
int ChannelEqEditorView::designWidth() noexcept { return static_cast<int> (DAF_NAMESPACE::kDesignW); }

std::unique_ptr<DafEditor> createChannelEqEditor (std::uintptr_t parent, std::uint32_t width,
                                                 std::uint32_t height, double scale, double sampleRate,
                                                 ChannelEqEditorView& view, DafEditorCallbacks callbacks)
{
    return std::make_unique<DAF_NAMESPACE::ExporterEditor> (
        std::move (callbacks), parent, sampleRate, &view, width, height, scale);
}
}
]=])
    file(COPY_FILE "${output}.tmp" "${output}" ONLY_IF_DIFFERENT)
    file(REMOVE "${output}.tmp")
    set(${out} "${output}" PARENT_SCOPE)
endfunction()
