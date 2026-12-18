# Rendering: cameras that render into textures, modular post-processing, render texture formats

Plan written 2026-12-18 from a design discussion with the owner. It covers three connected changes to the engine renderer
(`source/Engine/Renderer/`):

1. **Render cameras.** Any number of cameras, placed as entities in a level, render into textures that other things in the
   level show (security monitors and the like). The main camera becomes one of them.
2. **Post-processing as effect classes.** The hardcoded post chain becomes a stack of small effect classes per camera,
   cheap in memory and bandwidth, easy to add to.
3. **Render texture formats with fallbacks.** `RG11B10F` becomes the default colour format, and every format falls back
   along a fixed chain when the device can't render to it.

This document is the contract. It is written so that someone who does not know the code base can implement it phase by
phase. Follow it literally. When something here does not match the code, or a step cannot be done as written, **stop and
ask** (write the question down and return it). Never guess a design decision.

---

## 0. Rules for whoever implements this

1. Work phase by phase, in the order of section 7. A phase is done only when its checks pass. Do not start the next phase
   before that.
2. Change only what a phase lists. No refactors, renames, reformatting or "cleanups" of code you pass by. No features that
   are not in this document.
3. Before writing any helper (math, string, texture, shader), search the engine for one: `MathHelper.hpp`,
   `StringHelper`, `RenderTexture`, `Framebuffer`, `ShaderManager`, `BgfxStateManager`. Use what exists.
4. **Write in the engine's own style.** The owner rejected a data-driven, C-style version of this design. That means:
   * classes with virtual methods and public PascalCase fields (look at `Renderer`, `StaticMesh`, `PointLight`);
   * managers written as static classes, like `LightManager` and `FogManager`;
   * entities that hand their state to a manager in `Finalize()`, like `PointLight` does;
   * map properties read in `FromData(EntityData data)` with `data.GetPropertyFloat/String/...`;
   * setup and tuning in C++ code, the way `VideoSettingsData` sets fields on `MainRenderer`;
   * `Shader*` objects with `SetUniform` / `SetTexture` by name.

   **Not allowed:** JSON or other data files for post-processing, POD "view" structs, visibility bit masks, `vec4`
   parameter slots, shader generators, "profile" assets.
5. Use the engine framework directly (`Entity`, `IDrawMesh`, `StaticMesh`, `RenderTexture`, `Framebuffer`,
   `ViewIdManager`). Do not add wrapper layers (no "Actor", "Component", "Subsystem", "RenderGraph" classes).
6. Every phase before phase D must leave the picture **identical** in every game. After that, only the phases that say so
   may change how the game looks.
7. Code style: tabs, the existing brace style, comments as plain sentences that say what and why. `glm` vectors are not
   zero-initialised: always write `vec3(0.0f)`.
8. New `.cpp` files go into `source/Engine/Engine.vcxproj` (and `Engine.vcxproj.filters` if it exists). CMake picks them up
   by glob only after it is configured again.
9. Never commit, push or stash. Never mention AI, Claude or any assistant in code, comments or files.
10. Threads: `IDrawCommand::Draw*()` may one day run on a render thread. Nothing reachable from `Draw*()` may touch an
    `IDrawMesh` or `Entity` (the rule at the top of `DrawCommands/IDrawCommand.h`). Everything a draw needs is put on the
    command in `FinalizeFrameData()` or read from the camera being drawn.
11. Builds: the StealthAction commands in `source/Engine/BodyReaction/BODY_REACTION_DESIGN.md` section 0. The web build
    (Emscripten) must keep building: the renderer has web-only branches (`__EMSCRIPTEN__`, `BGFX_PLATFORM_EMSCRIPTEN`).
    Don't run the game for visual checks unless the owner asks. At the end of each phase, list exactly what the owner should
    look at, in which game and on which map.

---

## 1. What the owner decided (do not change these)

1. **The engine's OOP style, not data-driven design** (rule 4). Post effects are classes configured in C++.
2. **The static `Camera` class stays the gameplay camera.** About 95 files read it (sound, AI, raycasts, UI). Only the
   render path moves to `RenderCamera`.
3. **Every camera owns its own post stack.** The main camera has the game's stack. A virtual camera with an empty stack
   renders straight into its texture, with no post pass.
4. **Two post stages.** HDR effects run before tonemapping; LDR effects run after. Tonemapping and the LUT happen inside
   the game's composite pass, as they do today. There is no separate tonemap pass.
5. **Effects that add light don't rewrite the frame.** Bloom-type effects produce a small texture that the composite
   samples. Only effects that move pixels (motion blur, DoF, distortion) write a full-res target.
6. **`RG11B10F` is the default colour format, with fallbacks** (section 5.10). It gives HDR at the same 4 bytes per pixel as
   RGBA8. Targets that need alpha (UI, final frame) stay RGBA8.
7. **Fallbacks never drop a channel someone uses.** Alpha formats fall back only to alpha formats, and stencil formats
   only to stencil formats.
8. **MSAA fallback keeps the format first, then the sample count.** HDR at 4x beats LDR at 8x, and any MSAA beats none.
9. **Monitors cost nothing when nobody sees them.** A virtual camera renders only when something showing its picture was
   drawn the frame before.

---

## 2. Open questions (ask the owner; marked STOP in the phases)

### Answers (the owner, 2026-12-18)

* **Question 1:** virtual cameras skip the viewmodel and detail shadows by default (`DrawViewmodel = false`,
  `DetailShadows = false`).
* **Question 3:** (b) copy the shared `.sh` files into every game's `GameData/shaders/source/post/`. No change to
  `ShaderCompilationAutomation`.
* **Question 4:** Android's RGBA8 was chosen **for speed**. Add `static inline bool Renderer::PreferLowPrecision`, `true` on
  Android (`__ANDROID__`) and `false` elsewhere. When it is true, the main scene colour and resolve ask for `RGB10A2`
  instead of `RG11B10F` (no HDR; same bandwidth as RGBA8).
* **Questions 6 and 7:** no new map entities and no `entities.ent` entries for any game. Instead, **one engine test entity**:
  a camera with a plane attached to it that shows the camera's picture (section 5.4). `CameraEntity` stays as a base class
  for code to use; it is not registered as a map entity.
* Questions 2 and 5 are not answered: mirrors and portals stay out of scope; phase H (post zones) is not done unless the
  owner asks.

### The questions

1. **Virtual camera defaults:** should virtual cameras skip the viewmodel and detail shadows by default? Recommendation:
   yes, both off. Each can be turned on per camera.
