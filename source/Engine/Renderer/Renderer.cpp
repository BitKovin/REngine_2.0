// Renderer.cpp — bgfx port
#include "Renderer.h"

#include "../EngineMain.h"
#include "../LightSystem/LightManager.h"
#include "../DebugDraw.hpp"
#include "../FogManager.h"

#include "Abstractions/ViewIdManager.h"
#include "PostProcess/CompositeEffect.h"
#include "RenderCameraManager.h"

#include <algorithm>
#include <numeric>
#include <utility>
#include <bgfx/bgfx.h>
#include <BgfxStateManager.h>
#include <Profiling/ResourceStatistics.hpp>

#include <World/WorldOrientationManager.h>

// No more <StaticMesh.h> - Renderer only talks to IDrawCommand now (see DetailShadowUtils.h for where the dynamic_cast<StaticMesh*> logic moved).
#include "../DrawCommands/DetailShadowUtils.h"

// -----------------------------------------------------------------------
// bgfx clear-color helper  (RGBA packed as uint32_t 0xRRGGBBAA)
// -----------------------------------------------------------------------
static constexpr uint32_t kClearBlack = 0x000000ff;
static constexpr uint32_t kClearAlpha1 = 0x000000ff;

// -----------------------------------------------------------------------
// Constructor / destructor
// -----------------------------------------------------------------------
Renderer::Renderer()
{

    Instance = this;

    // The scene colour format follows the platform preference (RENDERING_PLAN.md 5.10).
    MainCamera.ColorFormat = PreferLowPrecision ? TextureFormat::RGB10A2 : TextureFormat::RG11B10F;

    InitFrameBuffers(MainCamera);
    InitResolveFrameBuffers(MainCamera);

    copyShader = ShaderManager::GetShaderProgram("vs_fullscreen", "fs_copy");
    depthCopyShader = ShaderManager::GetShaderProgram("vs_fullscreen", "fs_copy_depth");
    depthMsaaResolveShader = ShaderManager::GetShaderProgram("vs_fullscreen", "fs_resolve_depth_msaa");



    if (LightManager::DirectionalShadowsEnabled)
    {
        DirectionalShadowMap = new RenderTexture(
            LightManager::ShadowMapResolution, LightManager::ShadowMapResolution,
            TextureFormat::Depth32F, TextureType::Texture2D);
        DirectionalShadowMap->SetName("DirectionalShadowMap");
        DirectionalShadowMapFBO = new Framebuffer();
        DirectionalShadowMapFBO->attachDepth(DirectionalShadowMap);

        DetailDirectionalShadowMap = new RenderTexture(
            LightManager::ShadowMapResolution, LightManager::ShadowMapResolution,
            TextureFormat::Depth32F, TextureType::Texture2D);
        DetailDirectionalShadowMap->SetName("DetailDirectionalShadowMap");
        DetailDirectionalShadowMapFBO = new Framebuffer();
        DetailDirectionalShadowMapFBO->attachDepth(DetailDirectionalShadowMap);
    }

    const bgfx::Caps* caps = bgfx::getCaps();
    uint32_t maxFBs = caps->limits.maxFrameBuffers;

	Logger::Log("Max framebuffers supported by GPU: " + to_string(maxFBs));

    InitFullscreenBuffers();

    // The engine composite is the post stack's last pass; a game that wants its own
    // composite subclass replaces it in its startup code (RENDERING_PLAN.md, Phase C).
    MainCamera.PostProcess.Add<CompositeEffect>();
}

vec3 snapToGrid(vec3 position, float gridSize)
{
    return round(position / gridSize) * gridSize;
}

Renderer::~Renderer()
{
    // MainCamera's destructor deletes colorBuffer and depthBuffer now.
    if (bgfx::isValid(m_fullscreenVB))
    {
        ResourceStatistics::Instance().unregisterResource(ResourceType::VertexBuffer, m_fullscreenVB.idx);
        bgfx::destroy(m_fullscreenVB);
    }
}

