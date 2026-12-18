// RenderTexture.cpp  —  bgfx port
#include "RenderTexture.h"

#include <Profiling/ResourceStatistics.hpp>

#include <Logger.hpp>

#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>

#include <string>
#include <vector>

#include <EngineMain.h>

#include "ViewIdManager.h"

#include <BgfxStateManager.h>

// -----------------------------------------------------------------------
// bgfx::blit() now takes bgfx::TextureRegion pairs instead of a flat
// (handle, mip, x, y, z, ...) argument list. This helper centralizes
// TextureRegion construction — if your vendored bgfx.h names these
// fields differently, this is the only place to fix.
// -----------------------------------------------------------------------
static bgfx::TextureRegion MakeTextureRegion(bgfx::TextureHandle handle,
    uint16_t width, uint16_t height, uint8_t mip = 0)
{
    bgfx::TextureRegion region{};
    region.handle = handle;
    region.mip = mip;
    region.x = 0;
    region.y = 0;
    region.z = 0;
    region.width = width;
    region.height = height;
    region.depth = 1;
    return region;
}

// -----------------------------------------------------------------------
// Format mapping
// -----------------------------------------------------------------------
bgfx::TextureFormat::Enum RenderTexture::toBgfxFormat(TextureFormat fmt) {
    switch (fmt) {
    case TextureFormat::R8:              return bgfx::TextureFormat::R8;
    case TextureFormat::RG8:             return bgfx::TextureFormat::RG8;
    case TextureFormat::RGB8:            return bgfx::TextureFormat::RGB8;
    case TextureFormat::RGBA8:           return bgfx::TextureFormat::RGBA8;
    case TextureFormat::RGB10A2:         return bgfx::TextureFormat::RGB10A2;
    case TextureFormat::RG11B10F:        return bgfx::TextureFormat::RG11B10F;
    case TextureFormat::R16F:            return bgfx::TextureFormat::R16F;
    case TextureFormat::RG16F:           return bgfx::TextureFormat::RG16F;
    // bgfx has no RGB16F or RGB32F formats; GetSupportedFormat skips them
    // through the fallback table instead of throwing here.
    case TextureFormat::RGB16F:          return bgfx::TextureFormat::Unknown;
    case TextureFormat::RGBA16F:         return bgfx::TextureFormat::RGBA16F;
    case TextureFormat::R32F:            return bgfx::TextureFormat::R32F;
    case TextureFormat::RG32F:           return bgfx::TextureFormat::RG32F;
    case TextureFormat::RGB32F:          return bgfx::TextureFormat::Unknown;
    case TextureFormat::RGBA32F:         return bgfx::TextureFormat::RGBA32F;
    case TextureFormat::Depth16:         return bgfx::TextureFormat::D16;
    case TextureFormat::Depth24:         return bgfx::TextureFormat::D24;
    case TextureFormat::Depth32F:        return bgfx::TextureFormat::D32F;
    case TextureFormat::Depth24Stencil8: return bgfx::TextureFormat::D24S8;
    case TextureFormat::Depth32FStencil8: return bgfx::TextureFormat::D32FS8;
    }
    throw std::runtime_error("RenderTexture: unknown TextureFormat");
}

size_t RenderTexture::bytesPerPixel(TextureFormat fmt) {
    switch (fmt) {
    case TextureFormat::R8:               return 1;
    case TextureFormat::RG8:              return 2;
    case TextureFormat::RGB8:             return 3;
    case TextureFormat::RGBA8:            return 4;
    case TextureFormat::RGB10A2:          return 4;
    case TextureFormat::RG11B10F:         return 4;
    case TextureFormat::R16F:             return 2;
    case TextureFormat::RG16F:            return 4;
    case TextureFormat::RGB16F:           return 6;
    case TextureFormat::RGBA16F:          return 8;
    case TextureFormat::R32F:             return 4;
    case TextureFormat::RG32F:            return 8;
    case TextureFormat::RGB32F:           return 12;
    case TextureFormat::RGBA32F:          return 16;
    case TextureFormat::Depth16:          return 2;
    case TextureFormat::Depth24:          return 3;
    case TextureFormat::Depth32F:         return 4;
    case TextureFormat::Depth24Stencil8:  return 4;
    case TextureFormat::Depth32FStencil8: return 8;   // bgfx stores D32FS8 as 64 bits
    }
    return 4;
}

