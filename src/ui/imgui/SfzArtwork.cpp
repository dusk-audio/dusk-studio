#include "SfzArtwork.h"
#include "../../foundation/Fs.h"
#include <BinaryData.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>

namespace
{
constexpr std::size_t kInitialDecoderBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaxDecoderBytes = 512 * 1024 * 1024;
struct ArtworkDecodeBudget;
thread_local ArtworkDecodeBudget* artworkBudget = nullptr;

struct ArtworkDecodeBudget
{
    ArtworkDecodeBudget() noexcept : previous (artworkBudget) { artworkBudget = this; }
    ~ArtworkDecodeBudget() { artworkBudget = previous; }
    ArtworkDecodeBudget (const ArtworkDecodeBudget&) = delete;
    ArtworkDecodeBudget& operator= (const ArtworkDecodeBudget&) = delete;

    std::size_t limit = kInitialDecoderBytes, used = 0;
    ArtworkDecodeBudget* previous;
};

struct alignas (std::max_align_t) ArtworkAllocation
{
    std::size_t bytes;
    ArtworkDecodeBudget* owner;
};
constexpr auto kAllocationAlignment = std::max<std::size_t> (16, alignof (std::max_align_t));
constexpr auto kAllocationHeaderBytes = (sizeof (ArtworkAllocation) + kAllocationAlignment - 1)
                                     / kAllocationAlignment * kAllocationAlignment;

void* allocateArtwork (std::size_t bytes) noexcept
{
    auto* budget = artworkBudget;
    if (budget == nullptr) return nullptr;
    const auto available = budget->limit - budget->used;
    if (bytes > available || kAllocationHeaderBytes > available - bytes) return nullptr;
    const auto total = bytes + kAllocationHeaderBytes;
    auto* storage = std::malloc (total);
    if (storage == nullptr) return nullptr;
    new (storage) ArtworkAllocation { total, budget };
    budget->used += total;
    return static_cast<char*> (storage) + kAllocationHeaderBytes;
}

void freeArtwork (void* memory) noexcept
{
    if (memory == nullptr) return;
    auto* allocation = reinterpret_cast<ArtworkAllocation*> (static_cast<char*> (memory) - kAllocationHeaderBytes);
    allocation->owner->used -= allocation->bytes;
    std::free (allocation);
}

void* reallocateArtwork (void* memory, std::size_t bytes) noexcept
{
    auto* replacement = allocateArtwork (bytes);
    if (replacement == nullptr) return nullptr;
    if (memory != nullptr)
    {
        const auto* allocation = reinterpret_cast<ArtworkAllocation*> (static_cast<char*> (memory) - kAllocationHeaderBytes);
        std::memcpy (replacement, memory, std::min (bytes, allocation->bytes - kAllocationHeaderBytes));
        freeArtwork (memory);
    }
    return replacement;
}
} // namespace

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 8192
#define STBI_MALLOC(bytes) allocateArtwork (bytes)
#define STBI_REALLOC_SIZED(memory, oldBytes, newBytes) reallocateArtwork (memory, newBytes)
#define STBI_FREE(memory) freeArtwork (memory)
#if defined (__GNUC__) || defined (__clang__)
 #pragma GCC diagnostic push
 #pragma GCC diagnostic ignored "-Wconversion"
 #pragma GCC diagnostic ignored "-Wsign-conversion"
 #pragma GCC diagnostic ignored "-Wunused-function"
 #pragma GCC diagnostic ignored "-Wzero-as-null-pointer-constant"
#endif
#include "../../../external/stb/stb_image.h"
#if defined (__GNUC__) || defined (__clang__)
 #pragma GCC diagnostic pop
#endif
#undef STBI_MALLOC
#undef STBI_REALLOC_SIZED
#undef STBI_FREE