// -----------------------------------------------------------------------
// RenderLevel
// -----------------------------------------------------------------------
void Renderer::RenderLevel(Level* level, bgfx::FrameBufferHandle targetFrameBuffer)
{
    // The main camera copies the static Camera's finished values, so the picture stays exactly what it was.
    MainCamera.Position = Camera::finalizedPosition;
    MainCamera.Rotation = Camera::finalizedRotation;
    MainCamera.FOV = Camera::FOV;
    MainCamera.ViewmodelFOV = Camera::ViewmodelFOV;
    MainCamera.FarPlane = Camera::FarPlane;
    MainCamera.Resolution = GetScreenResolution();
    MainCamera.MultiSampleCount = MultiSampleCount;
    MainCamera.SetMatrices(Camera::finalizedView, Camera::finalizedProjection, Camera::finalizedProjectionViewmodel, Camera::frustum);

    // Until visibility per camera exists (RENDERING_PLAN.md phase E), Level fills VisibleDrawCommands and the main camera
    // borrows them for the frame.
    std::swap(MainCamera.DrawCommands, level->VisibleDrawCommands);
    CurrentCamera = &MainCamera;

    if (LightManager::DirectionalShadowsEnabled)
    {
        RenderDirectionalLightShadows(level->ShadowRenderList, *DirectionalShadowMapFBO, 4);
        RenderDirectionalLightShadows(level->DetailShadowRenderList, *DetailDirectionalShadowMapFBO, 3);
    }

    for (auto drawable : level->VissibleRenderList)
        drawable->PreDraw();

    // Virtual cameras draw here (RENDERING_PLAN.md phase F): the PreDraw loop above has set this frame's textures and
    // MarkSeen calls, and the monitors in the main view show this frame's picture.
    RenderCameraManager::RenderAll();

    RenderView(&MainCamera);

    // Post-processing writes the main camera's picture into the target; the composite is its last pass.
    RenderTexture* scene = MainCamera.colorResolveBuffer;
#if __EMSCRIPTEN__
    scene = MainCamera.colorBuffer;
#endif // __EMSCRIPTEN__
    MainCamera.PostProcess.Render(MainCamera, scene, MainCamera.depthResolveBuffer, targetFrameBuffer, GetNativeScreenResolution());

    TexturePool.DeleteUnused(frameNumber);
    frameNumber++;

    CurrentCamera = nullptr;
    std::swap(MainCamera.DrawCommands, level->VisibleDrawCommands);
}

// Two shadow colors count as "the same" for batching if every channel is within this distance.
constexpr float kShadowGroupMaxColorDist = 0.02f;

static bool ShadowColorsSimilar(const vec3& a, const vec3& b)
{
    return std::abs(a.r - b.r) <= kShadowGroupMaxColorDist &&
        std::abs(a.g - b.g) <= kShadowGroupMaxColorDist &&
        std::abs(a.b - b.b) <= kShadowGroupMaxColorDist;
}

struct ShadowCandidate
{
    IDrawCommand* command;
    vec3          shadowColor;
    BoundingBox   bounds;
};

// A mesh that cast last frame keeps casting this far past the distance limit, and this many places past the count limit (stencil shadows can't fade).
constexpr float kDetailShadowDistanceMargin = 1.0f;
constexpr int   kDetailShadowCountSlack     = 4;

// Keeps only the candidates of meshes inside the budget - within maxDistance of the camera and among the maxCount nearest (0 = no limit) -
// plus every AlwaysCastDetailShadow one. Whole meshes are kept or dropped. `casting` holds the meshes that were kept last frame and gets this frame's.
static void ApplyDetailShadowBudget(std::vector<ShadowCandidate>& candidates, float maxDistance, int maxCount, std::unordered_set<const void*>& casting)
{
    std::vector<std::pair<float, const void*>> owners;
    std::unordered_set<const void*> seen;

    for (const ShadowCandidate& candidate : candidates)
    {
        if (!candidate.command->AlwaysCastDetailShadow && seen.insert(candidate.command->Owner).second)
            owners.emplace_back(candidate.command->SortDistance, candidate.command->Owner);
    }

    std::sort(owners.begin(), owners.end());

    std::unordered_set<const void*> kept;
    int rank = 0; // among the owners inside the distance limit, nearest first

    for (const auto& [distance, owner] : owners)
    {
        const bool castBefore = casting.count(owner) > 0;

        if (maxDistance > 0.0f && distance > maxDistance + (castBefore ? kDetailShadowDistanceMargin : 0.0f))
            continue;

        if (maxCount <= 0 || rank < maxCount + (castBefore ? kDetailShadowCountSlack : 0))
            kept.insert(owner);

        ++rank;
    }

    candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const ShadowCandidate& candidate)
        {
            return !candidate.command->AlwaysCastDetailShadow && kept.count(candidate.command->Owner) == 0;
        }), candidates.end());

    casting.swap(kept);
}

