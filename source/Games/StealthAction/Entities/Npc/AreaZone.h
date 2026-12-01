#pragma once

// A region of the level that says what a stranger in it is (NPC_AI_DESIGN.md §15.3). Map brush entity "area_zone", keyvalues:
//   type      public (strangers are fine), restricted (a stranger trespasses: warn, escort, then attack) or hostile (a stranger is a threat)
//   allow     crimes that are no crime here, separated by spaces ("brandish assault"): the same act is fine in one zone and a crime in another
//   access    who is let in without a word (15.3, 16.1): factions, roles (profile ids) and names of NPCs, separated by spaces; the map key
//             `access` of an NPC names the zones it may enter. Somebody with a stranger's face is none of these.
//   targetname  a named zone is also the area of the events inside it: what happens there keeps its whole area on alert (6.4)
// The zone is its brush; the NPCs ask what zone a point is in (the observer's own position is not what they ask).

#include <Entities/Brushes/AreaBase.hpp>

class Npc;

#include <string>
#include <vector>

enum class AreaZoneType : int
{
	Public,
	Restricted,
	Hostile
};

class AreaZone : public AreaBase
{
public:

	AreaZone();
	~AreaZone();

	void FromData(EntityData data) override;
	void Start() override;

	// Every zone of the level.
	static const std::vector<AreaZone*>& All() { return zones; }

	// The zone a point is in; the most restrictive one when several overlap, null when it is in none.
	static const AreaZone* At(const glm::vec3& point);

	// The named zone, or null.
	static const AreaZone* Find(const std::string& name);

	AreaZoneType Type() const { return type; }

	// Whether the act (a crime of GameData/ai/factions.json) is no crime in this zone.
	bool Allows(const std::string& crime) const;

	// Whether this person (an NPC, whose face somebody may wear) is let into the zone: by faction, by role, by name, or because its own map
	// key says so.
	bool Admits(const Npc& who) const;

	bool Contains(const glm::vec3& point) const;

	// The way out of the zone from a point in it: the nearest floor on the navigation grid that is outside it (the point itself when
	// there is none within reach).
	glm::vec3 ExitPoint(const glm::vec3& from) const;

private:

	static inline std::vector<AreaZone*> zones;

	AreaZoneType type = AreaZoneType::Public;
	std::vector<std::string> allowed;
	std::vector<std::string> access;
};
