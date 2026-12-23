#include "StripSettingsFields.h"

#include <algorithm>
#include <functional>
#include <random>

namespace duskstudio
{
namespace
{
constexpr auto kRelaxed = std::memory_order_relaxed;

struct FromStrip
{
    template <typename T> void value (T& to, const T& from) noexcept { to = from; }
    template <typename T>
    void atomic (T& to, const std::atomic<T>& from, std::memory_order order = kRelaxed) noexcept
    {
        to = from.load (order == std::memory_order_release ? std::memory_order_acquire : kRelaxed);
    }
    void dial (std::uint64_t& to, const LegacyEqDial& from) noexcept { to = from.raw(); }
};

struct ToStrip
{
    template <typename T> void value (T& to, const T& from) noexcept { to = from; }
    template <typename T>
    void atomic (std::atomic<T>& to, const T& from, std::memory_order order = kRelaxed) noexcept { to.store (from, order); }
    void dial (LegacyEqDial& to, std::uint64_t from) noexcept { to.setRaw (from); }
};

struct Compare
{
    bool same = true;

    template <typename T> void value (const T& a, const T& b) noexcept { same = same && std::equal_to<T>() (a, b); }
    template <typename T>
    void atomic (const T& a, const T& b, std::memory_order = kRelaxed) noexcept { value (a, b); }
    void dial (std::uint64_t a, std::uint64_t b) noexcept { value (a, b); }
};

template <typename Is>
bool anyRegion (const Track& t, Is is)
{
    return std::any_of (t.regions.begin(), t.regions.end(), [&is] (const AudioRegion& r) { return is (r.provenance); });
}

void notePrintedTakesOnly (Track& t) noexcept
{
    const bool only = t.settingsAside && ! t.recordingSettingsOnStrip && ! t.regions.empty()
                   && t.mode.load (kRelaxed) != (int) Track::Mode::Midi
                   && ! anyRegion (t, [] (const TakeProvenance& take) { return ! take.printed; });
    t.strip.printedTakesOnly.store (only, kRelaxed);
}
} // namespace

StripSettingsId newStripSettingsId()
{
    // 63 bits, because the session file reads ids back as signed numbers.
    std::random_device random;
    StripSettingsId id = 0;
    while (id == 0)
        id = ((StripSettingsId) (random() & 0x7fffffffu) << 32) | random();
    return id;
}

StripSettings::StripSettings()
{
    static const ChannelStripParams newStrip;
    *this = StripSettings (newStrip);
}

StripSettings::StripSettings (const ChannelStripParams& strip) noexcept
{
    FromStrip from;
    eachStripSetting (*this, strip, from);
}

const StripSettings& StripSettings::clean()
{
    static const StripSettings settings = []
    {
        StripSettings s;
        s.insertBypassed = true;
        return s;
    }();
    return settings;
}

void StripSettings::putOn (ChannelStripParams& strip) const noexcept
{
    ToStrip to;
    eachStripSetting (strip, *this, to);
}

bool StripSettings::sameAs (const StripSettings& other) const noexcept
{
    Compare compare;
    eachStripSetting (*this, other, compare);
    return compare.same;
}

bool Track::printButtonFreezes() const noexcept
{
    return frozen.load (kRelaxed) || mode.load (kRelaxed) == (int) Mode::Midi
        || (! regions.empty() && ! recordArmed.load (kRelaxed));
}

bool Track::armedToPrint() const noexcept
{
    return recordArmed.load (kRelaxed) && printEffects.load (kRelaxed) && ! printButtonFreezes();
}

StripSettingsId Track::recordingSettingsId()
{
    auto& id = settingsAside && ! recordingSettingsOnStrip ? settingsAside->id : stripSettingsId;
    if (id == 0) id = newStripSettingsId();
    return id;
}

bool Track::sortSettings()
{
    if (mode.load (kRelaxed) == (int) Mode::Midi)
    {
        notePrintedTakesOnly (*this);
        return false;
    }
    bool stripChanged = false;
    if (! settingsAside)
    {
        if (! regions.empty()
            && ! anyRegion (*this, [this] (const TakeProvenance& take) { return ! printedThroughStrip (take); }))
        {
            settingsAside = StripSettings::clean();
            recordingSettingsOnStrip = true;
        }
    }
    else
    {
        const auto recording = recordingSettingsOnStrip ? stripSettingsId : settingsAside->id;
        const auto dryWithRecording = [recording] (const TakeProvenance& take)
        {
            return ! take.printed && take.stripSettings != 0 && take.stripSettings == recording;
        };
        if ((regions.empty() || anyRegion (*this, dryWithRecording))
            && (recordingSettingsOnStrip ? *settingsAside : StripSettings (strip)).sameAs (StripSettings::clean()))
        {
            stripChanged = putSettingsOnStrip (true);
            settingsAside.reset();
            recordingSettingsOnStrip = false;
        }
    }
    notePrintedTakesOnly (*this);
    return stripChanged;
}

bool Track::putSettingsOnStrip (bool recording)
{
    if (! settingsAside || recordingSettingsOnStrip == recording) return false;
    StripSettings leaving (strip);
    leaving.id = stripSettingsId;
    settingsAside->putOn (strip);
    stripSettingsId = settingsAside->id;
    settingsAside = leaving;
    recordingSettingsOnStrip = recording;
    notePrintedTakesOnly (*this);
    return true;
}

void Track::engagePickedInsert() noexcept
{
    strip.insertBypassed.store (false, kRelaxed);
    if (settingsAside) settingsAside->insertBypassed = true;
}
} // namespace duskstudio