2. **Mirrors and portals:** now, or later on top of `RenderCamera`? Recommendation: later. Nothing in this plan blocks them.
3. **Shared post shader code:** `ShaderCompilationAutomation` passes no `-i` include folder to `shaderc`
   (`source/ShaderCompilationAutomation/Program.cs:151`), so includes resolve next to each shader file. The four games
   hold identical copies. Choose one:
   * (a) one engine shader include folder plus an `-i` argument in `ShaderCompilationAutomation` (recommended);
   * (b) copy the shared `.sh` files into every game's `GameData/shaders/source/post/`.
4. **Android:** was the forced RGBA8 scene buffer (`Renderer.cpp:23`) chosen for speed or only for support? If for speed,
   add `Renderer::PreferLowPrecision`, which starts the colour chain at RGB10A2.
5. **Post zones** (section 5.9): wanted?
6. **Entity definitions:** each game's `GameData/entities.ent` (NetRadiant XML) lists the map entities. Is it edited by
   hand or generated by a tool? It is changed in all four games in the current working tree.
7. **Tech names** for the new map entities: proposed `render_camera` and `camera_monitor`.

---

## 3. Terms

| Term | Meaning |
|---|---|
| Main camera | The camera the player looks through. Filled every frame from the static `Camera` class. |
| Virtual camera | A `RenderCamera` that renders into a texture shown somewhere in the level. |
| Monitor | A mesh that shows a virtual camera's texture. |
| Post stack | The ordered effects one camera runs after its scene pass. |
| Composite | The game's last post pass: the LUT and colour tweaks that today live in `fs_postprocessing.sc`. |
| HDR stage / LDR stage | Effects before / after tonemapping. HDR temporaries are `RG11B10F`, LDR temporaries are RGBA8. |
| Fallback chain | The ordered formats a `RenderTexture` tries when the one asked for is not renderable. |

---

## 4. Facts about the existing code you need

### 4.1 Renderer (`source/Engine/Renderer/Renderer.h/.cpp`)
* One set of members is one view: `colorBuffer`, `depthBuffer`, `colorResolveBuffer`, `depthResolveBuffer`,
  `customIdResolveBuffer`, `forwardFBO`, `forwardResolveFBO`, `customIdFBO`.
* `RenderLevel(level, targetFrameBuffer)` (`Renderer.cpp:115`): shadows (stubs), `PreDraw()` on
  `level->VissibleRenderList`, `RenderCameraForward(level->VisibleDrawCommands)`, the motion blur block, then the final
  pass with `fullscreenShader` (`fs_postprocessing`) into `targetFrameBuffer`.
* `RenderCameraForward` (`Renderer.cpp:381`) draws: a depth pass into the resolve FBO, the MSAA depth pre-pass, the opaque
  pass, detail shadows, the transparent pass (BSP transparent faces, transparent commands, `DebugDraw`), the resolve, and
  the custom-id pass. Every draw reads `Camera::finalizedView` and `Camera::finalizedProjection` /
  `finalizedProjectionViewmodel`.
* Motion blur is hardcoded and off (`const bool blurEnabled = false`, `Renderer.cpp:147`). Its two full-res RGBA16F
  buffers are still allocated in the constructor (`Renderer.cpp:62-68`) and resized every frame (`Renderer.cpp:133-137`).
* The colour format is a `#define`: `FRAMEBUFFER_TEXTURE_FORMAT` is RGBA8 on Android, RGBA16F elsewhere
  (`Renderer.cpp:23-31`).
* `MultiSampleCount` defaults to 8 and is forced to 0 on Emscripten and Android (`Renderer.cpp:386`). On Emscripten the
  final pass samples `colorBuffer` directly instead of the resolve buffer (`Renderer.cpp:141`).
* `SetSurfaceShaderUniforms` (`Renderer.cpp:675`) reads `Camera::finalizedPosition` and the main renderer's
  `depthResolveBuffer`. `Quake3Bsp.cpp:2521` calls it too.
* `FXAAEnabled`, `MultiSampleCount` and `DynamicShadows` are set by `UI/Kit/Settings/VideoSettingsData.cpp:58-64`, and
  by ImGui sliders in `Player.cpp` of ShooterGame, StealthAction and HorrorGame.

### 4.2 Camera (`source/Engine/Camera.h/.cpp`)
* A static class. `Camera::Update` computes `view`, `projection`, `projectionViewmodel` and `frustum`, then copies them
  into `finalizedView`, `finalizedProjection` and `finalizedProjectionViewmodel` (`Camera.cpp:93-103`).

### 4.3 Visibility and draw lists
* `Level::FinalizeFrame` (`Level.cpp:839`): for each mesh with `IsCameraVisible() && Visible`, it calls
  `FinalizeFrameData()` and `CollectDrawCommands()`, sets `SortDistance = GetDistanceToCamera()`, and pushes into
  `VisibleDrawCommands` (`All`, `Depth`, `Transparent`). Only visible meshes are finalised, so a mesh the main camera
  can't see has no data for another camera.
* `StaticMesh` decides visibility in `PreFinalize` against `Camera::frustum` and the BSP cluster at
  `Camera::finalizedPosition` (`StaticMesh.cpp:165-169`); `IsCameraVisible()` returns the cached result.
  `IDrawMesh::IsCameraVisible()` defaults to `IsInFrustrum(Camera::frustum)` (`IDrawMesh.h:67`).
* `IDrawCommand` (`DrawCommands/IDrawCommand.h`) already takes matrices: `DrawForward(view, projection)`,
  `DrawDepth`, `DrawCustomId`. It carries `SortDistance`, `SortKey` and `Owner`. There are three implementors:
  `StaticMeshDrawCommand`, `BSPModelDrawCommand` and `ParticleDrawCommand`.

### 4.4 Lights (`source/Engine/LightSystem/LightManager.cpp`)
* `FinishPointLights` keeps only lights inside `Camera::frustum` (`:263`) and sorts them by distance to
  `Camera::position` (`:274`). Picking lights per object already works from bounds (`ApplyPointLightToShader`).

### 4.5 Frame order and views (`source/Engine/EngineMain.cpp`)
* `UiSceneViews::RenderAll()` renders the UI's 3D scene views into textures right before
  `MainRenderer->RenderLevel(Level::Current, FinalFrameRenderTexture->frameBufferHandle())` (`EngineMain.cpp:1072-1073`).
  That is the place for virtual cameras.
