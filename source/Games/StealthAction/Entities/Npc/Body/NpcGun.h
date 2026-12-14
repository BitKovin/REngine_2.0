#pragma once

// One NPC's gun (NPC_AI_DESIGN.md §17.5, §17.7): the magazine, the reload window, and the shot itself (a bullet that is aimed to
// hit or to land beside the aim point). Who may aim to hit and when is the fight's business; this is what the fight skill
// fires with.

#include "../NpcTuning.h"

#include <Helpers/JsonHelper.hpp>
#include <Helpers/StringHelper.h> // the global `json` alias

#include <MathHelper.hpp>

class NpcBase;

class NpcGun
{
public:

	// Once per update. `engaged`: the NPC is in a fight (an idle magazine refills by itself after a while). True when a reload
	// began this update (the caller says so aloud).
	bool Tick(const NpcGunTuning& tuning, bool engaged, double now);

	bool Reloading() const { return reloading; }
	double ReloadEnds() const { return reloadEnd; }
	int Magazine() const { return magazine; }

	// Loaded and not being reloaded.
	bool CanFire() const { return reloading == false && magazine > 0; }

	// Fires one bullet at `aimPoint`: scattered a little when it is to hit, off to one side when it is to miss.
	void Fire(NpcBase& npc, const NpcGunTuning& tuning, const vec3& aimPoint, bool hit);

	// The magazine and the reload that is under way, as ages (they hold whatever the game time is after a load).
	json Serialize(double now) const;
	void Deserialize(const json& data, double now);

private:

	int magazine = -1;       // -1 until the first update fills it
	bool reloading = false;
	double reloadEnd = 0.0;
	double lastEngaged = -1.0e9;

	static vec3 MissOffset(const NpcGunTuning& tuning, const vec3& from, const vec3& aimPoint);
};
