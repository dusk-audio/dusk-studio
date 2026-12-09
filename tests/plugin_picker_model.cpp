#include <catch2/catch_test_macros.hpp>

#include "engine/builtin/BuiltinScanRows.h"
#include "ui/PluginPickerModel.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace pp = duskstudio::pluginpicker;
using duskstudio::PluginBackend;
using duskstudio::PluginDescriptor;

namespace
{
PluginDescriptor row (std::string name, std::string maker, std::string category, std::string format,
                      PluginBackend backend = PluginBackend::JuceLegacy, bool instrument = false)
{
    PluginDescriptor d;
    d.name = std::move (name);
    d.manufacturer = std::move (maker);
    d.category = std::move (category);
    d.formatName = std::move (format);
    d.backend = backend;
    d.isInstrument = instrument;
    d.location = "/plugins/" + d.name;
    return d;
}

std::vector<std::string> texts (const pp::Model& model, bool headers)
{
    std::vector<std::string> out;
    for (const auto& entry : model.shown())
        if (entry.header == headers)
            out.push_back (entry.text);
    return out;
}

std::vector<PluginDescriptor> mixedRows()
{
    auto rows = std::vector<PluginDescriptor> {
        row ("zeta comp", "Zed Audio", "Fx|Dynamics", "VST3"),
        row ("Alpha Verb", "acme", "Fx|Reverb", "LV2", PluginBackend::Native),
        row ("Beta Delay", "Acme", "Fx|Delay", "CLAP", PluginBackend::Native),
        row ("Mystery", "", "", "VST3", PluginBackend::Native),
    };
    auto builtins = duskstudio::builtin::descriptorRows (false);
    rows.insert (rows.end(), builtins.begin(), builtins.end());
    return rows;
}
} // namespace

TEST_CASE ("Picker rows: a native host's list replaces the standard host's rows of its format")
{
    pp::RowSources sources;
    sources.hosted = { row ("Hosted VST3", "M", "", "VST3"), row ("Hosted LV2", "M", "", "LV2"),
                       row ("Hosted AU", "M", "", "AudioUnit") };

    SECTION ("with no native host the standard host's rows all stay")
    {
        const auto rows = pp::mergeRows (sources);
        REQUIRE (rows.size() == 3);
    }

    SECTION ("each native list takes the place of its own format and adds the rest")
    {
        sources.clap = std::vector<PluginDescriptor> { row ("Clap One", "M", "", "CLAP", PluginBackend::Native) };
        sources.lv2 = std::vector<PluginDescriptor> { row ("Native LV2", "M", "", "LV2", PluginBackend::Native) };
        sources.vst3 = std::vector<PluginDescriptor> {};
        sources.builtin = duskstudio::builtin::descriptorRows (false);
        const auto rows = pp::mergeRows (sources);
        const auto has = [&rows] (const std::string& name)
        {
            return std::any_of (rows.begin(), rows.end(), [&name] (const PluginDescriptor& d) { return d.name == name; });
        };
        REQUIRE_FALSE (has ("Hosted LV2"));
        REQUIRE_FALSE (has ("Hosted VST3"));
        REQUIRE (has ("Hosted AU"));
        REQUIRE (has ("Native LV2"));
        REQUIRE (has ("Clap One"));
        REQUIRE (rows.size() == 3 + sources.builtin->size());
    }
}

TEST_CASE ("Picker rows read as name and format, native LV2 and VST3 and the built-ins named apart")
{
    REQUIRE (pp::rowLabel (row ("Picker Alpha", "M", "", "CLAP", PluginBackend::Native)) == "Picker Alpha  (CLAP)");
    REQUIRE (pp::formatTag (row ("A", "M", "", "LV2", PluginBackend::Native)) == "LV2-Native");
    REQUIRE (pp::formatTag (row ("A", "M", "", "VST3", PluginBackend::Native)) == "VST3-Native");
    REQUIRE (pp::formatTag (row ("A", "M", "", "LV2")) == "LV2");
    REQUIRE (pp::formatTag (row ("A", "M", "", "AudioUnit", PluginBackend::Native)) == "AudioUnit");
    REQUIRE (pp::formatTag (duskstudio::builtin::descriptorRows (false).front()) == "Built-In");
    REQUIRE (pp::rowLabel (row ("Bare", "M", "", "")) == "Bare");
}