* `FinalFrameRenderTexture` and the UI target are RGBA8.
* bgfx views run in ID order. `ViewIdManager` hands out IDs, up to 256 (`Renderer/Abstractions/ViewIdManager.h`), and is
  reset every frame (`EngineMain.cpp:1232`).

### 4.6 Precedents to copy
* **Entity hands state to a manager:** `PointLight::Finalize` → `LightManager::UpdateLightSource`
  (`Entities/PointLight.cpp`).
* **Reading map properties:** `FmodReverbZone::FromData` (`Entities/Brushes/Sound/FmodReverbZone.cpp:149`).
* **Zone picked at the camera:** `FmodReverbZone::LateUpdate` point-traces at `Camera::finalizedPosition` and keeps the
  highest-priority zone. Post zones copy this.
* **Mesh that shows a render texture:** `UiWorldSurface::PreDraw` (`UI/WorldSpace/UiWorldSurface.cpp:622`) sets
  `ColorTexture = nullptr`, `ColorTextureId = <texture>.textureHandle().idx` and patches draw command 0. It does this
  every frame because the handle changes when the texture is resized.
* **Render-to-texture with a dirty check:** `UiElemSceneView::Render` (`UI/SceneView/UiElemSceneView.cpp:450`).
* **Finding an entity:** `Level::FindEntityWithName(const hashed_string&)` (`Level.hpp:251`).
* **Model entity:** `StaticMeshEntity` (`Entities/StaticMeshEntity.h`).

### 4.7 Mesh-level texture overrides (`StaticMesh.cpp:310-358`)
* `StaticMesh::ColorTextureId` / `EmissiveTextureId` apply only when `ColorTexture` or `ColorTextureId` is set. Then
  they apply to **every** submesh. If only `EmissiveTextureId` is set, the model's own textures are used and the emissive
  id is reset to 0. So a monitor has to be a screen-only mesh with `ColorTextureId` set, as `UiWorldSurface` does.

### 4.8 RenderTexture (`source/Engine/Renderer/Abstractions/RenderTexture.h/.cpp`)
* `toBgfxFormat` (`:40`) has no case for `RGB16F` or `RGB32F`, so using them throws "unknown TextureFormat". bgfx has no
  RGB16F or RGB32F.
* The only fallback: D24S8 → D32FS8 when `bgfx::isTextureValid` fails (`:124-137`).
* The flags are built inside `createResources()` (`:147-193`): MSAA colour, write-only MSAA depth, single-sample with
  `BLIT_DST`.
* `bytesPerPixel(Depth32FStencil8)` returns 5, but bgfx stores D32FS8 as 64 bits (8 bytes), so the memory stats are low.
* The default `samplerFlags` in the header contains `BGFX_SAMPLER_MIN_ANISOTROPIC` twice; one was meant to be `MAG`.
* `ShaderManager.cpp:113` and `UI/Render/UiPrimBuffer.cpp:10` do their own format caps checks.
* The bgfx the engine builds against (`Build/windows/_deps/bgfx-src`, `Build/emscripten/_deps/bgfx-src`) has
  `RGB10A2`, `RG11B10F`, `D32FS8`, `BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER` and
  `BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA`. (`Build/_bgfx_stray_backup/` is an old copy; ignore it.)

### 4.9 Post shaders
* Each game has its own `GameData/shaders/source/` folder. `fs_postprocessing.sc` (249 lines) and `lighting_common.sh`
  are identical in ShooterGame, SimGame, SlasherGame and StealthAction.
* `fs_postprocessing.sc` does: an optional FXAA sample (`fxaaEnabled` uniform), a LUT (`LutTexture`), depth-banded
  posterize with noise, and a Bayer 4x4 dither. Motion blur is `fs_motionBlur.sc` + `fs_motionBlur_apply.sc`.

---

## 5. The design

### 5.1 Files

| File | What |
|---|---|
| `Renderer/RenderCamera.h/.cpp` | `RenderCamera` |
| `Renderer/RenderCameraManager.h/.cpp` | static `RenderCameraManager` |
| `Renderer/PostProcess/PostProcessEffect.h` | `PostProcessEffect`, `PostProcessStage` |
| `Renderer/PostProcess/PostProcessStack.h/.cpp` | `PostProcessStack`, `PostProcessContext` |
| `Renderer/PostProcess/MotionBlurEffect.h/.cpp` | motion blur moved out of `Renderer` |
| `Renderer/PostProcess/CompositeEffect.h/.cpp` | engine base for a game's composite (FXAA option, LUT, dither) |
| `Renderer/Abstractions/RenderTexturePool.h/.cpp` | pool of temporary render textures |
| `Entities/CameraEntity.h/.cpp` | base entity that owns a `RenderCamera` (not a map entity) |
| `Entities/CameraScreenMesh.h/.cpp` | plane mesh that shows a `RenderCamera`'s texture |
| `Entities/RenderCameraTestEntity.h/.cpp` | test entity: a camera with a screen plane attached |
| `Entities/Brushes/PostProcessZone.hpp/.cpp` | optional (open question 5) |

### 5.2 `RenderCamera`

A plain engine object that a class owns as a member, like `SkeletalMesh`.

```cpp
class RenderCamera
{
public:
	vec3 Position = vec3(0.0f);
	vec3 Rotation = vec3(0.0f);
	float FOV = 75;
	float NearPlane = 0.05f;
	float FarPlane = 1000;
	ivec2 Resolution = ivec2(512, 512);

	bool DrawViewmodel = false;       // open question 1
	bool DetailShadows = false;       // open question 1
	bool CustomIdPass = false;
	int MultiSampleCount = 0;
	float UpdateRate = 0;             // renders per second, 0 = every frame

	TextureFormat ColorFormat = TextureFormat::RG11B10F;

	PostProcessStack PostProcess;     // empty = no post pass

	FrameDrawCommandLists DrawCommands;   // filled by Level::FinalizeFrame for this camera

	RenderCamera();
	virtual ~RenderCamera();

	virtual void UpdateMatrices();    // view, projection, viewmodel projection, frustum from the fields above
	void MarkSeen();                  // something that shows this camera's picture was drawn this frame
	bool NeedsRender() const;         // seen last frame and UpdateRate allows it (always true for the main camera)
	void Rendered();                  // RenderCameraManager calls it after drawing

	RenderTexture* GetTexture() const;   // the picture others sample (phase F)
	const mat4& GetView() const { return view; }
	const mat4& GetProjection() const { return projection; }
	const mat4& GetProjectionViewmodel() const { return projectionViewmodel; }
	const Frustum& GetFrustum() const { return frustum; }

	// The main camera copies these from the static Camera instead of computing them.
	void SetMatrices(const mat4& view, const mat4& projection, const mat4& projectionViewmodel, const Frustum& frustum);

	// Render targets, created and resized by Renderer. These are the members Renderer has today, moved here with the same
	// names; a virtual camera leaves the ones its flags don't need as nullptr.
	RenderTexture* colorBuffer = nullptr;
	RenderTexture* depthBuffer = nullptr;
	RenderTexture* colorResolveBuffer = nullptr;
	RenderTexture* depthResolveBuffer = nullptr;
	RenderTexture* customIdResolveBuffer = nullptr;
	Framebuffer* forwardFBO = nullptr;
	Framebuffer* forwardResolveFBO = nullptr;
	Framebuffer* customIdFBO = nullptr;

protected:
	mat4 view = mat4(1.0f);
	mat4 projection = mat4(1.0f);
	mat4 projectionViewmodel = mat4(1.0f);
	Frustum frustum;

	uint64_t lastSeenFrame = 0;
	double lastRenderTime = -1;
};
```

