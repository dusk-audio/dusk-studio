#pragma once

#include "../foundation/SmoothedValue.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace duskstudio
{
// A strip's tape return: audio that joins the strip after its compressor
// instead of going through its chain, which is how a take printed through that
// chain plays, and the level the chain's own output reaches the fader at. Both
// come in with the strip's input and go out with what the chain makes of it,
// so a take on the return stays in time with one going through a chain.
//
// prepare allocates; everything else is an audio-thread call and lock-free.
class TapeReturn
{
public:
    // One block, sample for sample with the strip's input. A null left is a
    // silent return, a null right the same signal as left. The chain is heard
    // at chainLevel, which moves on a 20 ms ramp, and chainGate, where there is
    // one, opens it further: at 1 the chain is heard whatever chainLevel says.
    // With chainChanged the chain gets another source from this block on, so
    // the level steps there instead of letting the new one through on the
    // ramp from the old one's.
    struct Block
    {
        const float* left = nullptr;
        const float* right = nullptr;
        const float* chainGate = nullptr;
        float chainLevel = 1.0f;
        bool chainChanged = false;
    };

    struct Output
    {
        const float* left = nullptr;
        const float* right = nullptr;
    };

    // What reads the return: the strip's mix, and the keys a strip and a bus
    // take from it. Each has its own delay; the mix has the longest.
    enum Reader : std::size_t { Mix = 0, StripKey, BusKey, NumReaders };

    // maxDelay bounds how far any of them may trail the strip's input.
    void prepare (double sampleRate, int blockSize, int maxDelay);

    // The strip's output was cut (it had no input, or was muted): what the
    // return holds must not play when the strip next runs, and the next
    // block's level stands at once.
    void clear() noexcept;
    // Nobody heard the strip in the last block, so there is no level to move
    // from: the next block's stands at once, for what the chain still holds
    // too.
    void restartLevel() noexcept { fresh = true; }

    // Takes in the strip's next block. False while the strip plays its chain's
    // output as it is, when none of the calls below has anything to do.
    bool push (const Block& block, int numSamples) noexcept;

    // Some of the return comes out in the block just pushed.
    bool sounding() const noexcept;
    // What came in before the block just pushed has all come out.
    bool drained() const noexcept;
    // Nothing the chain puts out in the block just pushed is heard. chainDelay
    // is how far its output trails the strip's input.
    bool chainShut (int chainDelay) const noexcept;
    // The same two for a block not pushed yet.
    bool wouldSound (const Block& block, int numSamples) const noexcept;
    bool wouldShut (const Block& block) const noexcept;

    // What the strip sends its fader for the block just pushed: the chain's
    // output at its level (null when the chain is shut), and the return,
    // returnDelay samples behind the strip's input.
    Output mix (const float* chainL, const float* chainR, int chainDelay, int returnDelay) noexcept;
    // Adds the return for the block just pushed to left and right. A reader
    // that asks for another delay than it had crosses to it, unless it was not
    // reading: then it comes in where the mix is.
    void addTo (Reader reader, float* left, float* right, int returnDelay) noexcept;

private:
    static constexpr std::int64_t kNever = std::numeric_limits<std::int64_t>::min() / 2;

    struct Tap
    {
        int delay = 0;
        int next = 0;
        int fadeLeft = 0;
        // What came in before this reads as silence.
        std::int64_t from = 0;
        // Where the tap was last read up to.
        std::int64_t readTo = 0;
    };

    // Whether sound that ends at soundEnd still comes out of the tap at `at`,
    // or did in the sample before.
    static bool reaches (const Tap& tap, std::int64_t soundEnd, std::int64_t at) noexcept;
    void pushGate (const Block& block, int numSamples) noexcept;

    std::vector<float> ringL, ringR, ringGate;
    std::vector<float> outL, outR;
    std::int64_t mask = 0;
    int maxDelay = 0;
    int fadeSamples = 1;

    // Positions count the samples taken in since prepare.
    std::int64_t written = 0;
    int blockSamples = 0;
    // The end of the last block of the return that was not silent, with the
    // block just pushed and without it.
    std::int64_t soundUntil = kNever;
    std::int64_t soundBefore = kNever;
    std::array<Tap, NumReaders> taps {};

    dusk::audio::SmoothedValue<float> level { 1.0f };
    // The gate before gateFrom, its latest value, the position it has held
    // that value from, and the one past its last sample below 1.
    float gateBefore = 1.0f;
    float gateNow = 1.0f;
    std::int64_t gateFrom = 0;
    std::int64_t gateSteadyFrom = kNever;
    std::int64_t shutUntil = kNever;
    bool fresh = true;
};
} // namespace duskstudio