TEST_CASE ("Picker groups by maker or by type with the built-in section pinned on top")
{
    pp::Model model (mixedRows(), pp::PluginKind::Effects, false, false);
    REQUIRE (model.grouping() == pp::Grouping::maker);
    REQUIRE (model.groupingText() == "Group: Maker");
    // Makers sort without regard to case, a maker's two spellings staying two headings;
    // a row with no maker sorts under (unknown).
    REQUIRE (texts (model, true) == std::vector<std::string> { "BUILT-IN", "(UNKNOWN)", "ACME", "ACME", "ZED AUDIO" });
    const auto rows = texts (model, false);
    const auto builtins = duskstudio::builtin::descriptorRows (false);
    REQUIRE (rows.size() == 4 + builtins.size());
    REQUIRE (rows[builtins.size()] == "Mystery  (VST3-Native)");
    REQUIRE (rows.back() == "zeta comp  (VST3)");

    model.toggleGrouping();
    REQUIRE (model.groupingText() == "Group: Type");
    // A category's last token, or Effect for none.
    REQUIRE (texts (model, true) == std::vector<std::string> { "BUILT-IN", "DELAY", "DYNAMICS", "EFFECT", "REVERB" });

    model.toggleGrouping();
    REQUIRE (texts (model, true).front() == "BUILT-IN");
}

TEST_CASE ("Picker filter is case-insensitive and drops headings left with no row")
{
    pp::Model model (mixedRows(), pp::PluginKind::Effects, false, false);
    model.setFilter ("bEtA");
    REQUIRE (texts (model, true) == std::vector<std::string> { "ACME" });
    REQUIRE (texts (model, false) == std::vector<std::string> { "Beta Delay  (CLAP)" });

    // The label is what is matched, so a format reaches its rows.
    model.setFilter ("lv2-native");
    REQUIRE (texts (model, false) == std::vector<std::string> { "Alpha Verb  (LV2-Native)" });

    model.setFilter ("no such plug-in");
    REQUIRE (model.shown().empty());

    model.setFilter ("");
    REQUIRE (texts (model, true).size() == 5);

    // Accented Latin letters fold too, in the filter and in the headings.
    pp::Model accented ({ row ("\xC3\x9C" "ber Delay", "\xC3\xA9" "lan", "", "CLAP", PluginBackend::Native) },
                        pp::PluginKind::Effects, false, false);
    REQUIRE (texts (accented, true) == std::vector<std::string> { "\xC3\x89" "LAN" });
    accented.setFilter ("\xC3\xBC" "ber");
    REQUIRE (texts (accented, false) == std::vector<std::string> { "\xC3\x9C" "ber Delay  (CLAP)" });
}

TEST_CASE ("Picker routes a pick by its format, and refuses a standard-host row of the wrong kind")
{
    using pp::Route;
    const auto effects = pp::PluginKind::Effects;
    REQUIRE (pp::routeFor (duskstudio::builtin::descriptorRows (false).front(), effects) == Route::builtin);
    REQUIRE (pp::routeFor (row ("A", "M", "", "AudioUnit", PluginBackend::Native), effects) == Route::audioUnit);
    REQUIRE (pp::routeFor (row ("A", "M", "", "CLAP", PluginBackend::Native), effects) == Route::clap);
    REQUIRE (pp::routeFor (row ("A", "M", "", "LV2", PluginBackend::Native), effects) == Route::lv2);
    REQUIRE (pp::routeFor (row ("A", "M", "", "VST3", PluginBackend::Native), effects) == Route::vst3);
    REQUIRE (pp::routeFor (row ("A", "M", "", "Other", PluginBackend::Native), effects) == Route::none);
    REQUIRE (pp::routeFor (row ("A", "M", "", "VST3"), effects) == Route::hosted);
    REQUIRE (pp::routeFor (row ("A", "M", "", "VST3", PluginBackend::JuceLegacy, true), effects) == Route::wrongKind);
    REQUIRE (pp::routeFor (row ("A", "M", "", "VST3", PluginBackend::JuceLegacy, true), pp::PluginKind::Instruments)
             == Route::hosted);
    REQUIRE (pp::routeFor (row ("A", "M", "", "VST3"), pp::PluginKind::Instruments) == Route::wrongKind);
}