* **Phase B adds only what the main camera needs:** the transform and lens fields, `ViewmodelFOV`, the flags,
  `ColorFormat`, `DrawCommands`, the matrices with `SetMatrices` / `UpdateMatrices` and the getters, and the render
  targets. `PostProcess` comes in phase C; `MarkSeen`, `NeedsRender`, `Rendered`, `GetTexture`, `lastSeenFrame` and
  `lastRenderTime` come in phase F.
* `UpdateMatrices()` (used by virtual cameras from phase F) mirrors `Camera::Update`: view =
  `lookAt(Position, Position + MathHelper::GetForwardVector(Rotation), MathHelper::GetUpVector(Rotation))`, projection =
  `perspective(radians(FOV), Resolution.x / Resolution.y, NearPlane, FarPlane)`, viewmodel projection =
  `perspective(radians(ViewmodelFOV), aspect, 0.01f, 1.0f)`, frustum = `Frustum(projection * view, Position)`.
  Defaults: `NearPlane = 0.02f` (as `Camera`), `ViewmodelFOV` = the static `Camera::ViewmodelFOV` default.
* Until phase E, `Level::FinalizeFrame` keeps filling `Level::VisibleDrawCommands` (only `Renderer` reads it). In phase B
  `RenderLevel` swaps it into `MainCamera.DrawCommands` for the frame and swaps it back at the end (`std::swap` of the
  vectors is O(1)).

* **Main camera:** `Renderer` owns `RenderCamera MainCamera`. Every frame it is filled from the static `Camera`: position,
  rotation, the three finalised matrices and the frustum, copied, not recomputed. It keeps the full buffer set that
  `Renderer` holds today (MSAA, resolve, custom id). Those members move from `Renderer` into the main camera's buffers.
  The main camera's `MultiSampleCount` comes from `Renderer::MultiSampleCount`, so the video settings keep working.
* **Virtual camera buffers:** one colour texture (persistent, sampled by monitors) and one depth texture from the pool. No
  MSAA, no resolve, no custom-id buffer unless the flags ask for them.

### 5.3 `CameraEntity` (`render_camera`)

```cpp
class CameraEntity : public Entity
{
public:
	RenderCamera Camera;

	void FromData(EntityData data) override;   // fov, near, far, resolution, fps, viewmodel, detailshadows
	void Finalize() override
	{
		if (Visible == false) return;

		Camera.Position = Position;
		Camera.Rotation = Rotation;
		RenderCameraManager::Submit(&Camera);
	}
};

```

`CameraEntity` is **not** registered as a map entity (answer to questions 6 and 7). Code uses it as a base class.

* A game-specific camera is a subclass in game code. For example, `SecurityCamera : public CameraEntity` adds its effects
  in its constructor: `Camera.PostProcess.Add<SecurityCameraEffect>();`.
* Attached cameras (on a moving turret) work because `Finalize` copies the entity transform every frame.

### 5.4 Test entity: a camera with a plane attached (`RenderCameraTestEntity`)

Replaces the `camera_monitor` map entity (answer to questions 6 and 7). One engine entity, `RenderCameraTestEntity :
public CameraEntity`, in `source/Engine/Entities/RenderCameraTestEntity.h/.cpp`. It owns a `CameraScreenMesh` plane that
is attached to the camera (it follows the entity's transform, placed a little in front of and below the camera lens, facing
the same way), so walking up to the entity shows what the camera sees. How the test entity is spawned or placed is decided
at phase F (STOP and ask the owner if there is no existing way to spawn an entity by class from the console or a map).

The screen mesh, `CameraScreenMesh : public StaticMesh` (`source/Engine/Entities/CameraScreenMesh.h/.cpp`, so later code
can reuse it), copies `UiWorldSurface::PreDraw`:
  * set `ColorTexture = nullptr` and `ColorTextureId = camera->GetTexture()->textureHandle().idx`, every frame (the handle
    changes on resize);
  * also set `EmissiveTextureId` to the same handle, so the screen shows at full brightness;
  * patch the draw commands the same way `UiWorldSurface` patches command 0;
  * call `camera->MarkSeen()`, since `PreDraw` only runs for meshes that are drawn.
* It holds a `RenderCamera*` set by its owner (the test entity passes `&Camera`).
* Until the camera has rendered once, the screen shows a fallback texture.

### 5.5 `RenderCameraManager`

A static class, like `LightManager`.

```cpp
class RenderCameraManager
{
public:
	static inline int MaxCamerasPerFrame = 2;

	static void Submit(RenderCamera* camera);   // from CameraEntity::Finalize, every frame
	static const std::vector<RenderCamera*>& GetSubmitted();
	static void RenderAll();                     // EngineMain, right before UiSceneViews::RenderAll()
	static void Clear();                         // end of frame
};
```

* `RenderAll()` draws the submitted cameras that report `NeedsRender()`, oldest picture first, up to
  `MaxCamerasPerFrame`. Each one goes through `Renderer::RenderView(camera)`.
* **Recursion:** a camera never draws a monitor that shows its own picture. That monitor is left out of the camera's draw
  list. A monitor showing *another* camera works and is one frame behind.
* Each camera renders at most once per frame.

### 5.6 Visibility and draw lists per camera