uint64_t RenderTexture::msaaFlag(uint32_t samples) {
    switch (samples) {
    case 2:  return BGFX_TEXTURE_RT_MSAA_X2;
    case 4:  return BGFX_TEXTURE_RT_MSAA_X4;
    case 8:  return BGFX_TEXTURE_RT_MSAA_X8;
    case 16: return BGFX_TEXTURE_RT_MSAA_X16;
    default: return BGFX_TEXTURE_RT;            // single-sample RT
    }
}

bool RenderTexture::isDepthFormat(TextureFormat fmt) {
    switch (fmt) {
    case TextureFormat::Depth16:
    case TextureFormat::Depth24:
    case TextureFormat::Depth32F:
    case TextureFormat::Depth24Stencil8:
    case TextureFormat::Depth32FStencil8:
        return true;
    default:
        return false;
    }
}

// -----------------------------------------------------------------------
// Format names for log and error messages
// -----------------------------------------------------------------------
const char* RenderTexture::formatName(TextureFormat fmt) {
    switch (fmt) {
    case TextureFormat::R8:               return "R8";
    case TextureFormat::RG8:              return "RG8";
    case TextureFormat::RGB8:             return "RGB8";
    case TextureFormat::RGBA8:            return "RGBA8";
    case TextureFormat::RGB10A2:          return "RGB10A2";
    case TextureFormat::RG11B10F:         return "RG11B10F";
    case TextureFormat::R16F:             return "R16F";
    case TextureFormat::RG16F:            return "RG16F";
    case TextureFormat::RGB16F:           return "RGB16F";
    case TextureFormat::RGBA16F:          return "RGBA16F";
    case TextureFormat::R32F:             return "R32F";
    case TextureFormat::RG32F:            return "RG32F";
    case TextureFormat::RGB32F:           return "RGB32F";
    case TextureFormat::RGBA32F:          return "RGBA32F";
    case TextureFormat::Depth16:          return "Depth16";
    case TextureFormat::Depth24:          return "Depth24";
    case TextureFormat::Depth32F:         return "Depth32F";
    case TextureFormat::Depth24Stencil8:  return "Depth24Stencil8";
    case TextureFormat::Depth32FStencil8: return "Depth32FStencil8";
    }
    return "Unknown";
}

// -----------------------------------------------------------------------
// Fallback chains (see RENDERING_PLAN.md section 5.10). Rules: never drop
// a channel someone uses (alpha only to alpha, stencil only to stencil),
// and no 32F in colour chains that get blended or filtered.
// -----------------------------------------------------------------------
const std::vector<TextureFormat>& RenderTexture::GetFallbacks(TextureFormat format) {
    static const std::vector<TextureFormat> none{};
    static const std::vector<TextureFormat> rg11b10f{ TextureFormat::RGBA16F, TextureFormat::RGB10A2, TextureFormat::RGBA8 };
    static const std::vector<TextureFormat> rgb16f{ TextureFormat::RG11B10F, TextureFormat::RGBA16F, TextureFormat::RGB10A2, TextureFormat::RGBA8 };
    static const std::vector<TextureFormat> rgba16f{ TextureFormat::RGBA8 };
    static const std::vector<TextureFormat> rgba32f{ TextureFormat::RGBA16F };
    static const std::vector<TextureFormat> rgb32f{ TextureFormat::RGBA32F, TextureFormat::RGBA16F };
    static const std::vector<TextureFormat> rgb8{ TextureFormat::RGBA8 };
    static const std::vector<TextureFormat> r8{ TextureFormat::RGBA8 };
    static const std::vector<TextureFormat> rg8{ TextureFormat::RGBA8 };
    static const std::vector<TextureFormat> r16f{ TextureFormat::R32F, TextureFormat::RGBA16F, TextureFormat::R8 };
    static const std::vector<TextureFormat> rg16f{ TextureFormat::RGBA16F, TextureFormat::RGBA8 };
    static const std::vector<TextureFormat> r32f{ TextureFormat::R16F, TextureFormat::RGBA16F };
    static const std::vector<TextureFormat> rg32f{ TextureFormat::RGBA32F, TextureFormat::RG16F, TextureFormat::RGBA16F };
    static const std::vector<TextureFormat> depth24s8{ TextureFormat::Depth32FStencil8 };
    static const std::vector<TextureFormat> depth32fs8{ TextureFormat::Depth24Stencil8 };
    static const std::vector<TextureFormat> depth24{ TextureFormat::Depth32F, TextureFormat::Depth16 };
    static const std::vector<TextureFormat> depth32f{ TextureFormat::Depth24, TextureFormat::Depth16 };
    static const std::vector<TextureFormat> depth16{ TextureFormat::Depth24 };

    switch (format) {
    case TextureFormat::RG11B10F:         return rg11b10f;
    case TextureFormat::RGB16F:           return rgb16f;
    case TextureFormat::RGBA16F:          return rgba16f;
    case TextureFormat::RGBA32F:          return rgba32f;
    case TextureFormat::RGB32F:           return rgb32f;
    case TextureFormat::RGB8:             return rgb8;
    case TextureFormat::R8:               return r8;
    case TextureFormat::RG8:              return rg8;
    case TextureFormat::R16F:             return r16f;
    case TextureFormat::RG16F:            return rg16f;
    case TextureFormat::R32F:             return r32f;
    case TextureFormat::RG32F:            return rg32f;
    case TextureFormat::Depth24Stencil8:  return depth24s8;
    case TextureFormat::Depth32FStencil8: return depth32fs8;
    case TextureFormat::Depth24:          return depth24;
    case TextureFormat::Depth32F:         return depth32f;
    case TextureFormat::Depth16:          return depth16;
    case TextureFormat::RGBA8:            return none;
    case TextureFormat::RGB10A2:          return none;
    }
    return none;
}