TEST_CASE ("Picker lays its actions out along the bottom, the optional ones only when offered")
{
    const auto names = [] (const pp::Layout& laid)
    {
        std::vector<std::string> out;
        for (const auto& button : laid.actions)
            out.push_back (pp::actionName (button.action));
        return out;
    };
    REQUIRE (names (pp::layout (false, false)) == std::vector<std::string> { "browse", "scan", "close" });
    REQUIRE (names (pp::layout (true, false))
             == std::vector<std::string> { "hardware-insert", "browse", "scan", "close" });
    REQUIRE (names (pp::layout (false, true))
             == std::vector<std::string> { "load-soundfont", "browse", "scan", "close" });
    for (const bool hardware : { false, true })
        for (const bool soundfont : { false, true })
        {
            const auto laid = pp::layout (hardware, soundfont);
            REQUIRE (laid.width == 560);
            REQUIRE (laid.height == 540);
            for (std::size_t i = 0; i < laid.actions.size(); ++i)
            {
                const auto& r = laid.actions[i].area;
                REQUIRE (r.x >= 10);
                REQUIRE (r.x + r.width <= laid.width - 10);
                if (i > 0)
                    REQUIRE (r.x >= laid.actions[i - 1].area.x + laid.actions[i - 1].area.width);
            }
        }
    const auto shorter = pp::layout (true, false, pp::kPanelWidth, 300);
    REQUIRE (shorter.list.height == pp::layout (true, false).list.height - (pp::kPanelHeight - 300));
    for (const auto& button : shorter.actions)
        REQUIRE (button.area.y + button.area.height <= 300 - 10);
    REQUIRE (pp::actionLabel (pp::Action::browse) == "Browse file...");
    REQUIRE (pp::actionLabel (pp::Action::close) == "Close");
}

TEST_CASE ("Picker list scrolls within its content and names only the rows it shows whole")
{
    std::vector<PluginDescriptor> rows;
    for (int i = 0; i < 60; ++i)
        rows.push_back (row ("Row " + std::to_string (100 + i), "Maker", "", "CLAP", PluginBackend::Native));
    pp::Model model (rows, pp::PluginKind::Effects, false, false);
    const int listHeight = model.laidOut().list.height;
    REQUIRE (model.maxScroll() == 2 * pp::kListInset + 61 * pp::kRowHeight - listHeight);

    model.scrollBy (-50);
    REQUIRE (model.scroll() == 0);
    REQUIRE (model.controlArea ("row:Row 100  (CLAP)").has_value());
    REQUIRE_FALSE (model.controlArea ("row:Row 159  (CLAP)").has_value());

    model.scrollBy (1 << 20);
    REQUIRE (model.scroll() == model.maxScroll());
    REQUIRE (model.controlArea ("row:Row 159  (CLAP)").has_value());
    for (const auto& placed : model.whole())
    {
        REQUIRE (placed.y >= 0);
        REQUIRE (placed.y + placed.height <= listHeight);
    }

    // A filter that leaves less to scroll pulls the list back within it.
    model.setFilter ("Row 15");
    REQUIRE (model.scroll() == 0);
    REQUIRE (model.entryAt (pp::kListInset + 1) == std::optional<std::size_t> (0));
    REQUIRE (model.shown()[*model.entryAt (pp::kListInset + pp::kHeaderHeight + 1)].text == "Row 150  (CLAP)");
}