* `IDrawMesh` gets `virtual bool IsVisibleFrom(const RenderCamera& camera)`. The default is
  `IsInFrustrum(camera.GetFrustum())`. `StaticMesh` adds the BSP cluster check at the camera's position (the same check
  as `StaticMesh.cpp:169`). The main camera keeps using the cached `IsCameraVisible()`.
* `Level::FinalizeFrame` fills `MainCamera.DrawCommands` as it fills `VisibleDrawCommands` today. It also fills
  `DrawCommands` of every camera from `RenderCameraManager::GetSubmitted()`:
  * A mesh visible to any camera gets `FinalizeFrameData()` and `CollectDrawCommands()` **once** per frame.
  * `PreDraw()` runs once for every mesh in any camera's list, not only the main camera's (`VissibleRenderList`).
* `SortDistance` keeps meaning "distance to the main camera" (the detail-shadow budget uses it). Each virtual camera
  sorts its own lists by distance to its own position, computed during its sort. Those lists are small.
* Viewmodel commands (`IsViewmodel`) go only into cameras with `DrawViewmodel`.

### 5.7 Renderer changes

* `RenderCameraForward(FrameDrawCommandLists&)` becomes `RenderView(RenderCamera* camera)`. It uses the camera's
  matrices, lists, buffers and flags:
  * main camera: today's passes, unchanged;
  * virtual camera: no MSAA, so one depth pass and no resolve; no custom-id pass unless `CustomIdPass`; no detail shadows
    unless `DetailShadows`. Depth, opaque and transparent may share one sequential bgfx view, so a virtual camera costs one
    or two view IDs.
* `Renderer::CurrentCamera` (a `RenderCamera*`) is set while a camera is drawn. `SetSurfaceShaderUniforms` reads the
  camera position and depth texture from it instead of `Camera::finalizedPosition` and `depthResolveBuffer`.
  `IDrawCommand::DrawForward(view, projection)` keeps its signature.
* After the scene pass, `RenderView` runs `camera->PostProcess.Render(...)` into the camera's output: the target frame
  buffer for the main camera, the camera's colour texture for a virtual one. An empty stack means the scene pass writes
  straight into the output.
* The motion blur block, `BlurResultBuffer`, `BlurAccumulatedBuffer`, `blurShader`, `blurApplyShader` and `FXAAEnabled`
  leave `Renderer`. `FXAAEnabled` becomes a field of the composite effect.

### 5.8 Lights

* `LightManager::FinishPointLights` keeps a light if it is inside the frustum of **any** camera that renders this frame
  (the main camera plus the submitted ones), instead of only `Camera::frustum`. The sort by distance to the main camera
  stays.

### 5.9 Post-processing

#### Effect classes

```cpp
enum class PostProcessStage { Hdr, Ldr };

class PostProcessEffect
{
public:
	bool Enabled = true;

	virtual ~PostProcessEffect() = default;

	virtual void Init() {}                                     // load shaders with ShaderManager::GetShaderProgram
	virtual PostProcessStage GetStage() const { return PostProcessStage::Ldr; }
	virtual bool IsActive() const { return Enabled; }          // inactive = no pass at all
	virtual bool WritesImage() const { return true; }          // false for add-type effects: no Destination, no swap
	virtual void Render(PostProcessContext& context) = 0;
	virtual void ReleaseResources() {}                         // free own textures; the stack calls it when an effect stays inactive
};
```

An effect's `Render` does one of two things:

* **Rewrites the image** (motion blur, DoF, distortion): it reads `context.Source` and writes `context.Destination`. The
  stack then swaps the two.
* **Adds to the image** (bloom, god rays, lens dirt): it renders only its own small textures and hands the result to the
  composite: `context.Composite->SetTexture("bloomTexture", result)`. It leaves `Source` alone, the stack does not swap,
  and the effect costs no full-res pass.

#### The stack and the context

```cpp
class PostProcessStack
{
public:
	template<typename T> T* Add();     // creates, Init()s and appends; returns the effect for setup
	template<typename T> T* Get();     // first effect that is a T (dynamic_cast), so Get<CompositeEffect>() finds a game's subclass; or nullptr
	void Render(RenderCamera& camera, RenderTexture* scene, RenderTexture* depth, bgfx::FrameBufferHandle output, ivec2 outputSize);

	std::vector<std::unique_ptr<PostProcessEffect>> Effects;
};

class PostProcessContext
{
public:
	RenderCamera* Camera = nullptr;
	RenderTexture* Source = nullptr;
	RenderTexture* Destination = nullptr;
	RenderTexture* Depth = nullptr;
	Shader* Composite = nullptr;       // the composite's shader, for add-type effects
	bool SceneIsHdr = true;

	RenderTexture* GetTemporaryTexture(ivec2 size, TextureFormat format);   // from RenderTexturePool, returned when the stack ends
	void DrawFullscreen(Shader* shader);                                    // Renderer::RenderFullscreenQuad on the next view ID
};
```

* **Order:** active HDR effects in list order, then active LDR effects, then the composite. An inactive effect is skipped
  completely.
* **No final copy:** the last effect that writes the image writes straight into `output`.
* **Formats:** HDR temporaries are `RG11B10F` (with its fallback chain), LDR temporaries are RGBA8.
* **Composite effect:** `CompositeEffect` is an engine base class. It loads the game's `fs_postprocessing` shader and
  holds `FxaaEnabled`; when that is on, the composite starts with the FXAA sample, as it does today, so FXAA costs no extra
  pass. Each game keeps its own composite shader, because it is that game's look. Cheap per-pixel tweaks (LUT,
  posterize, grain, vignette, dither) stay as fields of the composite and share its one pass.
* **Shared shader code:** FXAA, the LUT lookup and the Bayer dither move into shared `.sh` includes (open question 3).
  Each game's `fs_postprocessing.sc` becomes a short file of includes and calls.

#### Memory

* `RenderTexturePool` (a `Renderer` member) keeps one free list per (size, format). Textures are returned when a stack
  finishes and reused by the next effect or camera in the same frame and the next frames. This is safe because bgfx
  runs views in ID order and every pass takes a later ID.
* An effect that needs history owns it as a member. `MotionBlurEffect` owns its accumulation `RenderTexture` and creates
  it the first frame it is active. When the effect stays inactive, the stack calls `ReleaseResources()`.

#### Setup from game code (C++, no data files)

```cpp
auto* composite = Renderer::Instance->MainCamera.PostProcess.Add<StealthCompositeEffect>();
composite->PosterizeSteps = 50;
```

