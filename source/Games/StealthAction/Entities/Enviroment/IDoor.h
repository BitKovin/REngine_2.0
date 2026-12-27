#pragma once

#include <glm.h>

// A door that NPCs open when it is in their way (NpcBase::UpdateDoorUpdate).
class IDoor
{
public:

	virtual bool IsDoorOpen() const = 0;

	// Opens away from the requester.
	virtual void OpenFromPosition(vec3 requesterPosition) = 0;

};
