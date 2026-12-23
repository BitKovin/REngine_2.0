#include "PreviewOverlay.h"

#include <algorithm>
#include <cmath>

#include <bgfx/bgfx.h>

#include "../BgfxStateManager.h"
#include "../EngineMain.h"
#include "../FileSystem/FileSystem.h"
#include "../Renderer/Abstractions/ViewIdManager.h"
#include "../Renderer/PostProcess/CompositeEffect.h"
#include "../Renderer/PostProcess/PostProcessStack.h"
#include "../Renderer/Renderer.h"
#include "../ShaderManager.h"
#include "../imgui/imgui.h"
#include "../imgui/imgui_internal.h"
#include "../imgui/imgui_impl_bgfx.h"

namespace AnimStudio
{
	namespace
	{
		constexpr float TextSize = 17.0f;

		ImVec2 Point(const glm::vec2& value)
		{
			return ImVec2(value.x, value.y);
		}

		ImU32 Color(const glm::vec4& value)
		{
			return ImGui::ColorConvertFloat4ToU32(ImVec4(value.r, value.g, value.b, value.a));
		}

		// The last pass of the preview. It stands in for the game's own composite.
		class PlainComposite : public CompositeEffect
		{
		public:

			PreviewOverlay* overlay = nullptr;

			void Init() override
			{
				shader = ShaderManager::GetShaderProgram("vs_fullscreen", "fs_copy");
			}

			void Render(PostProcessContext& context) override
			{
				ViewIdManager::GiveNextId();
				bgfx::setViewRect(ViewIdManager::GetCurrentId(), 0, 0, static_cast<uint16_t>(context.OutputSize.x), static_cast<uint16_t>(context.OutputSize.y));
				bgfx::setViewFrameBuffer(ViewIdManager::GetCurrentId(), context.Output);

				shader->UseProgram();
				shader->SetTexture("screenTexture", context.Source->textureHandle());

				BgfxStateManager::Reset();
				BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
				BgfxStateManager::Apply();
				context.DrawFullscreen(shader);

				if (overlay) overlay->Render();
			}
		};
	}

	struct PreviewOverlay::Drawing
	{
		ImFontAtlas atlas;
		ImFont* font = nullptr;
		bgfx::TextureHandle texture = BGFX_INVALID_HANDLE;
		ImDrawListSharedData shared;
		std::unique_ptr<ImDrawList> list;
	};

	PreviewOverlay::PreviewOverlay() : drawing(std::make_unique<Drawing>())
	{
		const std::string file = "GameData/fonts/NotoSans.ttf";
		const auto bytes = FileSystemEngine::ReadFileBinary(file);

		if (bytes.empty() == false)
		{
			void* copy = IM_ALLOC(bytes.size());   // the atlas frees it
			memcpy(copy, bytes.data(), bytes.size());

			ImFontConfig config;
			config.OversampleH = 2;
			config.OversampleV = 2;
			drawing->font = drawing->atlas.AddFontFromMemoryTTF(copy, static_cast<int>(bytes.size()), TextSize * 2.0f, &config);
		}
		if (drawing->font == nullptr)
			drawing->font = drawing->atlas.AddFontDefault();

		unsigned char* pixels = nullptr;
		int width = 0, height = 0;
		drawing->atlas.GetTexDataAsRGBA32(&pixels, &width, &height);
		drawing->texture = bgfx::createTexture2D(static_cast<uint16_t>(width), static_cast<uint16_t>(height), false, 1,
			bgfx::TextureFormat::RGBA8, 0, bgfx::copy(pixels, static_cast<uint32_t>(width * height * 4)));
		drawing->atlas.SetTexID(static_cast<ImTextureID>(drawing->texture.idx));

		ImDrawListSharedData& shared = drawing->shared;
		shared.TexUvWhitePixel = drawing->atlas.TexUvWhitePixel;
		shared.TexUvLines = drawing->atlas.TexUvLines;
		shared.Font = drawing->font;
		shared.FontSize = TextSize;
		shared.InitialFringeScale = 1.0f;
		shared.CurveTessellationTol = 1.0f;
		shared.SetCircleTessellationMaxError(0.15f);
		shared.InitialFlags = ImDrawListFlags_AntiAliasedLines | ImDrawListFlags_AntiAliasedFill;

		drawing->list = std::make_unique<ImDrawList>(&shared);
	}

	PreviewOverlay::~PreviewOverlay()
	{
		if (bgfx::isValid(drawing->texture))
			bgfx::destroy(drawing->texture);
	}

	void PreviewOverlay::Begin(const PreviewCamera& camera)
	{
		screen = PreviewCamera::ScreenSize();
		unit = std::max(1.0f, screen.y / 1080.0f);

		drawing->shared.ClipRectFullscreen = ImVec4(0.0f, 0.0f, screen.x, screen.y);
		drawing->list->_ResetForNewFrame();
		drawing->list->PushTextureID(drawing->atlas.TexID);
		drawing->list->PushClipRect(ImVec2(0.0f, 0.0f), ImVec2(screen.x, screen.y));
	}

	void PreviewOverlay::Triangle(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c, const glm::vec4& color)
	{
		ImDrawList& list = *drawing->list;
		const ImVec2 uv = drawing->shared.TexUvWhitePixel;
		const ImU32 packed = Color(color);

		list.PrimReserve(3, 3);
		list.PrimVtx(Point(a), uv, packed);
		list.PrimVtx(Point(b), uv, packed);
		list.PrimVtx(Point(c), uv, packed);
	}