bool RenderTexture::IsHdrFormat(TextureFormat format) {
    switch (format) {
    case TextureFormat::R16F:
    case TextureFormat::RG16F:
    case TextureFormat::RGB16F:
    case TextureFormat::RGBA16F:
    case TextureFormat::R32F:
    case TextureFormat::RG32F:
    case TextureFormat::RGB32F:
    case TextureFormat::RGBA32F:
    case TextureFormat::RG11B10F:
        return true;
    default:
        return false;
    }
}

bool RenderTexture::HasAlpha(TextureFormat format) {
    switch (format) {
    case TextureFormat::RGBA8:
    case TextureFormat::RGB10A2:
    case TextureFormat::RGBA16F:
    case TextureFormat::RGBA32F:
        return true;
    default:
        return false;
    }
}

// -----------------------------------------------------------------------
// Texture flags - follow the pattern from the bgfx HDR example (09-hdr):
//
//   MSAA color   ->  BGFX_TEXTURE_RT_MSAA_Xx | samplerFlags
//                   Resolvable: bgfx::blit MSAA color -> single-sample target.
//                   Must NOT have BGFX_TEXTURE_BLIT_DST (it is a blit source).
//
//   MSAA depth   ->  BGFX_TEXTURE_RT_WRITE_ONLY | BGFX_TEXTURE_RT_MSAA_Xx
//                   bgfx cannot resolve/blit MSAA depth; WRITE_ONLY tells
//                   the backend not to allocate a resolve surface.
//                   Adding any sampler or BLIT_DST flag triggers the assert:
//                   "depth MSAA texture cannot be resolved - must be
//                    WRITE_ONLY or MSAA_SAMPLE."
//
//   Single-sample -> BGFX_TEXTURE_RT | BGFX_TEXTURE_BLIT_DST | samplerFlags
//                   Receives color resolves via bgfx::blit (copyFrom).
//
// buildFlags is shared by createResources() and the isSupported() check,
// so the support check and the creation always use identical flags.
// -----------------------------------------------------------------------
uint64_t RenderTexture::buildFlags(TextureFormat format, TextureType type,
    uint32_t samples, bool sampleDepth, uint64_t samplerFlags)
{
    (void)type; // accepted for future use; the current logic does not depend on it

    const bool isMsaa = (samples > 1);
    const bool isDepth = isDepthFormat(format);

    uint64_t flags;
    if (isMsaa && isDepth) {
        // Write-only MSAA depth - no sampler flags, no BLIT_DST.
        flags = BGFX_TEXTURE_RT_WRITE_ONLY | msaaFlag(samples);
    }
    else if (isMsaa) {
        // Resolvable MSAA color - sampler flags allowed, no BLIT_DST.
        uint64_t samplerExtra = sampleDepth ? BGFX_SAMPLER_COMPARE_LEQUAL : 0;
        flags = msaaFlag(samples) | samplerFlags | samplerExtra;
    }
    else {
        if (isDepth) {
            // Depth - samplable RT, no BLIT_DST, no compare sampler
            flags = BGFX_TEXTURE_RT | samplerFlags;
            // Only add compare if caller explicitly needs shadow sampling,
            // and only if they're NOT reading raw depth values
            // uint64_t samplerExtra = sampleDepth ? BGFX_SAMPLER_COMPARE_LEQUAL : 0;
        }
        else {
            // Color resolve target
            uint64_t samplerExtra = sampleDepth ? BGFX_SAMPLER_COMPARE_LEQUAL : 0;
            flags = BGFX_TEXTURE_RT | BGFX_TEXTURE_BLIT_DST | samplerFlags | samplerExtra;
        }
    }
    return flags;
}