// No more dynamic_cast<StaticMesh*> - anything that doesn't cast a detail shadow reports GetShadowColorMult()==vec3(1) and gets filtered below.
void Renderer::DrawDetailShadows(const std::vector<IDrawCommand*>& allVisibleCommands)
{
    std::vector<ShadowCandidate> candidates;
    candidates.reserve(allVisibleCommands.size());

    for (auto* cmd : allVisibleCommands)
    {
        if (cmd->IsViewmodel) continue;

        vec3 shadowColor = cmd->GetShadowColorMult(); // computed once per mesh per frame in FinalizeFrameData
        if (shadowColor.r >= 0.999f && shadowColor.g >= 0.999f && shadowColor.b >= 0.999f)
            continue; // effectively no shadow, skip

        candidates.push_back({ cmd, shadowColor, cmd->WorldBounds });
    }

    if (DetailShadowMaxDistance > 0.0f || DetailShadowMaxCount > 0)
        ApplyDetailShadowBudget(candidates, DetailShadowMaxDistance, DetailShadowMaxCount, detailShadowCasters);

    // A group is a connected set of candidates, linked when two are color-similar and their bounds touch. Sweeping the candidates
    // sorted by bounds.Min.x only tests pairs that overlap on x, and a union-find merges the links, instead of testing every pair.
    const size_t count = candidates.size();

    std::vector<size_t> byMinX(count);
    std::iota(byMinX.begin(), byMinX.end(), size_t(0));
    std::sort(byMinX.begin(), byMinX.end(), [&](size_t a, size_t b) { return candidates[a].bounds.Min.x < candidates[b].bounds.Min.x; });

    std::vector<size_t> parent(count);
    std::iota(parent.begin(), parent.end(), size_t(0));

    auto findRoot = [&](size_t i)
    {
        while (parent[i] != i)
        {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };

    for (size_t a = 0; a < count; ++a)
    {
        const ShadowCandidate& first = candidates[byMinX[a]];

        for (size_t b = a + 1; b < count && candidates[byMinX[b]].bounds.Min.x <= first.bounds.Max.x; ++b)
        {
            const ShadowCandidate& second = candidates[byMinX[b]];

            if (ShadowColorsSimilar(first.shadowColor, second.shadowColor) && first.bounds.Intersects(second.bounds))
            {
                const size_t rootA = findRoot(byMinX[a]);
                const size_t rootB = findRoot(byMinX[b]);
                parent[rootA] = rootB;
            }
        }
    }

    // Groups in order of their lowest candidate index, members in index order.
    std::vector<std::vector<size_t>> groups;
    std::vector<size_t> groupOfRoot(count, count);

    for (size_t i = 0; i < count; ++i)
    {
        size_t& groupIndex = groupOfRoot[findRoot(i)];

        if (groupIndex == count)
        {
            groupIndex = groups.size();
            groups.emplace_back();
        }

        groups[groupIndex].push_back(i);
    }

    for (const std::vector<size_t>& group : groups)
    {
        // Render the whole group as a single stencil-fill / darken / clear cycle.
        auto savedState = BgfxStateManager::GetState();

        for (size_t gi : group)
            candidates[gi].command->DrawShadowVolumeStencil(CurrentCamera->GetView(), CurrentCamera->GetProjection());

        DetailShadowUtils::ApplyShadowDarkening(candidates[group[0]].shadowColor);
        DetailShadowUtils::ClearShadowStencil();

        BgfxStateManager::SetState(savedState);
        bgfx::setStencil(BGFX_STENCIL_NONE);
    }
}

// -----------------------------------------------------------------------
// RenderView
// -----------------------------------------------------------------------
void Renderer::RenderView(RenderCamera* camera)
{
    // Virtual cameras take their own no-MSAA path (RENDERING_PLAN.md 5.7); everything below is the main camera's.
    if (camera != &MainCamera)
    {
        RenderVirtualView(camera);
        return;
    }

    FrameDrawCommandLists& commands = camera->DrawCommands;
    ivec2 res = GetScreenResolution();

    // ---- MSAA bookkeeping ----
#if defined(BGFX_PLATFORM_EMSCRIPTEN) || defined(__ANDROID__)
    MultiSampleCount = 0;
#endif

    if (MultiSampleCount)
    {
        if (camera->colorBuffer->type() == TextureType::Texture2D)
            InitFrameBuffers(*camera);

        if (camera->colorBuffer->requestedSamples() != MultiSampleCount)
        {
            InitFrameBuffers(*camera);
        }

        camera->colorBuffer->setSamples(MultiSampleCount);
        camera->depthBuffer->setSamples(camera->colorBuffer->samples());
    }
    else
    {
        if (camera->colorBuffer->type() == TextureType::Texture2DMultisample)
            InitFrameBuffers(*camera);

        camera->colorBuffer->setSamples(0);
        camera->depthBuffer->setSamples(camera->colorBuffer->samples());
    }

    // ---- Resize all buffers ----
    // If any texture is resized its handle changes, so we must rebuild the
    // FBOs that reference it immediately after resizing.
    bool resized = false;
    resized |= camera->colorBuffer->resize(res.x, res.y);
    resized |= camera->depthBuffer->resize(res.x, res.y);
    if (resized)
    {
        // Texture handles changed — rebuild both FBOs that reference them.
        //forwardDepthFBO->attachDepth(depthBuffer);
        camera->forwardFBO->attachColor(camera->colorBuffer, 0u);
        camera->forwardFBO->attachDepth(camera->depthBuffer);
    }

    bool resolveResized = false;
    resolveResized |= camera->colorResolveBuffer->resize(res.x, res.y);
    resolveResized |= camera->customIdResolveBuffer->resize(res.x, res.y);
    resolveResized |= camera->depthResolveBuffer->resize(res.x, res.y);
    if (resolveResized)
    {
        camera->forwardResolveFBO->attachColor(camera->colorResolveBuffer, 0u);
        camera->forwardResolveFBO->attachDepth(camera->depthResolveBuffer);
        camera->customIdFBO->attachColor(camera->customIdResolveBuffer, 0u);
    }

    //too tired of trying to resolve depth. I'll just render it twice. Not a big deal
    {

        camera->forwardResolveFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Default);

        // Clear depth only — no color attachment on this FBO.
        bgfx::setViewClear(vid, BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL, kClearBlack, 1.0f, 0);


        // Depth write only, less-than test, back-face cull.
        BgfxStateManager::Reset();
        BgfxStateManager::SetWriteRGB(false);
        BgfxStateManager::SetWriteAlpha(false);
        BgfxStateManager::SetWriteDepth(true);
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);
        BgfxStateManager::SetMSAA(false);

        for (auto* cmd : commands.Depth)
        {

            if (cmd->OnlyShadows) continue;

            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawDepth(camera->GetView(), P);
        }
    }

    // ====================================================================
    // Pass A — Depth pre-pass
    // Uses forwardDepthFBO — its own dedicated view ID, separate from
    // forwardFBO. This is critical: if both passes share a view, the second
    // setViewClear call overwrites the first (depth clear is lost) and bgfx
    // may reorder draws within the view, breaking the pre-pass.
    // ====================================================================
    {

        camera->forwardFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Sequential);

        // Clear depth only — no color attachment on this FBO.
        bgfx::setViewClear(vid, BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL, kClearBlack, 1.0f, 0);
        //bgfx::setViewClear(vid, BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL | BGFX_CLEAR_COLOR, kClearBlack, 1.0f, 0);

        // Depth write only, less-than test, back-face cull.
        BgfxStateManager::Reset();
        BgfxStateManager::SetWriteRGB(false);
        BgfxStateManager::SetWriteAlpha(false);
        BgfxStateManager::SetWriteDepth(true);
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);
        BgfxStateManager::SetMSAA(MultiSampleCount > 0);

        for (auto* cmd : commands.Depth)
        {

            if (cmd->OnlyShadows) continue;

            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawDepth(camera->GetView(), P);
        }
    }

    // Resolve depth pre-pass → single-sample. Safe here because we haven't
    // written any color yet and forwardDepthFBO has no color attachment.
    camera->forwardFBO->resolveDepthOnly(*camera->forwardResolveFBO);

    // ====================================================================
    // Pass B — Opaque + transparent color pass
    // Uses forwardFBO — a different view ID from Pass A. This guarantees
    // the GPU executes Pass A fully before Pass B begins.
    // ====================================================================
    {

        camera->forwardFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Sequential);
        bgfx::setViewClear(vid, BGFX_CLEAR_NONE);

        // Clear color only — depth was already written by Pass A.
        //bgfx::setViewClear(vid, BGFX_CLEAR_COLOR, kClearBlack, 1.0f, 0);

        // Opaque: RGB+A write, no depth write, lequal test, back-face cull.
        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);
        BgfxStateManager::SetMSAA(MultiSampleCount > 0);

		bgfx::setViewName(vid, "ForwardOpaquePass");


        // commands.Depth only contains Opaque/Masked, decided per-submesh at collection time - the actual fix for "one transparent submesh forces the whole model".
        for (auto* cmd : commands.Depth)
        {
            
            if (cmd->OnlyShadows) continue;

            if (cmd->ReceiveDetailShadows == false) continue;
            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawForward(camera->GetView(), P);
        }

        if (DynamicShadows)
        {
            DrawDetailShadows(commands.All);
        }


        for (auto* cmd : commands.Depth)
        {

            if (cmd->OnlyShadows) continue;

            if (cmd->ReceiveDetailShadows) continue;
            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawForward(camera->GetView(), P);
        }

        camera->forwardFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        vid = ViewIdManager::GetCurrentId();

        bgfx::setViewClear(vid, BGFX_CLEAR_NONE);

        bgfx::setViewMode(vid, bgfx::ViewMode::Sequential);
		bgfx::setViewName(vid, "ForwardTransparentPass");

        // Transparent: RGB+A write, no depth write, lequal test, alpha blend.
        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
        BgfxStateManager::SetBlend(BgfxStateManager::Blend::Alpha);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);
        BgfxStateManager::SetMSAA(MultiSampleCount > 0);

		BgfxStateManager::SetWriteDepth(false);

        Level::Current->BspData.RenderTransparentFaces();

        BgfxStateManager::SetWriteDepth(true);

        // commands.Transparent only ever contains Transparent commands - no per-mesh check needed here.
        for (auto* cmd : commands.Transparent)
        {

            if (cmd->OnlyShadows) continue;

            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawForward(camera->GetView(), P);
        }

        DebugDraw::Draw();
    }

    // Resolve color + depth → single-sample resolve FBO.
    camera->forwardFBO->resolve(*camera->forwardResolveFBO);
    BgfxStateManager::SetMSAA(false);
    // ====================================================================
    // Pass C — Custom ID pass  (single-sample, no depth write)
    // ====================================================================
    {

        camera->customIdFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Sequential);

        bgfx::setViewClear(vid, BGFX_CLEAR_COLOR, kClearBlack, 1.0f, 0);

        bgfx::touch(ViewIdManager::GetCurrentId());

        // No depth test — write color IDs only.
        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
        BgfxStateManager::SetBlend(BgfxStateManager::Blend::Alpha);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);

        BgfxStateManager::SetWriteDepth(false);

        // Unfiltered - DrawCustomId() itself early-returns when CustomId == 0.
        for (auto* cmd : commands.All)
        {
            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawCustomId(camera->GetView(), P);
        }
    }
}

