#pragma once

#include "InvestigationBase.h"
#include "../Panic/PanicCrowd.h"

// Tells NPCs that something happened, so that they look into it.
class NpcAlert
{
public:
	// Main thread only (Update, LateUpdate), because it changes the NPCs.
	//   place         where they go
	//   from, radius  who hears it. Every wall makes it quieter.
	static void Send(InvestigationReason reason, const vec3& place, const std::string& causer, const vec3& from, float radius);

	// Civilians who hear it panic, guards don't care. For the shots of guards.
	static void Scare(const Danger& danger, const vec3& from, float radius);
};