bool RenderTexture::isSupported(TextureFormat format, TextureType type,
    uint32_t samples, bool sampleDepth, uint64_t samplerFlags)
{
    bgfx::TextureFormat::Enum bgfxFmt = toBgfxFormat(format);
    if (bgfxFmt == bgfx::TextureFormat::Unknown)
        return false;

    // Cache the result: bgfx caps never change for the lifetime of
    // bgfx::init (bgfx::reset does not change them), so the cache is
    // never cleared.
    struct CacheKey {
        TextureFormat format;
        TextureType   type;
        uint32_t      samples;
        bool          sampleDepth;
        uint64_t      samplerFlags;
        bool operator<(const CacheKey& other) const {
            return std::tie(format, type, samples, sampleDepth, samplerFlags)
                 < std::tie(other.format, other.type, other.samples, other.sampleDepth, other.samplerFlags);
        }
    };
    static std::map<CacheKey, bool> cache;
    static std::mutex cacheMutex;

    CacheKey key{ format, type, samples, sampleDepth, samplerFlags };
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(key);
        if (it != cache.end())
            return it->second;
    }

    // In this bgfx BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA is the union of the X2..X16 bits, so only the bit for the
    // sample count being tried is checked.
    uint32_t msaaCap = 0;
    switch (samples)
    {
    case 2:  msaaCap = BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA_X2;  break;
    case 4:  msaaCap = BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA_X4;  break;
    case 8:  msaaCap = BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA_X8;  break;
    case 16: msaaCap = BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA_X16; break;
    default: break;
    }
    const uint32_t need = BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER | msaaCap;
    bool supported = (samples <= 1 || msaaCap != 0)
        && (bgfx::getCaps()->formats[bgfxFmt] & need) == need
        && bgfx::isTextureValid(0, type == TextureType::Cubemap, 1, bgfxFmt,
            buildFlags(format, type, samples, sampleDepth, samplerFlags));

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        cache[key] = supported;
    }
    return supported;
}

TextureFormat RenderTexture::GetSupportedFormat(TextureFormat wanted, TextureType type,
    uint32_t& samples, bool sampleDepth, uint64_t samplerFlags)
{
    // The wanted format first, then its fallbacks in order.
    std::vector<TextureFormat> chain;
    chain.push_back(wanted);
    const std::vector<TextureFormat>& fallbacks = GetFallbacks(wanted);
    chain.insert(chain.end(), fallbacks.begin(), fallbacks.end());

    if (samples > 1)
    {
        // Try the wanted sample count first, then halve it (8, 4, 2).
        for (TextureFormat format : chain)
            for (uint32_t s = samples; s >= 2; s /= 2)
                if (isSupported(format, type, s, sampleDepth, samplerFlags)) {
                    samples = s;
                    return format;
                }
    }

    // Last resort: single-sample.
    for (TextureFormat format : chain)
        if (isSupported(format, type, 0, sampleDepth, samplerFlags)) {
            samples = 0;
            return format;
        }

    std::string message = std::string("RenderTexture: no renderable format for ")
        + formatName(wanted) + "; tried ";
    for (size_t i = 0; i < chain.size(); ++i) {
        if (i) message += ", ";
        message += formatName(chain[i]);
    }
    throw std::runtime_error(message);
}