`VideoSettingsData` sets `MainCamera.PostProcess.Get<CompositeEffect>()->FxaaEnabled` instead of
`Renderer::FXAAEnabled`. The ImGui sliders in the games' `Player.cpp` keep working on `MultiSampleCount` and
`ResolutionScale`.

#### Post zones (optional, open question 5)

`PostProcessZone : public AreaBase` copies `FmodReverbZone`. In `LateUpdate` it finds the highest-priority zone at the
main camera and sets fields on the main camera's effects. Subclasses in game code decide which fields.

### 5.10 Render texture formats

#### Enum

```cpp
enum class TextureFormat {
	R8, RG8, RGB8, RGBA8,
	RGB10A2,        // 10-bit LDR, same bandwidth as RGBA8, renderable in GLES3 and WebGL2 core
	RG11B10F,       // HDR without alpha, 4 bytes per pixel: the default colour format
	R16F, RG16F, RGB16F, RGBA16F,
	R32F, RG32F, RGB32F, RGBA32F,
	Depth16, Depth24, Depth32F, Depth24Stencil8, Depth32FStencil8
};
```

* `toBgfxFormat`: add `RGB10A2` and `RG11B10F`. `RGB16F` and `RGB32F` have no bgfx format: `GetSupportedFormat` skips
  them and starts at their first fallback, so they no longer throw.
* `bytesPerPixel`: `RGB10A2` 4, `RG11B10F` 4, `Depth32FStencil8` 8.

#### Fallback chains

```cpp
class RenderTexture {
public:
	// First format of the chain this device can render to with these flags. samples may come back lower.
	static TextureFormat GetSupportedFormat(TextureFormat wanted, TextureType type, uint32_t& samples, bool sampleDepth);
	static const std::vector<TextureFormat>& GetFallbacks(TextureFormat format);

	static bool IsHdrFormat(TextureFormat format);
	static bool HasAlpha(TextureFormat format);

	TextureFormat requestedFormat() const { return m_requestedFormat; }
	...
};
```

| Asked for | Then tries, in order | Why |
|---|---|---|
| RG11B10F | RGBA16F, RGB10A2, RGBA8 | Keep HDR at double cost first, then the best LDR |
| RGB16F | RG11B10F, RGBA16F, RGB10A2, RGBA8 | No alpha needed, so the cheaper RG11B10F comes first |
| RGBA16F | RGBA8 | Alpha must survive. RG11B10F has none; RGB10A2's 2-bit alpha breaks blending |
| RGBA32F | RGBA16F | Never the other way |
| RGB32F | RGBA32F, RGBA16F | |
| RGB8 | RGBA8 | RGB8 is almost never renderable |
| R8 | RGBA8 | |
| RG8 | RGBA8 | |
| R16F | R32F, RGBA16F, R8 | R8 is fine for AO-type data; the log line warns |
| RG16F | RGBA16F, RGBA8 | |
| R32F | R16F, RGBA16F | Data textures; if none work, fail with an error |
| RG32F | RGBA32F, RG16F, RGBA16F | |
| Depth24Stencil8 | Depth32FStencil8 | The existing fallback, moved into the table |
| Depth32FStencil8 | Depth24Stencil8 | |
| Depth24 | Depth32F, Depth16 | |
| Depth32F | Depth24, Depth16 | |
| Depth16 | Depth24 | |
| RGBA8 | none | Renderable everywhere |

Rules the table follows:

* Never drop a channel someone uses: alpha only to alpha, stencil only to stencil. Detail shadows need stencil, the UI
  target needs alpha.
* No 32F in colour chains that get blended or filtered. On WebGL2, 32F needs `EXT_float_blend` to blend and
  `OES_texture_float_linear` to filter. The scene buffer is blended in the transparent pass, and bloom filters
  bilinearly.

#### Support check

* Move the flag logic out of `createResources()` into `static uint64_t buildFlags(TextureFormat, TextureType, uint32_t
  samples, bool sampleDepth, uint64_t samplerFlags)`. The check and the creation call both use it, so they can't
  disagree.
* A format counts as supported when `bgfx::isTextureValid(0, isCube, 1, bgfxFormat, flags)` is true **and**
  `bgfx::getCaps()->formats[bgfxFormat]` has `BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER` (plus
  `BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA` when samples > 1).
* Results are cached in a static map keyed by (format, type, samples, sampleDepth). Caps are fixed for the lifetime of
  `bgfx::init` (`bgfx::reset` does not change them), so the cache is never cleared.
* `ShaderManager.cpp:113` and `UiPrimBuffer.cpp:10` may switch to the same check, but only in a phase that lists it.

#### MSAA

```cpp
for (TextureFormat format : chain)              // wanted format first, then its fallbacks
	for (uint32_t s = samples; s >= 2; s /= 2)  // 8, 4, 2
		if (IsSupported(format, type, s, sampleDepth)) { samples = s; return format; }

for (TextureFormat format : chain)              // last resort: no MSAA
	if (IsSupported(format, type, 0, sampleDepth)) { samples = 0; return format; }
```

* Depth attachments must have the same sample count as colour. `Renderer` creates colour first and then depth with
  `colorBuffer->samples()`, instead of trusting `MultiSampleCount`. The video settings can then show the real count.

#### What `RenderTexture` does with the result

* The constructor calls `GetSupportedFormat`. It keeps `m_requestedFormat` and the actual `m_format`, plus
  `m_requestedSamples` and the actual `m_samples`. `requestedSamples()` returns the asked-for count; `samples()` the
  actual one. `setSamples(s)` returns early when `s == m_requestedSamples`. `Renderer::RenderCameraForward` compares
  `MultiSampleCount` with `requestedSamples()`, not `samples()`, otherwise a lowered sample count would rebuild the frame
  buffers every frame.
* Each distinct fallback (requested format and samples → actual format and samples) is logged once per run, for example
  `RenderTexture: RG11B10F not renderable here, using RGBA16F`. The texture name is not known yet in the constructor
  (`SetName` comes after it).
* `ResourceStatistics` uses the bytes per pixel of the actual format.
* `resize()`, `setSamples()` and `setTextureType()` reuse the resolved format: no new check and no format change
  mid-game, except that `setSamples()` runs the MSAA part again.
* If nothing in the chain works, throw as today, with the whole chain in the message.

#### Default format per target (phase D)

