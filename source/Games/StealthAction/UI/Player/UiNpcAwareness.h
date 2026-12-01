#pragma once

// What NPCs know of the player, on the HUD (NPC_AI_DESIGN.md §18.1): over a visible NPC whose awareness meter for this
// player is rising a "?" in yellow (the first half of the meter) that turns into a red "!" in the second half, with the
// meter itself as a thin bar under it; for NPCs off the screen within 30 m an arrow at the screen edge in the same colour.
// A meter that holds or falls fades its marker out, and one that is full (or an NPC in combat) has none: the guards that
// have seen the player already are not shown. The numbers shown are the meters themselves. A witness that is running to tell
// a guard what it saw of the player has a blue "!" over its head until it has told it (on the screen only, no arrow).

#include <UI/UiCanvas.hpp>
#include <UI/UiImage.hpp>
#include <UI/UiText.hpp>

#include <map>
#include <string>

class Npc;
class Player;

// What one NPC's marker shows now.
struct AwarenessMarker
{
	float alpha = 0.0f;   // 0 = no marker
	float value = 0.0f;   // the meter
	bool red = false;     // second half of the meter
};

// Decides which markers show: only the meters that are rising, fading out once they stop. Keeps the last value and the last
// rise of each NPC, so it has to be read every frame.
class NpcAwarenessMarkers
{
public:

	// The marker of `npc` for `subject` at game time `now`.
	AwarenessMarker Read(const Npc& npc, const std::string& subject, double now);

	// After the frame: forgets the NPCs that were not read in it.
	void EndFrame(double now);

private:

	struct Track
	{
		float value = 0.0f;
		double lastRise = -1.0e9;
		double stamp = 0.0;
	};

	std::map<std::string, Track> tracks;  // by NPC id
};

class UiNpcAwareness : public UiCanvas
{
public:

	// Rebuilds the markers for this frame (main thread, after the NPCs' LateUpdate).
	void Refresh(Player* player);

private:

	NpcAwarenessMarkers markers;

	static constexpr float ArrowRange = 30.0f;
	static constexpr float ArrowMargin = 70.0f;

	void AddMarker(const glm::vec2& screen, const AwarenessMarker& marker, float distance);
	void AddWitness(const glm::vec2& screen, float distance, bool besideMarker);
	void AddArrow(const glm::vec2& viewport, const glm::vec2& direction, const AwarenessMarker& marker);
};