// -----------------------------------------------------------------------
// Constructor / destructor
// -----------------------------------------------------------------------
RenderTexture::RenderTexture(uint32_t width, uint32_t height,
                             TextureFormat format,
                             TextureType   type,
                             bool          sampleDepth,
                             uint64_t      samplerFlags,
                             uint32_t      samples)
        : m_width(width)
        , m_height(height)
        , m_format(format)
        , m_requestedFormat(format)
        , m_type(type)
        , m_samples(samples)
        , m_requestedSamples(samples)
        , m_samplerFlags(samplerFlags)
        , m_sampleDepth(sampleDepth)
{
    // Resolve the requested format against this device before creating
    // anything. m_samples is in/out: it may come back lower when the
    // requested MSAA count is not supported.
    m_format = GetSupportedFormat(m_requestedFormat, m_type, m_samples, m_sampleDepth, m_samplerFlags);

    if (m_format != m_requestedFormat || m_samples != m_requestedSamples)
    {
        // Log each distinct fallback once per run. The texture name is not
        // known yet here; SetName comes after the constructor.
        static std::set<std::string> logged;
        static std::mutex loggedMutex;
        std::string key = std::string(formatName(m_requestedFormat)) + ":"
            + std::to_string(m_requestedSamples) + " -> " + formatName(m_format)
            + ":" + std::to_string(m_samples);
        bool first = false;
        {
            std::lock_guard<std::mutex> lock(loggedMutex);
            first = logged.insert(key).second;
        }
        if (first)
        {
            std::string message;
            if (m_format == m_requestedFormat)
            {
                // Format unchanged: only the sample count was lowered.
                message = std::string("RenderTexture: ") + formatName(m_requestedFormat)
                    + " MSAA " + std::to_string(m_requestedSamples) + "x not supported here, using ";
                message += (m_samples > 0) ? (std::to_string(m_samples) + "x") : std::string("no MSAA");
            }
            else
            {
                message = std::string("RenderTexture: ") + formatName(m_requestedFormat)
                    + " not renderable here, using " + formatName(m_format);
                if (m_samples != m_requestedSamples)
                    message += " (MSAA " + std::to_string(m_requestedSamples) + "x -> "
                        + ((m_samples > 0) ? (std::to_string(m_samples) + "x") : std::string("none")) + ")";
            }
            Logger::Log(message);
        }
    }

    createResources();
}

RenderTexture::~RenderTexture()
{
    destroyResources();
}

void RenderTexture::createResources() {
    bgfx::TextureFormat::Enum bgfxFmt = toBgfxFormat(m_format);

    // Flags come from buildFlags so the support check in isSupported() and
    // the creation here always use identical flags.
    uint64_t flags = buildFlags(m_format, m_type, m_samples, m_sampleDepth, m_samplerFlags);

    if (m_type == TextureType::Cubemap) {
        m_texture = bgfx::createTextureCube(
            (uint16_t)m_width,
            false,
            1,
            bgfxFmt,
            flags
        );

        if (!bgfx::isValid(m_texture))
            throw std::runtime_error("RenderTexture: bgfx failed to create cubemap texture");

        // Default to face 0; call setCubemapFace() to switch.
        bgfx::Attachment att;
        att.init(m_texture, bgfx::Access::Write, 0);
        m_frameBuffer = bgfx::createFrameBuffer(1, &att);
    }
    else {
        m_texture = bgfx::createTexture2D(
            (uint16_t)m_width,
            (uint16_t)m_height,
            false,
            1,
            bgfxFmt,
            flags
        );

        if (!bgfx::isValid(m_texture))
            throw std::runtime_error("RenderTexture: bgfx failed to create texture");

        // Pass false so the framebuffer does NOT own the texture —
        // we destroy them independently in destroyResources().
        m_frameBuffer = bgfx::createFrameBuffer(1, &m_texture, false);
    }

    if (!bgfx::isValid(m_frameBuffer))
        throw std::runtime_error("RenderTexture: bgfx failed to create framebuffer");

    // Resource statistics
    size_t texSize = (size_t)m_width * m_height * bytesPerPixel(m_format) * m_samples;
    if (m_type == TextureType::Cubemap) texSize *= 6;

    ResourceStatistics::Instance().registerResource(
        ResourceType::RenderTexture, m_texture.idx, texSize, m_name);
}

void RenderTexture::destroyResources() {
    ResourceStatistics::Instance().unregisterResource(
        ResourceType::RenderTexture, m_texture.idx);

    if (bgfx::isValid(m_frameBuffer)) {
        bgfx::destroy(m_frameBuffer);
        m_frameBuffer = BGFX_INVALID_HANDLE;
    }
    if (bgfx::isValid(m_texture)) {
        bgfx::destroy(m_texture);
        m_texture = BGFX_INVALID_HANDLE;
    }
}

// -----------------------------------------------------------------------
// Render-target configuration
// -----------------------------------------------------------------------
void RenderTexture::setAsRenderTarget(uint16_t x, uint16_t y,
    uint16_t w, uint16_t h)
{
    m_viewId = ViewIdManager::GiveNextId();
    bgfx::setViewFrameBuffer(m_viewId, m_frameBuffer);
    bgfx::setViewRect(m_viewId,
        x, y,
        w ? w : (uint16_t)m_width,
        h ? h : (uint16_t)m_height);
}

