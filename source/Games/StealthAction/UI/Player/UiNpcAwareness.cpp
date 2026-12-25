#include "UiNpcAwareness.h"

#include <Camera.h>
#include <EngineMain.h>
#include <Level.hpp>
#include <Physics.h>
#include <Time.hpp>

#include "../../Entities/Npc/NpcBase.h"
#include "../../Entities/Player/Player.hpp"

#include <algorithm>
#include <cmath>

namespace
{
	constexpr float RedFrom = 0.5f;    // detection at which the marker turns red
	constexpr float FadeTime = 0.6f;   // seconds a marker takes to fade out once the detection stops rising

	// Yellow up to 50%, red above it; fading with the marker.
	glm::vec4 ColorFor(const AwarenessMarker& marker)
	{
		const glm::vec4 yellow(1.0f, 0.82f, 0.12f, 1.0f);
		const glm::vec4 red(0.95f, 0.1f, 0.08f, 1.0f);

		glm::vec4 color = marker.red ? red : yellow;
		color.a = marker.alpha;
		return color;
	}
}

AwarenessMarker NpcAwarenessMarkers::Read(const NpcBase& npc, const std::string& subject, double now)
{
	float value = 0.0f;
	std::vector<NpcBase::AwarenessReading> readings;
	npc.GetAwareness(readings);
	for (const NpcBase::AwarenessReading& reading : readings)
	{
		if (reading.subject == subject)
			value = std::max(value, reading.value);
	}

	AwarenessMarker marker;
	marker.value = value;
	marker.red = value >= RedFrom;

	// Nothing to show: no detection, or the player is already fully detected (or fought).
	if (value <= 0.01f || value >= 1.0f || npc.WantsToAttackTarget())
	{
		tracks.erase(npc.Id);
		return marker;
	}

	const auto found = tracks.find(npc.Id);
	Track& track = tracks[npc.Id];
	if (found != tracks.end() && value > track.value)
		track.lastRise = now;

	track.value = value;
	track.stamp = now;

	marker.alpha = std::clamp(1.0f - static_cast<float>(now - track.lastRise) / FadeTime, 0.0f, 1.0f);
	return marker;
}

void NpcAwarenessMarkers::EndFrame(double now)
{
	for (auto it = tracks.begin(); it != tracks.end();)
		it = it->second.stamp == now ? std::next(it) : tracks.erase(it);
}

bool NpcStatusBanner::InCombat(const std::string& playerId)
{
	if (Level::Current == nullptr) return false;

	for (LevelObject* object : Level::Current->LevelObjects)
	{
		const NpcBase* npc = dynamic_cast<const NpcBase*>(object);
		if (npc != nullptr && npc->ShowsAwareness() && npc->WantsToAttackTarget() && npc->GetTargetId() == playerId)
			return true;
	}

	return false;
}

void UiNpcAwareness::Refresh(Player* player)
{
	ClearChildren();

	if (player == nullptr || Level::Current == nullptr) return;

	const double now = Time::GameTime;

	const glm::vec2 viewport = EngineMain::Viewport.GetSize();
	const glm::mat4 viewProjection = Camera::projection * Camera::view;
	const glm::vec3 cameraPosition = Camera::position;

	for (LevelObject* object : Level::Current->LevelObjects)
	{
		const NpcBase* npc = dynamic_cast<const NpcBase*>(object);
		if (npc == nullptr || npc->ShowsAwareness() == false) continue;

		const AwarenessMarker marker = markers.Read(*npc, player->Id, now);
		if (marker.alpha <= 0.0f) continue;

		const glm::vec3 head = npc->GetAwarenessAnchor() + glm::vec3(0.0f, 0.45f, 0.0f);
		const float distance = glm::distance(head, cameraPosition);

		const glm::vec4 clip = viewProjection * glm::vec4(head, 1.0f);
		const bool inFront = clip.w > 0.05f;
		const glm::vec2 ndc = inFront ? glm::vec2(clip.x, clip.y) / clip.w : glm::vec2(0.0f);

		if (inFront && std::abs(ndc.x) <= 0.97f && std::abs(ndc.y) <= 0.97f)
		{
			// On the screen: shown over NPCs that can be seen, not through walls.
			if (Physics::LineTrace(cameraPosition, head, BodyType::World).hasHit) continue;

			const glm::vec2 screen((ndc.x * 0.5f + 0.5f) * viewport.x, (0.5f - ndc.y * 0.5f) * viewport.y);

			AddMarker(screen, marker, distance);
		}
		else if (distance <= ArrowRange)
		{
			// Off the screen: an arrow at the edge toward it (behind the camera the direction flips).
			glm::vec2 direction = inFront ? ndc : -glm::vec2(clip.x, clip.y);
			if (glm::length(direction) < 0.0001f)
				direction = glm::vec2(0.0f, -1.0f);

			AddArrow(viewport, glm::normalize(glm::vec2(direction.x, -direction.y)), marker);
		}
	}

	markers.EndFrame(now);
}

