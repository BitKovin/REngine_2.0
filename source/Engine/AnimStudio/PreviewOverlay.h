#pragma once

#include <memory>
#include <string>
#include <vector>

#include "../glm.h"
#include "PreviewScene.h"

// The flat layer over the preview's picture: smooth lines, soft fills, dots and short labels, all in screen pixels.
// It has its own font and draw list, so the debug UI of a game does not matter to it.

namespace AnimStudio
{
	// Colours are (r, g, b, a), 0..1.
	namespace Paint
	{
		const glm::vec4 Accent(0.29f, 0.54f, 0.96f, 1.0f);   // what is selected
		const glm::vec4 Calm(0.72f, 0.82f, 0.94f, 1.0f);     // parts that are not
		const glm::vec4 Joint(1.0f, 0.62f, 0.24f, 1.0f);     // the limits of a joint
		const glm::vec4 Hover(1.0f, 0.83f, 0.36f, 1.0f);
		const glm::vec4 Light(0.96f, 0.97f, 0.99f, 1.0f);
		const glm::vec4 Dark(0.07f, 0.08f, 0.10f, 0.85f);
		const glm::vec4 Alarm(0.97f, 0.33f, 0.27f, 1.0f);

		inline glm::vec4 Faded(const glm::vec4& color, float part)
		{
			return glm::vec4(color.r, color.g, color.b, color.a * part);
		}
	}

	class PreviewOverlay
	{
	public:

		PreviewOverlay();
		~PreviewOverlay();

		// Starts a new picture. What is drawn after it shows until the next Begin.
		void Begin(const PreviewCamera& camera);

		// Lines and dots grow with the picture; at 1080 lines and below a unit is a pixel.
		float Unit() const { return unit; }

		void Triangle(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c, const glm::vec4& color);   // hard edges: triangles side by side show no seam
		void Line(const glm::vec2& a, const glm::vec2& b, const glm::vec4& color, float width);
		void Path(const std::vector<glm::vec2>& points, const glm::vec4& color, float width, bool closed = false);
		void Dot(const glm::vec2& at, float radius, const glm::vec4& color);
		void Handle(const glm::vec2& at, float radius, const glm::vec4& color);   // a dot with a dark rim
		void Arrow(const glm::vec2& from, const glm::vec2& to, const glm::vec4& color, float width);

		// Text on a dark plate, to the lower right of the point and always inside the picture.
		void Label(const glm::vec2& at, const std::string& text);
		void Name(const glm::vec2& at, const std::string& text);       // centred below a point, without a plate

		// Puts the picture on the screen; the last step of the frame calls it.
		void Render();

	private:

		struct Drawing;
		std::unique_ptr<Drawing> drawing;
		float unit = 1.0f;
		glm::vec2 screen = glm::vec2(0.0f);
	};

	// Shows the scene as it was drawn, without the look a game puts over its picture, and the overlay on top of it. The
	// scene is drawn at twice the size and scaled down, which smooths its edges.
	void UsePlainPicture(PreviewOverlay& overlay);
}
