#pragma once

// A room a VIP is taken to when there is a threat (NPC_AI_DESIGN.md §14.3). Map entity "safe_room" (a point put in the room the
// designer means: where the VIP stands when it is there). The Escort situation picks the one whose way avoids the threat.
// Keyvalue `zone`: the name of an area_zone; a room with one is for the VIPs standing in that zone only (none: any VIP).

#include <Entity.h>

#include <string>
#include <vector>

class SafeRoom : public Entity
{
public:

	SafeRoom();
	~SafeRoom();

	void FromData(EntityData data) override;
	void Start() override;

	// Every safe room of the level.
	static const std::vector<SafeRoom*>& All() { return rooms; }

	// Where the VIP stands: the floor under the point on the navigation grid (the point itself when there is none).
	glm::vec3 StandingPlace() const;

	// The zone it belongs to ("" for none).
	const std::string& Zone() const { return zone; }

private:

	std::string zone;

	static inline std::vector<SafeRoom*> rooms;
};