void UiNpcAwareness::AddMarker(const glm::vec2& screen, const AwarenessMarker& marker, float distance)
{
	const glm::vec4 color = ColorFor(marker);

	// Smaller with distance, never unreadable.
	const float scale = std::clamp(18.0f / std::max(distance, 1.0f) + 0.55f, 0.6f, 1.2f);

	auto glyph = std::make_shared<UiText>();
	glyph->text = marker.red ? "!" : "?";
	glyph->fontSize = 72.0f * scale;
	glyph->pivot = glm::vec2(0.5f, 1.0f);
	glyph->position = screen;
	glyph->color = color;
	glyph->outlineEnabled = true;
	glyph->outlineColor = glm::vec4(0.0f, 0.0f, 0.0f, 0.9f * marker.alpha);
	glyph->outlineWidth = 2.0f;
	AddChild(glyph);

	const float barWidth = 54.0f * scale;
	const float barHeight = 6.0f * scale;

	auto barBackground = std::make_shared<UiImage>();
	barBackground->size = glm::vec2(barWidth, barHeight);
	barBackground->pivot = glm::vec2(0.5f, 0.0f);
	barBackground->position = screen + glm::vec2(0.0f, 4.0f);
	barBackground->color = glm::vec4(0.0f, 0.0f, 0.0f, 0.55f * marker.alpha);
	AddChild(barBackground);

	auto barFill = std::make_shared<UiImage>();
	barFill->size = glm::vec2(barWidth * std::clamp(marker.value, 0.0f, 1.0f), barHeight);
	barFill->pivot = glm::vec2(0.0f, 0.0f);
	barFill->position = screen + glm::vec2(-barWidth * 0.5f, 4.0f);
	barFill->color = color;
	AddChild(barFill);
}

void UiNpcAwareness::AddArrow(const glm::vec2& viewport, const glm::vec2& direction, const AwarenessMarker& marker)
{
	const glm::vec2 half = viewport * 0.5f - glm::vec2(ArrowMargin);
	const float reachX = std::abs(direction.x) > 0.0001f ? half.x / std::abs(direction.x) : 1.0e9f;
	const float reachY = std::abs(direction.y) > 0.0001f ? half.y / std::abs(direction.y) : 1.0e9f;
	const glm::vec2 position = viewport * 0.5f + direction * std::min(reachX, reachY);

	auto arrow = std::make_shared<UiImage>();
	arrow->ImagePath = "GameData/textures/ui/hud/awareness_arrow.png";
	arrow->size = glm::vec2(56.0f);
	arrow->pivot = glm::vec2(0.5f);
	arrow->position = position;
	arrow->rotation = glm::degrees(std::atan2(direction.x, -direction.y)); // 0 = up, clockwise on a y-down screen
	arrow->color = ColorFor(marker);
	AddChild(arrow);
}
