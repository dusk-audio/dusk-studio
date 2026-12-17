    using StudioCurve = duskstudio::builtin::ChannelEqEditorView::ResponseCurve;
    static constexpr std::array<int, 6> kStudioDigitalBands {{ 0, 1, 2, 4, 6, 7 }};

    static int studioBandNumber(int band)
    {
        const auto found = std::find(kStudioDigitalBands.begin(), kStudioDigitalBands.end(), band);
        return static_cast<int>(found - kStudioDigitalBands.begin()) + 1;
    }

    static bool studioHiddenParameter(uint32_t index)
    {
        for (const int band : { 3, 5 })
        {
            if ((index >= static_cast<uint32_t>(mqidx::enabled(band)) && index <= static_cast<uint32_t>(mqidx::pan(band)))
                || (index >= static_cast<uint32_t>(mqidx::dynEnabled(band))
                    && index <= static_cast<uint32_t>(mqidx::dynRatio(band))))
                return true;
        }
        return false;
    }

    float studioGainPolarity(int band) const
    {
        return values[mqidx::invert(band)] > 0.5f ? -1.f : 1.f;
    }

    duskstudio::builtin::ChannelEqEditorView* studioView() const
    {
        return static_cast<duskstudio::builtin::ChannelEqEditorView*>(getPluginInstancePointer());
    }

    void* studioPluginPointer() const
    {
        const auto* view = studioView();
        return view ? view->digitalInstance : nullptr;
    }

    const duskaudio::SpectrumRing* studioOutputSpectrum() const
    {
        const auto* view = studioView();
        if (view == nullptr) return nullptr;
        if (choiceIdx(kParamEqType) == kBritishModeIndex)
            return view->britSpectrum ? view->britSpectrum() : nullptr;
        return multiQGetOutputSpectrum(view->digitalInstance);
    }

    int studioOversampling() const
    {
        const auto* view = studioView();
        return view && view->oversamplingFactor ? std::max(1, view->oversamplingFactor()) : 1;
    }

    double studioSampleRate() const
    {
        const auto* view = studioView();
        if (view && view->effectiveSampleRate)
        {
            const double rate = view->effectiveSampleRate();
            if (std::isfinite(rate) && rate > 0.0) return rate;
        }
        const double rate = getSampleRate();
        return (rate > 0.0 ? rate : 48000.0) * studioOversampling();
    }

    void onImGuiDisplay() override
    {
        using View = duskstudio::builtin::ChannelEqEditorView;
        auto* view = studioView();
        if (!uiPresetsSynced_)
        {
            uiPresetsSynced_ = true;
            if (view && view->uiPresets)
            {
                int digital = -1, brit = -1, tube = -1;
                const auto presets = view->uiPresets();
                if (std::sscanf(presets.c_str(), "%d,%d,%d", &digital, &brit, &tube) == 3)
                {
                    digPreset_ = digital >= 0 && digital < mqprog::kNumDigitalPrograms ? digital : -1;
                    currentPreset = brit >= 0 && brit < mqprog::kNumBritishPrograms ? brit : -1;
                }
            }
        }

        const bool british = choiceIdx(kParamEqType) == kBritishModeIndex;
        const bool showBritGraph = british && view && view->britGraphVisible && view->britGraphVisible();
        const float h = static_cast<float>(View::designHeight(showBritGraph, !british));
        const float winW = static_cast<float>(getWidth()), winH = static_cast<float>(getHeight());
        const float s = std::min(winW / kDesignW, winH / h);
        const ImVec2 origin((winW - kDesignW * s) * 0.5f, (winH - h * s) * 0.5f - View::kTopTrim * s);
        panel.begin(s, origin, labelFont, this);
        if (showBritGraph && view->response)
            studioResponse_ = view->response();
        ctlDstTop_ = showBritGraph ? 220.f : 96.f;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(winW, winH));
        ImGui::Begin("MultiQ2", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground |
                     (showHelpOverlay_ ? ImGuiWindowFlags_NoNavInputs : 0));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(winW, winH), IM_COL32(30, 30, 33, 255));
        if (showHelpOverlay_)
        {
            ImGui::SetCursorScreenPos(ImVec2(0, 0));
            ImGui::InvisibleButton("studiohelpblock", ImVec2(winW, winH));
            if (ImGui::IsItemClicked()) showHelpOverlay_ = false;
        }

        const float headerBottom = british ? 80.f : 88.f;
        dl->AddRectFilled(panel.P(0, View::kTopTrim), panel.P(kDesignW, headerBottom), IM_COL32(25, 25, 27, 255));
        dl->AddLine(panel.P(0, headerBottom), panel.P(kDesignW, headerBottom), IM_COL32(60, 60, 63, 255), s);
        if (british)
        {
            studioBritishHeader(dl, showBritGraph);
            if (showBritGraph) drawGraph(dl);
            drawColumns(dl);
        }
        else
        {
            studioDigitalHeader(dl);
            drawDigital(dl);
        }

        if (!british || showHelpOverlay_)
        {
            const auto& io = ImGui::GetIO();
            if (!io.KeyCtrl || !ImGui::IsKeyPressed(ImGuiKey_0, false))
                handleKeyboardShortcuts();
        }
        else if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_B, false))
            toggleParam(kBypass);
        if (showHelpOverlay_) drawHelpOverlay(dl, winW, winH);

        ImGui::End();
        ImGui::PopStyleVar(2);
        textInputFocus.update(*this);
    }

    // One button per EQ type, the one in use lit, as the compressor editor shows its modes.
    void studioModeButtons(ImDrawList* dl, bool british, float x, float top, float bottom, float w, ImU32 idle)
    {
        static constexpr float gap = 4.f;
        const float split = x + (w - gap) * 0.5f;
        headerButton(dl, "mode_clean", x, top, split, bottom, "CLEAN", british ? idle : kGreenBtn,
                     panel.palette().white, [&]{
                         if (british) setParamNotify(kParamEqType, static_cast<float>(kDigitalModeIndex));
                     });
        headerButton(dl, "mode_brit", split + gap, top, x + w, bottom, "BRIT", british ? kGreenBtn : idle,
                     panel.palette().white, [&]{
                         if (!british) setParamNotify(kParamEqType, static_cast<float>(kBritishModeIndex));
                     });
    }

    void studioTrackName(ImDrawList* dl, float left, float right, float y)
    {
        const auto* view = studioView();
        if (!view || !view->trackName) return;
        const auto name = view->trackName();
        static constexpr float size = 13.f;
        const float px = size * sc();
        const auto width = panel.pickFont(px)->CalcTextSizeA(px, FLT_MAX, 0.f, name.c_str()).x;
        const bool fits = width <= (right - left) * sc();
        dl->PushClipRect(panel.P(left, y), panel.P(right, y + 18.f), true);
        panel.text(dl, fits ? (left + right) * 0.5f : left, y, size, panel.palette().white, name.c_str(), fits ? 0 : -1, true);
        dl->PopClipRect();
    }

    void studioDigitalHeader(ImDrawList* dl)
    {
        static constexpr float top = 56.f, bottom = 82.f;
        static constexpr ImU32 neutral = IM_COL32(37, 37, 40, 255);
        const float s = sc();
        ImGui::PushFont(panel.pickFont(13.f * s));
        headerButton(dl, "compare", 15, top, 43, bottom, abIsA_ ? "A" : "B",
                     abIsA_ ? kGreenBtn : neutral, panel.palette().white, [&]{ toggleAB(); });
        ImGui::SetItemTooltip("Switch A/B comparison bank");
        studioModeButtons(dl, false, 48.f, top, bottom, 85.f, neutral);

        const char* preset = digPreset_ < 0 ? "Init" : mqprog::kDigitalPrograms[digPreset_].name;
        ImGui::SetCursorScreenPos(panel.P(138, top));
        ImGui::SetNextItemWidth(151.f * s);
        pushComboStyle(s);
        if (ImGui::BeginCombo("##strip_eq_preset", preset))
        {
            if (ImGui::Selectable("Init", digPreset_ < 0)) applyDigitalPreset(-1);
            for (int i = 0; i < mqprog::kNumDigitalPrograms; ++i)
                if (ImGui::Selectable(mqprog::kDigitalPrograms[i].name, i == digPreset_))
                    applyDigitalPreset(i);
            ImGui::EndCombo();
        }
        popComboStyle();
        studioTrackName(dl, 300.f, 462.f, 62.f);

        const bool autoGain = values[kAutoGain] > 0.5f;
        headerButton(dl, "auto_gain", 475, top, 547, bottom, "Auto Gain",
                     autoGain ? kGreenBtn : neutral, panel.palette().white, [&]{ toggleParam(kAutoGain); });
        headerCombo(dl, "##pmode", 550, top, 632, bottom, kParamProcessingMode, mqp::kProcMode, 5);

        static constexpr const char* ranges[] = { "+/-12 dB", "+/-24 dB", "+/-30 dB", "+/-60 dB", "Warped" };
        ImGui::SetCursorScreenPos(panel.P(640, top));
        ImGui::SetNextItemWidth(105.f * s);
        pushComboStyle(s);
        if (ImGui::BeginCombo("##digrange", ranges[digRangeIdx]))
        {
            for (int i = 0; i < 5; ++i)
                if (ImGui::Selectable(ranges[i], i == digRangeIdx)) digRangeIdx = i;
            ImGui::EndCombo();
        }
        popComboStyle();

        char oversampling[32];
        std::snprintf(oversampling, sizeof(oversampling), "Oversampling: %dx", studioOversampling());
        dl->AddRectFilled(panel.P(750, top), panel.P(883, bottom), neutral, 4.f * s);
        panel.text(dl, 816.5f, 63.f, 11.f, IM_COL32(181, 184, 190, 255), oversampling, 0, true);

        const bool bypassed = values[kBypass] > 0.5f;
        headerButton(dl, "bypass", 888, top, 950, bottom, bypassed ? "BYPASSED" : "BYPASS",
                     bypassed ? IM_COL32(150, 60, 48, 255) : neutral, panel.palette().white, [&]{ toggleParam(kBypass); });
        ImGui::PopFont();
    }

    void studioBritishHeader(ImDrawList* dl, bool showGraph)
    {
        static constexpr float top = 48.f, bottom = 74.f;
        const float s = sc();
        ImGui::PushFont(panel.pickFont(13.f * s));
        studioModeButtons(dl, true, 48.f, top, bottom, 85.f, kPanel);
        headerButton(dl, "eqtype", 218, top, 346, bottom,
                     values[kEqType] < 0.5f ? "BROWN (E)" : "BLACK (G)", kPanel, panel.palette().white,
                     [&]{ cycleParam(kEqType, 2); });
        studioTrackName(dl, 358.f, 656.f, 54.f);
        const auto* view = studioView();
        headerButton(dl, "hidegraph", 668, top, 804, bottom, showGraph ? "HIDE GRAPH" : "SHOW GRAPH", kPanel, panel.palette().white,
                     [&]{ if (view && view->toggleBritGraph) view->toggleBritGraph(); });
        const bool bypassed = values[kBypass] > 0.5f;
        headerButton(dl, "bypass", 852, top, 944, bottom, bypassed ? "BYPASSED" : "BYPASS",
                     bypassed ? IM_COL32(150, 60, 48, 255) : kPanel, panel.palette().white, [&]{ toggleParam(kBypass); });
        ImGui::PopFont();
    }

    struct StudioPlotPositions
    {
        static constexpr int kBaseCount = 300;
        static constexpr int kPointsPerBand = 9;
        std::array<float, kBaseCount + kStudioDigitalBands.size() * kPointsPerBand> positions {};
        int count = 0;
    };

    StudioPlotPositions studioPlotPositions(double rate) const
    {
        StudioPlotPositions samples;
        auto next = samples.positions.begin();
        const auto add = [&next](float position) { *next++ = position; };
        for (int i = 0; i < StudioPlotPositions::kBaseCount; ++i)
            add(static_cast<float>(i) / (StudioPlotPositions::kBaseCount - 1));

        static constexpr std::array<float, StudioPlotPositions::kPointsPerBand> offsets {{
            -8.f, -4.f, -2.f, -1.f, 0.f, 1.f, 2.f, 4.f, 8.f
        }};
        for (const int band : kStudioDigitalBands)
        {
            if (values[mqidx::enabled(band)] < 0.5f) continue;
            const auto center = static_cast<float>(duskaudio::amb::clampFreq(values[mqidx::freq(band)], rate));
            const float width = std::asinh(0.5f / std::max(0.1f, values[mqidx::q(band)]));
            for (const float offset : offsets)
                add(flog(std::clamp(center * std::exp(width * offset), kFMin, kFMax)));
        }
        std::sort(samples.positions.begin(), next);
        samples.count = static_cast<int>(std::unique(samples.positions.begin(), next) - samples.positions.begin());
        return samples;
    }

    template <typename ToY>
    void drawStudioResponse(ImDrawList* dl, float left, float right, float thickness, ToY toY,
                            const StudioCurve& curve, ImU32 color)
    {
        std::array<ImVec2, 240> points;
        for (std::size_t i = 0; i < points.size(); ++i)
        {
            const float x = static_cast<float>(i) / static_cast<float>(points.size() - 1);
            const float index = x * static_cast<float>(curve.size() - 1);
            const auto low = std::min(static_cast<std::size_t>(index), curve.size() - 2);
            const float mix = index - static_cast<float>(low);
            points[i] = panel.P(left + x * (right - left), toY(curve[low] + mix * (curve[low + 1] - curve[low])));
        }
        dl->AddPolyline(points.data(), static_cast<int>(points.size()), color, 0, thickness * sc());
    }

    StudioCurve studioResponse_ {};