void RenderTexture::setCubemapFace(uint8_t face) {
    if (m_type != TextureType::Cubemap)
        return;

    if (bgfx::isValid(m_frameBuffer))
        bgfx::destroy(m_frameBuffer);

    bgfx::Attachment att;
    att.init(m_texture, bgfx::Access::Write, face);
    m_frameBuffer = bgfx::createFrameBuffer(1, &att);

    m_viewId = ViewIdManager::GiveNextId();
    bgfx::setViewFrameBuffer(m_viewId, m_frameBuffer);
}

// -----------------------------------------------------------------------
// Resize
// -----------------------------------------------------------------------
bool RenderTexture::resize(uint32_t width, uint32_t height) {
    if (width == m_width && height == m_height) return false;

    destroyResources();
    m_width = width;
    m_height = height;
    createResources();

    if (!m_name.empty())
        bgfx::setName(m_texture, m_name.c_str());

    return true;
}

// -----------------------------------------------------------------------
// Copy (blit) — MSAA color resolve
//
// Claim a fresh view ID from ViewIdManager so the blit is sequenced
// correctly between surrounding passes.  The destination texture must
// have been created with BGFX_TEXTURE_BLIT_DST (single-sample targets).
// MSAA depth textures are WRITE_ONLY and cannot be the source of a blit;
// callers must never call copyFrom() on a depth texture.
// -----------------------------------------------------------------------
void RenderTexture::copyFrom(const RenderTexture* src) {
    if (!src)
        throw std::runtime_error("RenderTexture::copyFrom: null source");

    if (m_width != src->width() ||
        m_height != src->height() ||
        m_format != src->format())
    {
        throw std::runtime_error(
            "RenderTexture::copyFrom: source/destination dimension or format mismatch");
    }

    if (false) //causes problems on d3d. I'll just use alternative aproach
    {
        // Fast path — native blit (desktop GL / Vulkan / Metal / D3D).
        // (BGFX_CAPS_TEXTURE_BLIT was removed — blit is unconditionally
        // supported now — but this path stays disabled per the note above.)
        bgfx::ViewId blitView = ViewIdManager::GiveNextId();

        bgfx::TextureRegion dstRegion = MakeTextureRegion(
            m_texture, (uint16_t)m_width, (uint16_t)m_height);
        bgfx::TextureRegion srcRegion = MakeTextureRegion(
            src->m_texture, (uint16_t)m_width, (uint16_t)m_height);

        bgfx::blit(blitView, dstRegion, srcRegion);
    }
    else
    {
        // Slow path — shader copy (WebGL / any backend without blit support).
        // Render src into this texture via the renderer's fullscreen quad.
        Renderer* r = EngineMain::MainInstance->MainRenderer;

        setAsRenderTarget();


        r->copyShader->UseProgram();
        r->copyShader->SetTexture("screenTexture", src->textureHandle());

        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
        BgfxStateManager::Apply();
        r->RenderFullscreenQuad(r->copyShader);
    }
}

// -----------------------------------------------------------------------
// Mutators
// -----------------------------------------------------------------------
void RenderTexture::setSamples(uint32_t samples) {
    if (samples == m_requestedSamples) return;
    m_requestedSamples = samples;

    // Re-run the support check with the new sample count. Resolve first so
    // a throw does not leave the texture destroyed.
    uint32_t newSamples = samples;
    TextureFormat newFormat = GetSupportedFormat(m_requestedFormat, m_type, newSamples, m_sampleDepth, m_samplerFlags);

    destroyResources();
    m_format = newFormat;
    m_samples = newSamples;
    createResources();
}

void RenderTexture::setTextureType(TextureType newType) {
    if (newType == m_type) return;

    // The type changed, so the support check must run again for the new
    // type. Resolve first so a throw does not leave the texture destroyed.
    uint32_t newSamples = m_requestedSamples;
    TextureFormat newFormat = GetSupportedFormat(m_requestedFormat, newType, newSamples, m_sampleDepth, m_samplerFlags);

    destroyResources();
    m_type = newType;
    m_format = newFormat;
    m_samples = newSamples;
    createResources();
}

void RenderTexture::SetName(const std::string& name) {
    m_name = name;
    if (bgfx::isValid(m_texture))
        bgfx::setName(m_texture, name.c_str(), (int32_t)name.size());
    ResourceStatistics::Instance().setResourceName(
        ResourceType::RenderTexture, m_texture.idx, name);
}