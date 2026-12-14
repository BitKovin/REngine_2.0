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
	// Yellow in the first half of the meter, red in the second; fading with the marker.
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
	const NpcMeterTuning& meter = NpcPerceptionTuning::Get().meter;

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
	marker.red = value >= meter.suspect;

	// Nothing to show: no awareness, or the player is already fully detected (or fought).
	if (value <= 0.01f || value >= meter.identify || npc.GetAlert() == NpcAlert::Combat)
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

	const float fade = std::max(NpcPerceptionTuning::Get().hud.fadeTime, 0.001f);
	marker.alpha = std::clamp(1.0f - static_cast<float>(now - track.lastRise) / fade, 0.0f, 1.0f);
	return marker;
}

void NpcAwarenessMarkers::EndFrame(double now)
{
	for (auto it = tracks.begin(); it != tracks.end();)
		it = it->second.stamp == now ? std::next(it) : tracks.erase(it);
}

StatusBanner NpcStatusBanner::Read(const std::string& subject, double now)
{
	StatusBanner banner;

	const CombatCoordinator* director = CombatCoordinator::Get();
	const TargetStatus* status = director != nullptr ? director->StatusOfSubject(subject) : nullptr;
	if (status == nullptr) return banner;

	const NpcStatusTuning& tuning = NpcSituationTuning::Get().status;

	banner.visible = true;
	banner.phase = status->phase;

	switch (status->phase)
	{
	case TargetPhase::Combat:
		banner.timer = status->lostSince < 0.0 ? 1.0f : 1.0f - static_cast<float>(now - status->lostSince) / std::max(tuning.combatHold, 0.001f);
		banner.key = "PLAYER_HUD_STATUS_COMBAT";
		break;

	case TargetPhase::Hunting:
		banner.timer = 1.0f - static_cast<float>(now - std::max(status->since, status->newsAt)) / std::max(tuning.huntTime, 0.001f);
		banner.key = "PLAYER_HUD_STATUS_HUNTED";
		break;
	}

	banner.timer = std::clamp(banner.timer, 0.0f, 1.0f);
	return banner;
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

		// A witness on its way to tell a guard what it saw of this player (14.2): shown for as long as it is on its way, over the NPCs in view.
		const bool witness = npc->IsWitnessAbout(player->Id);
		if (marker.alpha <= 0.0f && witness == false) continue;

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

			if (marker.alpha > 0.0f)
				AddMarker(screen, marker, distance);
			if (witness)
				AddWitness(screen, distance, marker.alpha > 0.0f);
		}
		else if (marker.alpha > 0.0f && distance <= ArrowRange)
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

void UiNpcAwareness::AddWitness(const glm::vec2& screen, float distance, bool besideMarker)
{
	const float scale = std::clamp(18.0f / std::max(distance, 1.0f) + 0.55f, 0.6f, 1.2f);

	auto glyph = std::make_shared<UiText>();
	glyph->text = "!";
	glyph->fontSize = 56.0f * scale;
	glyph->pivot = glm::vec2(0.5f, 1.0f);
	glyph->position = screen + glm::vec2(besideMarker ? 52.0f * scale : 0.0f, 0.0f);
	glyph->color = glm::vec4(0.35f, 0.7f, 1.0f, 1.0f);
	glyph->outlineEnabled = true;
	glyph->outlineColor = glm::vec4(0.0f, 0.0f, 0.0f, 0.9f);
	glyph->outlineWidth = 2.0f;
	AddChild(glyph);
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
