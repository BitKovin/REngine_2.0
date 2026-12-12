#include "NpcGun.h"

#include "../../NpcBase.h"

#include <RandomHelper.h>

#include <algorithm>

bool NpcGun::Tick(const NpcGunTuning& tuning, bool engaged, double now)
{
	if (magazine < 0)
		magazine = tuning.magazineSize;

	if (engaged)
		lastEngaged = now;

	if (reloading && now >= reloadEnd)
	{
		reloading = false;
		magazine = tuning.magazineSize;
	}
	else if (reloading == false && magazine <= 0)
	{
		reloading = true;
		reloadEnd = now + tuning.reloadTime;
		return true;
	}
	else if (engaged == false && reloading == false && magazine < tuning.magazineSize && now - lastEngaged > tuning.idleRefillDelay)
	{
		magazine = tuning.magazineSize;
	}

	return false;
}

// A miss lands beside the target, not through it: sideways first, a little up or down.
vec3 NpcGun::MissOffset(const NpcGunTuning& tuning, const vec3& from, const vec3& aimPoint)
{
	const vec3 toAim = MathHelper::Normalized(aimPoint - from);
	vec3 side = glm::cross(toAim, vec3(0, 1, 0));

	if (glm::length(side) < 0.001f) side = vec3(1, 0, 0);
	side = MathHelper::Normalized(side);

	const float magnitude = tuning.missMin + RandomHelper::RandomFloat() * (tuning.missMax - tuning.missMin);
	const float direction = RandomHelper::RandomFloat() < 0.5f ? -1.0f : 1.0f;
	const float vertical = (RandomHelper::RandomFloat() - 0.5f) * 0.6f;

	return side * magnitude * direction + vec3(0, vertical, 0);
}

void NpcGun::Fire(NpcBase& npc, const NpcGunTuning& tuning, const vec3& aimPoint, bool hit)
{
	const vec3 scatter = hit ? RandomHelper::RandomPosition(tuning.hitSpread) : MissOffset(tuning, npc.Position, aimPoint);

	npc.FireShot(aimPoint + scatter, tuning.bulletDamage, tuning.bulletSpeed);
	--magazine;
}

json NpcGun::Serialize(double now) const
{
	json data = json::object();
	data["magazine"] = magazine;
	data["reloadRemaining"] = reloading ? std::max(0.0, reloadEnd - now) : -1.0;
	return data;
}

void NpcGun::Deserialize(const json& data, double now)
{
	magazine = data.value("magazine", -1);

	const double remaining = data.value("reloadRemaining", -1.0);
	reloading = remaining >= 0.0;
	reloadEnd = now + std::max(0.0, remaining);
}
