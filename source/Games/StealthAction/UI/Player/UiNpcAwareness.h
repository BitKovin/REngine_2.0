#pragma once

// What NPCs know of the player, on the HUD: over a visible NPC whose detection of this player is rising a "?" in yellow (up
// to 50%) that turns into a red "!" above it, with the detection itself as a thin bar under it; for NPCs off the screen
// within 30 m an arrow at the screen edge in the same colour. Detection that holds or falls fades its marker out, and an NPC
// that has detected the player fully, or fights it, has none.
//
// A civilian who will tell a guard about the player has a blue "!", over the NPCs on the screen only. While he tells him a bar
// under it fills up: when it is full the guard knows (NpcBase::IsWitnessAgainst).

#include <UI/UiCanvas.hpp>
#include <UI/UiImage.hpp>
#include <UI/UiText.hpp>

#include <map>
#include <string>

class NpcBase;
class Player;

// What one NPC's marker shows now.
struct AwarenessMarker
{
	float alpha = 0.0f;   // 0 = no marker
	float value = 0.0f;   // the detection, 0..1
	bool red = false;     // above 50%
};

// Decides which markers show: only the meters that are rising, fading out once they stop. Keeps the last value and the last
// rise of each NPC, so it has to be read every frame.
class NpcAwarenessMarkers
{
public:

	// The marker of `npc` for `subject` at game time `now`.
	AwarenessMarker Read(const NpcBase& npc, const std::string& subject, double now);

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

// The banner over the HUD: shown while NPCs fight or hunt the player.
struct NpcStatusBanner
{
	const char* textKey = "";     // localisation key, empty = nobody is after him
	bool isCombat = false;
	float timeLeft = 0.0f;        // 1..0, until they give up the fight or the hunt

	static NpcStatusBanner Read(const std::string& playerId);

private:

	static bool InCombat(const std::string& playerId);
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
	void AddWitness(const glm::vec2& screen, float tellingProgress, float distance);
	void AddGlyph(const glm::vec2& screen, const char* text, float size, const glm::vec4& color);
	void AddBar(const glm::vec2& screen, float value, float scale, const glm::vec4& color);
	void AddArrow(const glm::vec2& viewport, const glm::vec2& direction, const AwarenessMarker& marker);
};