// -----------------------------------------------------------------------
// RenderDirectionalLightShadows
// -----------------------------------------------------------------------
void Renderer::RenderDirectionalLightShadows(vector<IDrawMesh*>& ShadowRenderList,
    Framebuffer& fbo,
    int                 /*numCascades*/)
{

}

// -----------------------------------------------------------------------
// RenderFullscreenQuad
// State must be set by the caller via BgfxStateManager before calling this.
// -----------------------------------------------------------------------
void Renderer::RenderFullscreenQuad(Shader* shader)
{
    bgfx::setVertexBuffer(0, m_fullscreenVB);
	shader->Submit(ViewIdManager::GetCurrentId());
}

// -----------------------------------------------------------------------
// SetSurfaceShaderUniforms
// -----------------------------------------------------------------------
void Renderer::SetSurfaceShaderUniforms(Shader* shader, float brightnessScale)
{
    if (!shader) return;

    // The camera being drawn; outside RenderLevel fall back to the main camera. Things drawn before RenderLevel (UI scene views)
    // must not read MainCamera.Position: RenderLevel fills it later in the frame, so it still holds the previous frame's value.
    const RenderCamera* camera = CurrentCamera ? CurrentCamera : &Instance->MainCamera;
    const vec3 cameraPosition = CurrentCamera ? CurrentCamera->Position : Camera::finalizedPosition;

    shader->SetUniform("lightDirection", LightManager::LightDirection);
    shader->SetUniform("brightness", 1.0f * brightnessScale);

	shader->SetUniform("worldOrientation", inverse(toMat4(WorldOrientationManager::GetWorldRotationQuat())));

    if (LightManager::DirectionalShadowsEnabled)
    {
        shader->SetUniform("lightMatrix1",
            LightManager::lightProjection1 * LightManager::lightView1);
        shader->SetUniform("lightMatrix2",
            LightManager::lightProjection2 * LightManager::lightView2);
        shader->SetUniform("lightMatrix3",
            LightManager::lightProjection3 * LightManager::lightView3);
        shader->SetUniform("lightMatrix4",
            LightManager::lightProjection4 * LightManager::lightView4);

        shader->SetTexture("shadowMap",
            EngineMain::MainInstance->MainRenderer->DirectionalShadowMap->textureHandle());
        shader->SetTexture("shadowMapDetail",
            EngineMain::MainInstance->MainRenderer->DetailDirectionalShadowMap->textureHandle());
        shader->SetTexture("shadowMapRaw",
            EngineMain::MainInstance->MainRenderer->DirectionalShadowMap->textureHandle());
        shader->SetTexture("shadowMapDetailRaw",
            EngineMain::MainInstance->MainRenderer->DetailDirectionalShadowMap->textureHandle());

        shader->SetUniform("shadowDistance1", LightManager::LightDistance1);
        shader->SetUniform("shadowDistance2", LightManager::LightDistance2);
        shader->SetUniform("shadowDistance3", LightManager::LightDistance3);
        shader->SetUniform("shadowDistance4", LightManager::LightDistance4);

        shader->SetUniform("shadowRadius1", LightManager::LightRadius1);
        shader->SetUniform("shadowRadius2", LightManager::LightRadius2);
        shader->SetUniform("shadowRadius3", LightManager::LightRadius3);
        shader->SetUniform("shadowRadius4", LightManager::LightRadius4);
    }

    shader->SetTexture("depthTexture",
        camera->depthResolveBuffer->textureHandle());

    shader->SetUniform("fog_start", FogManager::StartDistance);
    shader->SetUniform("fog_end", FogManager::EndDistance);
    shader->SetUniform("fog_opacity", FogManager::Opacity);
    shader->SetUniform("fog_color", FogManager::Color);

    shader->SetUniform("cameraPosition", cameraPosition);
    shader->SetUniform("shadowMapSize", LightManager::ShadowMapResolution);
    shader->SetUniform("shaddowOffsetScale", LightManager::ShaddowOffsetScale);
}