	void PreviewOverlay::Line(const glm::vec2& a, const glm::vec2& b, const glm::vec4& color, float width)
	{
		Path({ a, b }, color, width);
	}

	void PreviewOverlay::Path(const std::vector<glm::vec2>& points, const glm::vec4& color, float width, bool closed)
	{
		// Points that nearly coincide give a line odd corners.
		std::vector<ImVec2> kept;
		for (const glm::vec2& point : points)
			if (kept.empty() || std::hypot(kept.back().x - point.x, kept.back().y - point.y) > 0.75f)
				kept.push_back(Point(point));

		if (kept.size() < 2) return;
		drawing->list->AddPolyline(kept.data(), static_cast<int>(kept.size()), Color(color), closed ? ImDrawFlags_Closed : 0, width * unit);
	}

	void PreviewOverlay::Dot(const glm::vec2& at, float radius, const glm::vec4& color)
	{
		drawing->list->AddCircleFilled(Point(at), radius * unit, Color(color));
	}

	void PreviewOverlay::Handle(const glm::vec2& at, float radius, const glm::vec4& color)
	{
		Dot(at, radius + 1.8f, Paint::Faded(Paint::Dark, color.a));
		Dot(at, radius, color);
	}

	void PreviewOverlay::Arrow(const glm::vec2& from, const glm::vec2& to, const glm::vec4& color, float width)
	{
		const glm::vec2 way = to - from;
		const float length = glm::length(way);
		if (length < 1.0f) return;

		const glm::vec2 ahead = way / length;
		const glm::vec2 side(-ahead.y, ahead.x);
		const float head = std::min(length * 0.6f, (width * 3.0f + 5.0f) * unit);
		const float half = head * 0.42f;
		const glm::vec2 neck = to - ahead * head;

		const auto tip = [&](float grow, const glm::vec4& paint)
		{
			const glm::vec2 a = to + ahead * grow * 1.8f, b = neck - ahead * grow - side * (half + grow * 1.6f), c = neck - ahead * grow + side * (half + grow * 1.6f);
			drawing->list->AddTriangleFilled(Point(a), Point(c), Point(b), Color(paint));
		};

		const glm::vec4 rim = Paint::Faded(Paint::Dark, color.a * 0.8f);
		Line(from, neck, rim, width + 2.4f);
		tip(1.3f * unit, rim);
		Line(from, neck + ahead * 1.0f, color, width);
		tip(0.0f, color);
	}

	void PreviewOverlay::Label(const glm::vec2& at, const std::string& text)
	{
		if (text.empty()) return;

		const float size = TextSize * unit;
		const ImVec2 measured = drawing->font->CalcTextSizeA(size, 10000.0f, 0.0f, text.c_str());
		const glm::vec2 pad = glm::vec2(8.0f, 3.0f) * unit;
		const glm::vec2 plate = glm::vec2(measured.x, measured.y) + pad * 2.0f;

		glm::vec2 corner = at + glm::vec2(16.0f, 14.0f) * unit;
		if (corner.x + plate.x > screen.x - 6.0f) corner.x = at.x - plate.x - 12.0f * unit;
		if (corner.y + plate.y > screen.y - 6.0f) corner.y = at.y - plate.y - 12.0f * unit;
		corner = glm::round(glm::max(corner, glm::vec2(6.0f)));

		drawing->list->AddRectFilled(Point(corner), Point(corner + plate), Color(glm::vec4(0.075f, 0.082f, 0.10f, 0.92f)), 5.0f * unit);
		drawing->list->AddText(drawing->font, size, Point(corner + pad), Color(Paint::Light), text.c_str());
	}

	void PreviewOverlay::Name(const glm::vec2& at, const std::string& text)
	{
		const float size = TextSize * unit;
		const float wide = drawing->font->CalcTextSizeA(size, 10000.0f, 0.0f, text.c_str()).x;
		const glm::vec2 corner = glm::round(glm::vec2(std::clamp(at.x - wide * 0.5f, 6.0f, std::max(6.0f, screen.x - wide - 6.0f)), std::min(at.y, screen.y - size - 6.0f)));
		drawing->list->AddText(drawing->font, size, Point(corner), Color(Paint::Light), text.c_str());
	}

	void PreviewOverlay::Render()
	{
		if (drawing->list->VtxBuffer.empty()) return;

		ImDrawData data;
		data.Valid = true;
		data.DisplayPos = ImVec2(0.0f, 0.0f);
		data.DisplaySize = ImVec2(screen.x, screen.y);
		data.FramebufferScale = ImVec2(1.0f, 1.0f);
		data.CmdLists.push_back(drawing->list.get());
		data.CmdListsCount = 1;
		data.TotalVtxCount = drawing->list->VtxBuffer.Size;
		data.TotalIdxCount = drawing->list->IdxBuffer.Size;

		ImGui_Implbgfx_RenderDrawLists(&data);
	}

	void UsePlainPicture(PreviewOverlay& overlay)
	{
		Renderer* renderer = EngineMain::MainInstance->MainRenderer;

		PostProcessStack& stack = renderer->MainCamera.PostProcess;
		stack.Effects.clear();
		stack.Add<PlainComposite>()->overlay = &overlay;

		renderer->ResolutionScale = 2.0f;
	}
}
