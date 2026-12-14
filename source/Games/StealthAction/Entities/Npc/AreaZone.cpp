#include "AreaZone.h"

#include "NpcBase.h"

#include <LevelObjectFactory.h>
#include <MapData.h>
#include <Navigation/NavGrid.h>
#include <Physics.h>

#include <algorithm>
#include <sstream>

namespace
{
	// How far the way out is looked for.
	constexpr float ExitSearchRadius = 60.0f;

	// The height above a floor point that is tested against a zone: the zones are volumes, a floor point is on their lower face.
	constexpr float FloorTestHeight = 0.9f;
}

AreaZone::AreaZone()
{
	ClassName = "area_zone";
	DefaultBrushGroup = BodyType::Area3;
	SaveGame = false;
}

AreaZone::~AreaZone()
{
	zones.erase(std::remove(zones.begin(), zones.end(), this), zones.end());
}

void AreaZone::FromData(EntityData data)
{
	AreaBase::FromData(data);

	const std::string name = data.GetPropertyString("type", "public");
	type = name == "hostile" ? AreaZoneType::Hostile : (name == "restricted" ? AreaZoneType::Restricted : AreaZoneType::Public);

	std::istringstream words(data.GetPropertyString("allow"));
	for (std::string word; words >> word;)
		allowed.push_back(word);

	std::istringstream owners(data.GetPropertyString("factions"));
	for (std::string word; owners >> word;)
		factions.push_back(word);

	std::istringstream list(data.GetPropertyString("access"));
	for (std::string word; list >> word;)
		access.push_back(word);
}

void AreaZone::Start()
{
	AreaBase::Start();

	if (std::find(zones.begin(), zones.end(), this) == zones.end())
		zones.push_back(this);
}

bool AreaZone::Allows(const std::string& crime) const
{
	return std::find(allowed.begin(), allowed.end(), crime) != allowed.end();
}

bool AreaZone::AppliesTo(const std::string& faction) const
{
	return factions.empty() || std::find(factions.begin(), factions.end(), faction) != factions.end();
}

bool AreaZone::Admits(const NpcBase& who) const
{
	const std::vector<std::string>& zones = who.AccessZones();
	if (Name.empty() == false && std::find(zones.begin(), zones.end(), Name) != zones.end()) return true;

	return std::any_of(access.begin(), access.end(), [&](const std::string& token)
		{ return token == who.GetFractionTag() || token == who.Name; });
}

bool AreaZone::Contains(const glm::vec3& point) const
{
	for (const Physics::HitResult& hit : Physics::PointTrace(point, BodyType::Area3))
	{
		if (hit.entity == this) return true;
	}
	return false;
}

const AreaZone* AreaZone::At(const glm::vec3& point, const std::string& faction)
{
	const AreaZone* best = nullptr;

	for (const Physics::HitResult& hit : Physics::PointTrace(point, BodyType::Area3))
	{
		const AreaZone* zone = dynamic_cast<const AreaZone*>(hit.entity);
		if (zone == nullptr || (faction.empty() == false && zone->AppliesTo(faction) == false)) continue;
		if (best == nullptr || zone->type > best->type)
			best = zone;
	}

	return best;
}

const AreaZone* AreaZone::Find(const std::string& name)
{
	if (name.empty()) return nullptr;

	for (const AreaZone* zone : zones)
	{
		if (zone->Name == name)
			return zone;
	}
	return nullptr;
}

glm::vec3 AreaZone::ExitPoint(const glm::vec3& from) const
{
	if (NavGrid::IsReady() == false) return from;

	std::vector<int> cells;
	NavGrid::CellsInRadius(from, ExitSearchRadius, cells, 3.0f);

	float bestDistance = 1.0e9f;
	glm::vec3 best = from;

	for (int index : cells)
	{
		const glm::vec3& floor = NavGrid::GetCell(index).floor;
		const float distance = glm::length(glm::vec2(floor.x - from.x, floor.z - from.z));

		if (distance < bestDistance && Contains(floor + glm::vec3(0.0f, FloorTestHeight, 0.0f)) == false)
		{
			bestDistance = distance;
			best = floor;
		}
	}

	return best;
}

REGISTER_ENTITY(AreaZone, "area_zone")