// -----------------------------------------------------------------------
// Resolution helpers
// -----------------------------------------------------------------------
inline ivec2 Renderer::GetScreenResolution() const
{
    return ivec2(EngineMain::MainInstance->ScreenSize.x * ResolutionScale,
        EngineMain::MainInstance->ScreenSize.y * ResolutionScale);
}

inline ivec2 Renderer::GetNativeScreenResolution() const
{
    return ivec2(EngineMain::MainInstance->ScreenSize.x,
        EngineMain::MainInstance->ScreenSize.y);
}

// -----------------------------------------------------------------------
// InitFullscreenBuffers
// -----------------------------------------------------------------------
void Renderer::InitFullscreenBuffers()
{
    m_fullscreenLayout.begin()
        .add(bgfx::Attrib::Position, 2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();

    // Single oversized triangle covering the entire NDC clip space.
    // bgfx default state is TRIANGLE_LIST, so the old 4-vertex strip
    // only drew one triangle (verts 0-1-2; vert 3 was ignored).
    // A 3-vertex oversized triangle needs no BGFX_STATE_PT_TRISTRIP,
    // no index buffer, and has no diagonal seam.
    //
    //   (-1, 3)
    //     |\
    //     |  \         clips to the [-1,+1] viewport on the GPU
    //     |    \
    //  (-1,-1)---(3,-1)
    //
    struct FullscreenVertex { float x, y, u, v; };
    static const FullscreenVertex kVerts[3] = {
        { -1.0f,  3.0f,   0.0f,  2.0f },   // top-left  (oversized)
        { -1.0f, -1.0f,   0.0f,  0.0f },   // bottom-left
        {  3.0f, -1.0f,   2.0f,  0.0f },   // bottom-right (oversized)
    };

    m_fullscreenVB = bgfx::createVertexBuffer(
        bgfx::makeRef(kVerts, sizeof(kVerts)),
        m_fullscreenLayout
    );

    if (bgfx::isValid(m_fullscreenVB))
    {
        ResourceStatistics::Instance().registerResource(
            ResourceType::VertexBuffer, m_fullscreenVB.idx, sizeof(kVerts), "Fullscreen Triangle VB");
    }
}

// -----------------------------------------------------------------------
// InitFrameBuffers
// -----------------------------------------------------------------------
void Renderer::InitFrameBuffers(RenderCamera& camera)
{
    ivec2 screenResolution = GetScreenResolution();
    TextureFormat colorFmt = camera.ColorFormat;

    delete camera.colorBuffer;      camera.colorBuffer = nullptr;
    delete camera.depthBuffer;      camera.depthBuffer = nullptr;
    delete camera.forwardFBO;       camera.forwardFBO = nullptr;

    TextureType texType = (MultiSampleCount > 0)
        ? TextureType::Texture2DMultisample
        : TextureType::Texture2D;

    constexpr uint64_t kSamplerFlags =
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
        | BGFX_SAMPLER_MIN_ANISOTROPIC | BGFX_SAMPLER_MAG_ANISOTROPIC;

    constexpr uint64_t kDepthSamplerFlags =
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
        | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT;  // NO anisotropic

    camera.colorBuffer = new RenderTexture(
        screenResolution.x, screenResolution.y,
        colorFmt, texType,
        /*sampleDepth=*/false,
        kSamplerFlags,
        MultiSampleCount > 0 ? MultiSampleCount : 0);
    camera.colorBuffer->SetName("MainColorBuffer");

    // Depth follows the colour buffer's actual sample count: samples() is what the device
    // really gave us (0 when MSAA is off), so depth never claims samples the colour lacks.
    const uint32_t colorSamples = camera.colorBuffer->samples();
    const TextureType depthType = colorSamples > 1
        ? TextureType::Texture2DMultisample
        : TextureType::Texture2D;

    camera.depthBuffer = new RenderTexture(
        screenResolution.x, screenResolution.y,
        TextureFormat::Depth24Stencil8, depthType,
        /*sampleDepth=*/false,
        kDepthSamplerFlags,
        colorSamples > 1 ? colorSamples : 0);
    camera.depthBuffer->SetName("MainDepthBuffer");

    // FIX: Depth pre-pass gets its own FBO with its own view ID.
    // This is a depth-only FBO — no color attachment.
    // bgfx will execute this view before forwardFBO's view because its
    // ID is allocated first (lower number).

    // Color pass FBO — color + the same depth buffer written by the pre-pass.
    camera.forwardFBO = new Framebuffer();
    camera.forwardFBO->attachColor(camera.colorBuffer, 0u);
    camera.forwardFBO->attachDepth(camera.depthBuffer);
}

// -----------------------------------------------------------------------
// InitResolveFrameBuffers
// -----------------------------------------------------------------------
void Renderer::InitResolveFrameBuffers(RenderCamera& camera)
{
    ivec2 screenResolution = GetScreenResolution();
    TextureFormat colorFmt = camera.ColorFormat;

    constexpr uint64_t kSamplerFlags =
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
        | BGFX_SAMPLER_MIN_ANISOTROPIC | BGFX_SAMPLER_MAG_ANISOTROPIC;

    constexpr uint64_t kDepthSamplerFlags =
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
        | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT;  // NO anisotropic

    camera.colorResolveBuffer = new RenderTexture(
        screenResolution.x, screenResolution.y,
        colorFmt, TextureType::Texture2D,
        false, kSamplerFlags);
    camera.colorResolveBuffer->SetName("ColorResolveBuffer");

    camera.customIdResolveBuffer = new RenderTexture(
        screenResolution.x, screenResolution.y,
        TextureFormat::RGBA8, TextureType::Texture2D,
        false, kDepthSamplerFlags);
    camera.customIdResolveBuffer->SetName("CustomIdResolveBuffer");

    camera.depthResolveBuffer = new RenderTexture(
        screenResolution.x, screenResolution.y,
        TextureFormat::Depth24Stencil8, TextureType::Texture2D,
        false, kDepthSamplerFlags);
    camera.depthResolveBuffer->SetName("DepthResolveBuffer");

    camera.forwardResolveFBO = new Framebuffer();
    camera.forwardResolveFBO->attachColor(camera.colorResolveBuffer, 0u);
    camera.forwardResolveFBO->attachDepth(camera.depthResolveBuffer);

    camera.customIdFBO = new Framebuffer();
    camera.customIdFBO->attachColor(camera.customIdResolveBuffer, 0u);
    camera.customIdFBO->attachDepth(camera.depthResolveBuffer);
    bgfx::setName(camera.customIdFBO->frameBufferHandle(), std::string("custom id").c_str());
}

// -----------------------------------------------------------------------
// InitVirtualCameraTargets
// -----------------------------------------------------------------------
// The virtual camera's own render targets (RENDERING_PLAN.md phase F): no MSAA, one colour texture the monitors sample,
// the depth the depth pass writes, and the custom-id buffer only when the camera asks for it.
void Renderer::InitVirtualCameraTargets(RenderCamera& camera)
{
    const ivec2 res = camera.Resolution;

    delete camera.colorBuffer;           camera.colorBuffer = nullptr;
    delete camera.depthBuffer;           camera.depthBuffer = nullptr;
    delete camera.depthResolveBuffer;    camera.depthResolveBuffer = nullptr;
    delete camera.forwardFBO;            camera.forwardFBO = nullptr;
    delete camera.forwardResolveFBO;     camera.forwardResolveFBO = nullptr;
    delete camera.customIdResolveBuffer; camera.customIdResolveBuffer = nullptr;
    delete camera.customIdFBO;           camera.customIdFBO = nullptr;

    constexpr uint64_t kSamplerFlags =
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
        | BGFX_SAMPLER_MIN_ANISOTROPIC | BGFX_SAMPLER_MAG_ANISOTROPIC;

    constexpr uint64_t kDepthSamplerFlags =
        BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP
        | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT;  // NO anisotropic

    camera.colorBuffer = new RenderTexture(
        res.x, res.y,
        camera.ColorFormat, TextureType::Texture2D,
        /*sampleDepth=*/false,
        kSamplerFlags);
    camera.colorBuffer->SetName("RenderCameraColor");

    camera.depthBuffer = new RenderTexture(
        res.x, res.y,
        TextureFormat::Depth24Stencil8, TextureType::Texture2D,
        /*sampleDepth=*/false,
        kDepthSamplerFlags);
    camera.depthBuffer->SetName("RenderCameraDepth");

    // The depth pre-pass writes here; decals and the post stack read this sampled depth.
    camera.depthResolveBuffer = new RenderTexture(
        res.x, res.y,
        TextureFormat::Depth24Stencil8, TextureType::Texture2D,
        /*sampleDepth=*/false,
        kDepthSamplerFlags);
    camera.depthResolveBuffer->SetName("RenderCameraDepthSample");

    camera.forwardFBO = new Framebuffer();
    camera.forwardFBO->attachColor(camera.colorBuffer, 0u);
    camera.forwardFBO->attachDepth(camera.depthBuffer);

    // Depth only, like the main camera's resolve FBO: the target of the first depth pass.
    camera.forwardResolveFBO = new Framebuffer();
    camera.forwardResolveFBO->attachDepth(camera.depthResolveBuffer);

    if (camera.CustomIdPass)
    {
        camera.customIdResolveBuffer = new RenderTexture(
            res.x, res.y,
            TextureFormat::RGBA8, TextureType::Texture2D,
            /*sampleDepth=*/false,
            kDepthSamplerFlags);
        camera.customIdResolveBuffer->SetName("RenderCameraCustomId");

        camera.customIdFBO = new Framebuffer();
        camera.customIdFBO->attachColor(camera.customIdResolveBuffer, 0u);
        camera.customIdFBO->attachDepth(camera.depthResolveBuffer);
    }
}

// -----------------------------------------------------------------------
// RenderVirtualView
// -----------------------------------------------------------------------
// A camera other than the main one (RENDERING_PLAN.md 5.7): the main RenderView's passes without MSAA, into the
// camera's own targets, with the camera's own matrices and draw lists.
void Renderer::RenderVirtualView(RenderCamera* camera)
{
    FrameDrawCommandLists& commands = camera->DrawCommands;
    const ivec2 res = camera->Resolution;

    // The camera's own targets, created when missing, when the resolution changed, or when CustomIdPass was switched.
    if (camera->colorBuffer == nullptr ||
        camera->colorBuffer->width() != (uint32_t)res.x || camera->colorBuffer->height() != (uint32_t)res.y ||
        camera->CustomIdPass != (camera->customIdFBO != nullptr))
        InitVirtualCameraTargets(*camera);

    // ---- Depth pass into the resolve FBO: decals and the post stack read this depth ----
    {
        camera->forwardResolveFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Default);

        // Clear depth only - no color attachment on this FBO.
        bgfx::setViewClear(vid, BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL, kClearBlack, 1.0f, 0);

        // Depth write only, less-than test, back-face cull.
        BgfxStateManager::Reset();
        BgfxStateManager::SetWriteRGB(false);
        BgfxStateManager::SetWriteAlpha(false);
        BgfxStateManager::SetWriteDepth(true);
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);
        BgfxStateManager::SetMSAA(false);

        for (auto* cmd : commands.Depth)
        {
            if (cmd->OnlyShadows) continue;

            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawDepth(camera->GetView(), P);
        }
    }

    // ---- Depth pre-pass into the forward FBO ----
    {
        camera->forwardFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Sequential);

        // Clear color and depth: nothing from last frame survives.
        bgfx::setViewClear(vid, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL, kClearBlack, 1.0f, 0);

        // Depth write only, less-than test, back-face cull.
        BgfxStateManager::Reset();
        BgfxStateManager::SetWriteRGB(false);
        BgfxStateManager::SetWriteAlpha(false);
        BgfxStateManager::SetWriteDepth(true);
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);
        BgfxStateManager::SetMSAA(false);

        for (auto* cmd : commands.Depth)
        {
            if (cmd->OnlyShadows) continue;

            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawDepth(camera->GetView(), P);
        }
    }

    // ---- Opaque ----
    {
        camera->forwardFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Sequential);
        bgfx::setViewClear(vid, BGFX_CLEAR_NONE);
        bgfx::setViewName(vid, "RenderCameraOpaquePass");

        // Opaque: RGB+A write, no depth write, lequal test, back-face cull.
        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);
        BgfxStateManager::SetMSAA(false);

        if (camera->DetailShadows && DynamicShadows)
        {
            // The main code's split: shadow receivers first, the casters darken, then the rest.
            for (auto* cmd : commands.Depth)
            {
                if (cmd->OnlyShadows) continue;
                if (cmd->ReceiveDetailShadows == false) continue;

                const mat4& P = cmd->IsViewmodel
                    ? camera->GetProjectionViewmodel()
                    : camera->GetProjection();
                cmd->DrawForward(camera->GetView(), P);
            }

            DrawDetailShadows(commands.All);

            for (auto* cmd : commands.Depth)
            {
                if (cmd->OnlyShadows) continue;
                if (cmd->ReceiveDetailShadows) continue;

                const mat4& P = cmd->IsViewmodel
                    ? camera->GetProjectionViewmodel()
                    : camera->GetProjection();
                cmd->DrawForward(camera->GetView(), P);
            }
        }
        else
        {
            for (auto* cmd : commands.Depth)
            {
                if (cmd->OnlyShadows) continue;

                const mat4& P = cmd->IsViewmodel
                    ? camera->GetProjectionViewmodel()
                    : camera->GetProjection();
                cmd->DrawForward(camera->GetView(), P);
            }
        }
    }

    // ---- Transparent ----
    {
        camera->forwardFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Sequential);
        bgfx::setViewClear(vid, BGFX_CLEAR_NONE);
        bgfx::setViewName(vid, "RenderCameraTransparentPass");

        // Transparent: RGB+A write, no depth write, lequal test, alpha blend.
        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::LEqual);
        BgfxStateManager::SetBlend(BgfxStateManager::Blend::Alpha);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);
        BgfxStateManager::SetMSAA(false);

        BgfxStateManager::SetWriteDepth(false);

        Level::Current->BspData.RenderTransparentFaces();

        BgfxStateManager::SetWriteDepth(true);

        for (auto* cmd : commands.Transparent)
        {
            if (cmd->OnlyShadows) continue;

            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawForward(camera->GetView(), P);
        }

        // No DebugDraw::Draw(): the debug lines belong to the main view.
    }

    // ---- Custom id pass, only when the camera asks for it ----
    if (camera->CustomIdPass)
    {
        camera->customIdFBO->bind(0, 0,
            static_cast<uint16_t>(res.x),
            static_cast<uint16_t>(res.y));

        bgfx::ViewId vid = ViewIdManager::GetCurrentId();
        bgfx::setViewMode(vid, bgfx::ViewMode::Sequential);

        bgfx::setViewClear(vid, BGFX_CLEAR_COLOR, kClearBlack, 1.0f, 0);

        bgfx::touch(ViewIdManager::GetCurrentId());

        // No depth test - write color IDs only.
        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
        BgfxStateManager::SetBlend(BgfxStateManager::Blend::Alpha);
        BgfxStateManager::SetCull(BgfxStateManager::Cull::CW);

        BgfxStateManager::SetWriteDepth(false);

        // Unfiltered - DrawCustomId() itself early-returns when CustomId == 0.
        for (auto* cmd : commands.All)
        {
            const mat4& P = cmd->IsViewmodel
                ? camera->GetProjectionViewmodel()
                : camera->GetProjection();
            cmd->DrawCustomId(camera->GetView(), P);
        }
    }

    // ---- Post ----
    if (!camera->PostProcess.Effects.empty())
    {
        // The stack writes RGBA8 into the camera's own output; the monitors sample it through GetTexture().
        if (camera->outputBuffer == nullptr ||
            camera->outputBuffer->width() != (uint32_t)res.x || camera->outputBuffer->height() != (uint32_t)res.y)
        {
            delete camera->outputBuffer;
            camera->outputBuffer = new RenderTexture(
                res.x, res.y,
                TextureFormat::RGBA8, TextureType::Texture2D,
                /*sampleDepth=*/false);
            camera->outputBuffer->SetName("RenderCameraOutput");
        }

        camera->PostProcess.Render(*camera, camera->colorBuffer, camera->depthResolveBuffer,
            camera->outputBuffer->frameBufferHandle(), res);
    }
    else if (camera->outputBuffer != nullptr)
    {
        // The stack is empty again: the monitors sample colorBuffer, the output is not needed.
        delete camera->outputBuffer;
        camera->outputBuffer = nullptr;
    }
}