| Target | Asked for | Notes |
|---|---|---|
| Scene colour, main camera | RG11B10F | Replaces `FRAMEBUFFER_TEXTURE_FORMAT` and the Android `#define` (open question 4) |
| Colour resolve, main camera | RG11B10F | Must match the scene colour format for `bgfx::blit` |
| HDR post temporaries | RG11B10F | |
| Bloom and blur chains | RG11B10F, half res | |
| Virtual camera targets | RG11B10F | Same size as RGBA8. A camera can set `ColorFormat = RGBA8` |
| LDR post temporaries | RGBA8 | |
| UI target, `FinalFrameRenderTexture` | RGBA8 | Premultiplied alpha; unchanged |
| Motion-blur history | RG11B10F | Replaces the two RGBA16F buffers |
| Custom id | RGBA8 | Unchanged |
| Shadow maps | Depth32F | Falls back to Depth24, then Depth16 |
| Scene depth | Depth24Stencil8 | Unchanged; already falls back to Depth32FStencil8 |

`Renderer::SceneIsHdr = RenderTexture::IsHdrFormat(<main scene colour>->format())`. `PostProcessContext::SceneIsHdr`
passes it on. An effect such as bloom lowers its threshold below 1 when the scene is LDR, because bright pixels clamp at
1. That clamp is how Android already behaves today, so nothing gets worse.

### 5.11 Bandwidth reference (1080p, before framebuffer compression)

| Target | Bytes per pixel | One full read or write | One pass (read + write) at 60 fps |
|---|---|---|---|
| RGBA16F | 8 | 16.6 MB | ~2.0 GB/s |
| RG11B10F | 4 | 8.3 MB | ~1.0 GB/s |
| RGBA8 | 4 | 8.3 MB | ~1.0 GB/s |
| Half-res RG11B10F | 4 | 2.1 MB | ~0.25 GB/s |

* The biggest cost today is not post: an 8x MSAA RGBA16F scene buffer at 1080p is ~133 MB, and its resolve reads ~8 GB/s
  at 60 fps. `RG11B10F` halves both.
* Expected frame costs after this plan:

| Setup | Full-res post passes | 16-bit full-res traffic |
|---|---|---|
| Today (blur off) | composite | scene read |
| Composite only | composite | none (scene is `RG11B10F`) |
| + bloom | composite + half-res chain | none |
| + motion blur | one HDR pass + composite | one read + one write of `RG11B10F` |

* A 256x256 virtual camera target is 256 KB; its bandwidth does not matter.

---

## 6. Things to check before phase D (scene format switch)

1. **Destination alpha.** `RG11B10F` has no alpha. Search every blend state used while drawing into the scene buffer
   (`BgfxStateManager::SetBlend` modes and any raw `BGFX_STATE_BLEND_*` with `DST_ALPHA` / `INV_DST_ALPHA`) and every
   shader that samples the scene colour's `.a`. The UI backdrop blur samples the scene (`UiLayers::SetScene` in
   `EngineMain.cpp`): check whether it reads alpha. **If anything reads scene alpha, STOP** and report what and where.
