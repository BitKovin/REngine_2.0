#include "SafeRoom.h"

#include <LevelObjectFactory.h>
#include <MapData.h>
#include <Navigation/NavGrid.h>

#include <algorithm>

SafeRoom::SafeRoom()
{
	ClassName = "safe_room";
}

SafeRoom::~SafeRoom()
{
	rooms.erase(std::remove(rooms.begin(), rooms.end(), this), rooms.end());
}

void SafeRoom::FromData(EntityData data)
{
	Entity::FromData(data);

	zone = data.GetPropertyString("zone");
}

void SafeRoom::Start()
{
	Entity::Start();

	if (std::find(rooms.begin(), rooms.end(), this) == rooms.end())
		rooms.push_back(this);
}

glm::vec3 SafeRoom::StandingPlace() const
{
	if (NavGrid::IsReady())
	{
		const int cell = NavGrid::FindCell(Position, 3.0f);
		if (cell >= 0)
			return NavGrid::GetCell(cell).floor;
	}

	return Position;
}

REGISTER_ENTITY(SafeRoom, "safe_room")