namespace duskstudio::imgui
{
namespace
{
struct ImageResource { const char* resource; const char* credit; };
constexpr ImageResource kImages[] {
    { "sfz_piano_png", "TheresaKnott; CC0-1.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_electric_piano_png", "Docrobbie; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_organ_png", "Dongui; Public domain. Sources and adaptations: LICENSES.txt." },
    { "sfz_drums_png", "Mfaiiazi; Public domain. Sources and adaptations: LICENSES.txt." },
    { "sfz_percussion_png", "Nicole Gordine; CC BY 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_acoustic_guitar_png", "Jim Hutcheson; CC BY 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_electric_guitar_png", "Patrick Mueller; CC BY 2.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_bass_png", "Patrick Scales; Djhé; Public domain. Sources and adaptations: LICENSES.txt." },
    { "sfz_strings_png", "Cornergraf; Public domain. Sources and adaptations: LICENSES.txt." },
    { "sfz_brass_png", "BenP; CC BY 2.5. Sources and adaptations: LICENSES.txt." },
    { "sfz_woodwinds_png", "Yamaha Corporation; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_mallets_png", "The Metropolitan Museum of Art; CC0-1.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_synth_png", "Leo-setä; Clusternote; CC BY 2.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_voice_png", "Zzubnik; Public domain. Sources and adaptations: LICENSES.txt." },
    { "sfz_world_png", "Sathyadeep; Public domain. Sources and adaptations: LICENSES.txt." },
    { "sfz_collection_png", "TheresaKnott; Cornergraf; Mfaiiazi; Dusk Audio; CC0-1.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_collection_png", "TheresaKnott; Cornergraf; Mfaiiazi; Dusk Audio; CC0-1.0. Sources and adaptations: LICENSES.txt." }
};
static_assert (sizeof (kImages) / sizeof (kImages[0]) == sfz::kInstrumentCategories.size());

enum class Detail : std::size_t
{
    UprightBass, Harp, Cello, Banjo, Mandolin, Ukulele, Accordion, Harmonica,
    Saxophone, Clarinet, Bassoon, Oboe, Trumpet, Trombone, Tuba, Harpsichord,
    Vibraphone, Glockenspiel, Steelpan, Handpan, Koto, TubularBells, Handbell, Count
};

constexpr ImageResource kDetailImages[] {
    { "sfz_upright_bass_png", "papapishu; CC0-1.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_harp_png", "Museum f\u00fcr Kunst und Gewerbe Hamburg; CC0-1.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_cello_png", "Georg Feitscher; CC BY 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_banjo_png", "Zwitt95; CC BY-SA 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_mandolin_png", "Arik Kerman; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_ukulele_png", "Kollektives Schreiben; Public domain. Sources and adaptations: LICENSES.txt." },
    { "sfz_accordion_png", "ArtFavor; CC0-1.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_harmonica_png", "Sarah A Morrigan / missiridia; CC0-1.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_saxophone_png", "File:Yamaha Saxophone YAS-62.tif: Yamaha Corporation; remove backround: Habitator terrae; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_clarinet_png", "File:Yamaha Clarinet YCL-457II-22.tiff: Yamaha Corporation; remove backround: Habitator terrae; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_bassoon_png", "Yamaha Corporation; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_oboe_png", "man ichihara ; Photographed and edited by fi:K\u00e4ytt\u00e4j\u00e4:Aquazer.; CC BY-SA 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_trumpet_png", "PJ, background cropped by EWikist; CC BY-SA 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_trombone_png", "Debbie Rawson (photograph); Jonathanischoice (uploader); funded by Wikimedia Aotearoa New Zealand; CC BY 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_tuba_png", "Buffet Crampon; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_harpsichord_png", "FREYmanagement; CC BY-SA 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_vibraphone_png", "Xylosmygame at English Wikipedia; CC BY-SA 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_glockenspiel_png", "flamurai; Public domain. Sources and adaptations: LICENSES.txt." },
    { "sfz_steelpan_png", "J dahlia; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_handpan_png", "Pensierarte; CC BY-SA 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_koto_png", "Got\u014d Teij\u014d / Got\u014d Y\u016bj\u014d; CC0-1.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_tubular_bells_png", "Xylosmygame at English Wikipedia; CC BY-SA 3.0. Sources and adaptations: LICENSES.txt." },
    { "sfz_handbell_png", "M0tty; CC BY-SA 4.0. Sources and adaptations: LICENSES.txt." },
};
static_assert (sizeof (kDetailImages) / sizeof (kDetailImages[0]) == static_cast<std::size_t> (Detail::Count));

const ImageResource& detail (Detail image)
{
    return kDetailImages[static_cast<std::size_t> (image)];
}

const ImageResource& artworkEntry (sfz::InstrumentCategory category, std::string_view name, std::string_view context)
{
    using C = sfz::InstrumentCategory;
    const auto match = [&] (std::string_view value) -> const ImageResource*
    {
        const auto words = sfz::instrumentWords (value);
        const auto has = [&] (std::initializer_list<const char*> terms) { return sfz::instrumentWordsContain (words, terms); };
        switch (category)
        {
            case C::Bass:
                if (has ({ "upright bass", "double bass", "contrabass" })) return &detail (Detail::UprightBass);
                break;
            case C::Strings:
                if (has ({ "harp" })) return &detail (Detail::Harp);
                if (has ({ "cello", "violoncello" })) return &detail (Detail::Cello);
                break;
            case C::AcousticGuitar:
                if (has ({ "banjo", "ganjo" })) return &detail (Detail::Banjo);
                if (has ({ "mandolin" })) return &detail (Detail::Mandolin);
                if (has ({ "ukulele", "uke" })) return &detail (Detail::Ukulele);
                break;
            case C::World:
                if (has ({ "accordion", "bandoneon", "concertina" })) return &detail (Detail::Accordion);
                if (has ({ "harmonica", "mouth organ" })) return &detail (Detail::Harmonica);
                if (has ({ "koto" })) return &detail (Detail::Koto);
                break;
            case C::Woodwinds:
                if (has ({ "saxophone", "sax" })) return &detail (Detail::Saxophone);
                if (has ({ "clarinet" })) return &detail (Detail::Clarinet);
                if (has ({ "bassoon" })) return &detail (Detail::Bassoon);
                if (has ({ "oboe", "english horn", "cor anglais" })) return &detail (Detail::Oboe);
                break;
            case C::Brass:
                if (has ({ "trumpet", "cornet", "flugelhorn" })) return &detail (Detail::Trumpet);
                if (has ({ "trombone" })) return &detail (Detail::Trombone);
                if (has ({ "tuba", "euphonium" })) return &detail (Detail::Tuba);
                break;
            case C::Piano:
                if (has ({ "harpsichord", "spinet" })) return &detail (Detail::Harpsichord);
                break;
            case C::Mallets:
                if (has ({ "vibraphone", "vibes" })) return &detail (Detail::Vibraphone);
                if (has ({ "glockenspiel", "glock" })) return &detail (Detail::Glockenspiel);
                if (has ({ "tubular bell", "chime", "carillon" })) return &detail (Detail::TubularBells);
                if (has ({ "bell", "handbell" })) return &detail (Detail::Handbell);
                break;
            case C::Percussion:
                if (has ({ "handpan", "hang drum" })) return &detail (Detail::Handpan);
                if (has ({ "steelpan", "steel pan", "steel drum" })) return &detail (Detail::Steelpan);
                break;
            case C::ElectricPiano: case C::Organ: case C::Drums: case C::ElectricGuitar:
            case C::Synth: case C::Voice: case C::Collection: case C::Other: break;
        }
        return nullptr;
    };
    if (const auto* image = match (name)) return *image;
    if (sfz::instrumentCategory (name) == C::Other)
        if (const auto* image = match (context)) return *image;
    if (category == C::World && ! name.empty() && ! sfz::instrumentWordsContain (sfz::instrumentWords (name), { "sitar" }))
        return kImages[static_cast<std::size_t> (C::Collection)];
    return kImages[static_cast<std::size_t> (category)];
}
} // namespace

const char* instrumentArtworkResource (sfz::InstrumentCategory category, std::string_view name, std::string_view context)
{
    return artworkEntry (category, name, context).resource;
}

std::string_view instrumentArtwork (sfz::InstrumentCategory category, std::string_view name, std::string_view context)
{
    int bytes = 0;
    const auto* data = BinaryData::getNamedResource (artworkEntry (category, name, context).resource, bytes);
    return data != nullptr && bytes > 0 ? std::string_view (data, static_cast<std::size_t> (bytes)) : std::string_view {};
}

const char* instrumentArtworkCredit (sfz::InstrumentCategory category, std::string_view name, std::string_view context)
{
    return artworkEntry (category, name, context).credit;
}

namespace
{
using DecodedImage = std::unique_ptr<stbi_uc, decltype (&stbi_image_free)>;

constexpr std::size_t kMaxArtworkPixels = 16 * 1024 * 1024;

DecodedImage decodeImage (std::string_view bytes, ArtworkDecodeBudget& budget, int& width, int& height,
                          std::size_t maxPixels = kMaxArtworkPixels)
{
    const auto* data = reinterpret_cast<const stbi_uc*> (bytes.data());
    int channels = 0;
    if (! stbi_info_from_memory (data, static_cast<int> (bytes.size()), &width, &height, &channels)
        || width < 1 || height < 1 || width > 8192 || height > 8192
        || static_cast<std::uint64_t> (width) * static_cast<std::uint64_t> (height) > maxPixels)
        return { nullptr, stbi_image_free };
    // PNG inflation can grow beyond the dimensions declared by its header.
    const auto pixels = static_cast<std::size_t> (width) * static_cast<std::size_t> (height);
    budget.limit = std::min (kMaxDecoderBytes, kInitialDecoderBytes + pixels * 32);
    return { stbi_load_from_memory (data, static_cast<int> (bytes.size()), &width, &height, &channels, 4),
             stbi_image_free };
}
}

std::shared_ptr<const sfz::ArtworkPixels> decodeSkinImage (const std::filesystem::path& path, std::size_t maxRgbaBytes)
{
    static constexpr std::int64_t kMaxSkinImageBytes = 16 * 1024 * 1024;
    const auto size = dusk::fs::fileSize (path);
    if (size <= 0 || size > kMaxSkinImageBytes)
        return {};
    std::ifstream file (dusk::fs::nativeIOPath (path), std::ios::binary);
    std::string bytes (static_cast<std::size_t> (size), '\0');
    if (! file.read (bytes.data(), static_cast<std::streamsize> (bytes.size())))
        return {};

    ArtworkDecodeBudget budget;
    int width = 0, height = 0;
    const auto maxPixels = std::min (kMaxArtworkPixels, maxRgbaBytes / 4);
    const auto image = decodeImage (bytes, budget, width, height, maxPixels);
    if (! image) return {};
    const auto pixels = static_cast<std::size_t> (width) * static_cast<std::size_t> (height);
    if (pixels > maxPixels) return {};
    auto output = std::make_shared<sfz::ArtworkPixels>();
    output->width = width;
    output->height = height;
    output->rgba.assign (image.get(), image.get() + pixels * 4u);
    return output;
}

std::shared_ptr<const sfz::ArtworkPixels> decodeInstrumentArtwork (std::string_view bytes)
{
    if (bytes.empty() || bytes.size() > 4 * 1024 * 1024 || dusk::text::startsWith (bytes, "GIF8")) return {};
    ArtworkDecodeBudget budget;
    int width = 0, height = 0;
    const auto image = decodeImage (bytes, budget, width, height);
    if (! image) return {};
    auto output = std::make_shared<sfz::ArtworkPixels>();
    output->width = 512; output->height = 320;
    output->rgba.resize (512 * 320 * 4);
    for (std::size_t pixel = 0; pixel < output->rgba.size(); pixel += 4)
    {
        output->rgba[pixel] = 24; output->rgba[pixel + 1] = 27;
        output->rgba[pixel + 2] = 32; output->rgba[pixel + 3] = 255;
    }
    const double scale = std::min (500.0 / width, 308.0 / height);
    const int drawWidth = std::max (1, static_cast<int> (std::lround (width * scale)));
    const int drawHeight = std::max (1, static_cast<int> (std::lround (height * scale)));
    const int left = (512 - drawWidth) / 2, top = (320 - drawHeight) / 2;
    for (int y = 0; y < drawHeight; ++y)
        for (int x = 0; x < drawWidth; ++x)
        {
            const double sourceX = std::clamp ((x + 0.5) / scale - 0.5, 0.0, static_cast<double> (width - 1));
            const double sourceY = std::clamp ((y + 0.5) / scale - 0.5, 0.0, static_cast<double> (height - 1));
            const int x0 = static_cast<int> (sourceX), y0 = static_cast<int> (sourceY);
            const int x1 = std::min (x0 + 1, width - 1), y1 = std::min (y0 + 1, height - 1);
            const auto component = [&] (int channel)
            {
                const auto sample = [&] (int sx, int sy)
                {
                    const auto* pixel = image.get() + (static_cast<std::size_t> (sy) * static_cast<std::size_t> (width) + static_cast<std::size_t> (sx)) * 4;
                    return channel == 3 ? static_cast<double> (pixel[3]) : pixel[channel] * pixel[3] / 255.0;
                };
                const double a = sample (x0, y0) * (1 - sourceX + x0) + sample (x1, y0) * (sourceX - x0);
                const double b = sample (x0, y1) * (1 - sourceX + x0) + sample (x1, y1) * (sourceX - x0);
                return a * (1 - sourceY + y0) + b * (sourceY - y0);
            };
            auto* target = output->rgba.data() + (static_cast<std::size_t> (top + y) * 512 + static_cast<std::size_t> (left + x)) * 4;
            const double alpha = component (3) / 255.0;
            for (int channel = 0; channel < 3; ++channel)
                target[channel] = static_cast<unsigned char> (std::lround (component (channel) + target[channel] * (1 - alpha)));
        }
    return output;
}
} // namespace duskstudio::imgui