2. Open question 4 (Android) answered.
3. **Done 2026-12-18.** Only motion blur reads alpha, and it reads the alpha of its own history (the owner's words:
   "motion blur reads alpha of it's own accumulated scene. It should stay as 16 bit per color. Everything else that doesn't
   need alpha should be changed"). So `MotionBlurEffect` keeps RGBA16F for its history and its accumulate texture, and every
   other colour render target without an alpha need moves to RG11B10F. Not render targets and left alone: the EXR lightmaps
   (`Quake3Bsp.cpp`, source data) and the RGBA8 custom-id buffer.

---

## 7. Phases

Each phase ends with a list for the owner: what changed, and what to look at in which game.

### Phase A: render texture formats (no visible change)

1. Add `RGB10A2` and `RG11B10F` to `TextureFormat`; extend `toBgfxFormat`, `bytesPerPixel`, `isDepthFormat` (unchanged
   set) and add `IsHdrFormat`, `HasAlpha`.
2. Fix `bytesPerPixel(Depth32FStencil8)` to 8 and the duplicated `MIN_ANISOTROPIC` in the header default (`MAG`).
3. Add `buildFlags`, `GetFallbacks` (the table in 5.10), `GetSupportedFormat` with the MSAA loop and the cache.
4. Use it in the constructor; keep `m_requestedFormat`; log fallbacks once; remove the old D24S8 special case (it is now
   the first row of the depth table).
5. Add `requestedSamples()`; switch the two sample-count comparisons in `Renderer::RenderCameraForward`
   (`Renderer.cpp:392-398`) to it. Otherwise callers keep asking for the formats they ask for today.

Check: the game looks the same in every game. On desktop, nothing logs a fallback. Creating an `RGB16F` texture no
longer throws.

### Phase B: `RenderCamera` and the main camera (no visible change)

1. Add `RenderCamera` (5.2). `Renderer` owns `MainCamera`, filled each frame from the static `Camera` (copied values).
2. Move the scene buffers from `Renderer` into the main camera's buffers.
3. `RenderCameraForward` → `RenderView(RenderCamera*)`, reading matrices from the camera. Add `Renderer::CurrentCamera`
   and switch `SetSurfaceShaderUniforms` to it.
4. `RenderLevel` swaps `level->VisibleDrawCommands` into `MainCamera.DrawCommands` for the frame and back at the end
   (5.2). `Level` is not changed in this phase.

Check: identical picture, same bgfx view count (look at the view names in the profiler or RenderDoc), web build builds.

### Phase C: post stack (no visible change with default settings)

1. Add `PostProcessEffect`, `PostProcessStack`, `PostProcessContext`, `RenderTexturePool`.
2. Add `CompositeEffect` with `FxaaEnabled`; it uses the game's `fs_postprocessing` shader with today's uniforms.
3. Move the shared shader code into includes (the answer to question 3); every game's `fs_postprocessing.sc` keeps
   producing the same picture.
4. Add `MotionBlurEffect` from the motion blur block (its two shaders, its history texture as a member, created only when
   active). It is not added to any stack by default, matching today's `blurEnabled = false`.
5. The `Renderer` constructor adds the engine `CompositeEffect` to `MainCamera.PostProcess` (decided 2026-12-18: every
   game uses the same `fs_postprocessing` name today, and the settings code runs before or inside game startup, so the
   composite must exist from the start). A game that wants its own composite subclass replaces it in its startup code.
6. Remove from `Renderer`: the motion blur block and members, `fullscreenShader` use in `RenderLevel`, `FXAAEnabled`.
   Switch `VideoSettingsData` to the composite's `FxaaEnabled`.

Check: identical picture with FXAA off and on. `ResourceStatistics` no longer lists `BlurResultBuffer` and
`BlurAccumulatedBuffer`.

### Phase D: default colour format (visible: precision only)

STOP until section 6 is done.

1. Main scene colour and resolve ask for `RG11B10F`, or `RGB10A2` when `Renderer::PreferLowPrecision` is true (true on
   Android); remove `FRAMEBUFFER_TEXTURE_FORMAT`.
2. Depth is created with the colour's actual sample count.
3. Add `Renderer::SceneIsHdr` and pass it through `PostProcessContext`.
4. Shadow maps use the depth chains (they already ask for `Depth32F`).

Check for the owner: the same look, no new banding in dark gradients. Note the GPU memory drop in `ResourceStatistics`.

### Phase E: visibility per camera (no visible change)

1. Add `IDrawMesh::IsVisibleFrom` and the `StaticMesh` override (5.6).
2. `Level::FinalizeFrame` fills the lists of submitted cameras; each mesh is finalised once; `PreDraw()` for every mesh in
   any list.
3. Per-camera sorting for virtual cameras; viewmodel commands only for `DrawViewmodel` cameras.
4. `LightManager::FinishPointLights` culls against all cameras (5.8).

Check: identical picture with no virtual cameras in the level. Frame time unchanged.

How phase E is built (decided 2026-12-18):
* `RenderCameraManager` arrives here with `Submit`, `GetSubmitted` and `Clear` only; `RenderAll` comes in phase F.
  Whoever submits a camera calls its `UpdateMatrices()` first. `Clear()` runs at the end of `EngineMain::Render`.
* `Level::FinalizeFrame` keeps its main-camera loop exactly as it is (cameras are submitted from `Finalize()`, inside that
  loop). After the loop, and only when `GetSubmitted()` is not empty, a second pass fills each submitted camera's
  `DrawCommands`: commands of meshes the main camera already finalised are reused (found by `Owner` in
  `VisibleDrawCommands.All`), any other visible mesh is finalised once and added to `VissibleRenderList` so it gets
  `PreDraw()`. The main camera keeps borrowing `VisibleDrawCommands` (phase B swap).

### Phase F: camera entity, manager and monitor

1. `RenderCameraManager` (5.5), called from `EngineMain` right before `UiSceneViews::RenderAll()`.
2. `CameraEntity` (5.3, not a map entity), `CameraScreenMesh` and `RenderCameraTestEntity` (5.4).
3. The recursion rule: a camera leaves out screens that show its own picture. (The test entity's own plane is attached to
   it; the rule keeps the camera from drawing it.)
4. No `entities.ent` changes in any game.

Check for the owner: spawn one `RenderCameraTestEntity`. Its plane shows the camera's view; looking away from the plane
stops that camera from rendering (its render count stops; add it to the existing console stats if there is a matching
command, otherwise log it once a second while a debug flag is on).

How phase F is built (decided 2026-12-18):
* **Spawning:** the existing console command `spawn <name>` spawns by registered name. The test entity is registered in
  code as `render_camera_test`; no `entities.ent` changes.
* **Order:** `RenderCameraManager::RenderAll()` runs inside `Renderer::RenderLevel`, after the `PreDraw()` loop and before
  the main camera's `RenderView`. `PreDraw` then has set this frame's textures and `MarkSeen()` calls, and the monitors
  in the main view show this frame's picture.
* **Virtual camera passes:** no MSAA. A depth pre-pass into the camera's own sampled `depthResolveBuffer` (decals read
  depth), then depth, opaque and transparent into `colorBuffer` + `depthBuffer`. Custom id and detail shadows only when
  their flags are set; no `DebugDraw`. With an empty post stack the monitors sample `colorBuffer`; otherwise the stack
  writes an RGBA8 `outputBuffer`.
* **BSP world:** `CQuake3BSP` culled with `Camera::frustum`, used `Camera::finalizedPosition` for the PVS and set the
  static camera's view and projection in `RenderMergedFace`. Those draw-time reads now take `Renderer::CurrentCamera`
  (the static `Camera` when it is null), so the main camera is unchanged and a virtual camera draws the level from its
  own place.
* **Recursion:** `IDrawMesh::ShowsCamera(const RenderCamera*)` (default false); `CameraScreenMesh` returns true for its
  own camera, and `Level::CollectCameraDrawCommands` leaves such meshes out of that camera's lists.
* **Known limit:** particles and ribbons are built once per frame facing the main camera (`ParticleEmitter`,
  `RibbonEmitter`), so in a monitor they face the player's view.
* **Learned while testing (2026-12-18):**
  * The quad of `widgetPlane.glb` shows its front face along the mesh's forward. A screen that keeps the camera's
    rotation is seen from behind, so `CameraScreenMesh` sets `TwoSided` (as `UiTestTerminal` does); without it the
    screen is culled and nothing draws.
  * Off OpenGL a render target's first row is the top of the picture, so the screen reads the camera texture with V
    flipped unless `bgfx::getCaps()->originBottomLeft` (the same flip `UiBilboard.cpp` uses). Checked upright on
    dx11, dx12, vk and gl.
  * `render_camera_test` registers in `LevelObjectFactory::registerDefaults`: a file-local `REGISTER_ENTITY` in the
    static engine library is dropped by the linker when nothing else references the file.

### Phase G: bloom (optional; proves the add-type effect)

1. `BloomEffect` (HDR stage, half-res `RG11B10F` chain, hands `bloomTexture` to the composite; threshold below 1 when
   `SceneIsHdr` is false).
2. The composite shaders sample `bloomTexture` when bloom is active (a uniform flag).

Check for the owner: bloom on and off in one game; no full-res pass is added for bloom (count the views).

### Phase H: post zones (only if open question 5 says yes)

1. `PostProcessZone` (5.9), copying `FmodReverbZone`.

---

## 8. Notes

* **Why `SortDistance` stays on `IDrawCommand`:** the detail-shadow budget (`Renderer::DrawDetailShadows`) and the main
  sort use it, and both are main-camera only. Virtual cameras compute their own distance during their sort.
* **Why the main camera copies `Camera` instead of recomputing:** camera shake, `StupidCameraFix` and the viewmodel
  projection all live in `Camera::Update`. Copying keeps the picture identical.
* **Mirrors and portals later:** a `RenderCamera` subclass whose `UpdateMatrices` reflects the main camera and sets an
  oblique near plane. Nothing in this plan has to change for it.
* **Split screen later:** two main cameras with viewport rectangles.
