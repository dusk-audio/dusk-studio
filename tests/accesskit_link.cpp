#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
#endif
#include <accesskit.h>

#include <memory>
#include <string>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr accesskit_node_id kWindowId = 1;
constexpr accesskit_node_id kFaderId = 2;

struct StringFree
{
    void operator()(char* s) const { accesskit_string_free(s); }
};
using AkString = std::unique_ptr<char, StringFree>;

struct NodeFree
{
    void operator()(accesskit_node* n) const { accesskit_node_free(n); }
};
using AkNode = std::unique_ptr<accesskit_node, NodeFree>;

struct UpdateFree
{
    void operator()(accesskit_tree_update* u) const { accesskit_tree_update_free(u); }
};
using AkUpdate = std::unique_ptr<accesskit_tree_update, UpdateFree>;

std::string takeString(char* s)
{
    AkString owned(s);
    return owned != nullptr ? std::string(owned.get()) : std::string();
}

AkNode makeFader()
{
    AkNode fader(accesskit_node_new(ACCESSKIT_ROLE_SLIDER));
    accesskit_node_set_label(fader.get(), "Fader 1");
    accesskit_node_set_numeric_value(fader.get(), -4.2);
    accesskit_node_set_min_numeric_value(fader.get(), -96.0);
    accesskit_node_set_max_numeric_value(fader.get(), 12.0);
    accesskit_node_set_value(fader.get(), "-4.2 dB");
    accesskit_node_add_action(fader.get(), ACCESSKIT_ACTION_SET_VALUE);
    accesskit_node_add_action(fader.get(), ACCESSKIT_ACTION_FOCUS);
    return fader;
}
} // namespace

TEST_CASE("AccessKit: a node reads back the role, label, value and actions it was given",
          "[accesskit]")
{
    const AkNode fader = makeFader();

    CHECK(accesskit_node_role(fader.get()) == ACCESSKIT_ROLE_SLIDER);
    CHECK(takeString(accesskit_node_label(fader.get())) == "Fader 1");
    CHECK(takeString(accesskit_node_value(fader.get())) == "-4.2 dB");

    const accesskit_opt_double value = accesskit_node_numeric_value(fader.get());
    REQUIRE(value.has_value);
    CHECK_THAT(value.value, WithinAbs(-4.2, 1e-12));
    const accesskit_opt_double maxValue = accesskit_node_max_numeric_value(fader.get());
    REQUIRE(maxValue.has_value);
    CHECK_THAT(maxValue.value, WithinAbs(12.0, 1e-12));
    CHECK_FALSE(accesskit_node_numeric_value_step(fader.get()).has_value);

    CHECK(accesskit_node_supports_action(fader.get(), ACCESSKIT_ACTION_SET_VALUE));
    CHECK(accesskit_node_supports_action(fader.get(), ACCESSKIT_ACTION_FOCUS));
    CHECK_FALSE(accesskit_node_supports_action(fader.get(), ACCESSKIT_ACTION_INCREMENT));
}

TEST_CASE("AccessKit: a tree update takes its nodes and frees them with itself", "[accesskit]")
{
    AkNode window(accesskit_node_new(ACCESSKIT_ROLE_WINDOW));
    accesskit_node_set_label(window.get(), "Dusk Studio");
    accesskit_node_push_child(window.get(), kFaderId);

    const accesskit_node_ids children = accesskit_node_children(window.get());
    REQUIRE(children.length == 1);
    CHECK(children.values[0] == kFaderId);

    AkUpdate update(accesskit_tree_update_with_capacity_and_focus(2, kFaderId));
    accesskit_tree_update_set_tree_info(update.get(), accesskit_tree_info_new(kWindowId));
    accesskit_tree_update_push_node(update.get(), kWindowId, window.release());
    accesskit_tree_update_push_node(update.get(), kFaderId, makeFader().release());

    const std::string debug = takeString(accesskit_tree_update_debug(update.get()));
    CHECK_THAT(debug, ContainsSubstring("Dusk Studio"));
    CHECK_THAT(debug, ContainsSubstring("Fader 1"));
    CHECK_THAT(debug, ContainsSubstring("Slider"));
}

// Taking the address of the platform adapter's entry points makes the linker
// pull in the adapter and every system library it needs, without a window.
TEST_CASE("AccessKit: the platform adapter links into the binary", "[accesskit]")
{
#if defined(_WIN32)
    decltype(&accesskit_windows_adapter_new) volatile adapterNew = &accesskit_windows_adapter_new;
    decltype(&accesskit_windows_adapter_free) volatile adapterFree = &accesskit_windows_adapter_free;
#elif defined(__APPLE__)
    decltype(&accesskit_macos_adapter_new) volatile adapterNew = &accesskit_macos_adapter_new;
    decltype(&accesskit_macos_adapter_free) volatile adapterFree = &accesskit_macos_adapter_free;
#else
    decltype(&accesskit_unix_adapter_new) volatile adapterNew = &accesskit_unix_adapter_new;
    decltype(&accesskit_unix_adapter_free) volatile adapterFree = &accesskit_unix_adapter_free;
#endif
    const bool linked = adapterNew != nullptr && adapterFree != nullptr;
    CHECK(linked);
}
