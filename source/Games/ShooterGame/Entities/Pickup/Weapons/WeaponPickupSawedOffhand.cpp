#include "WeaponPickupBase.hpp"

class WeaponPickupSawedOffhand : public WeaponPickupBase
{
public:
	WeaponPickupSawedOffhand()
	{
		weaponName = "weapon_sawed_offhand";
		modelPath = "GameData/models/pickups/weapons/shotgun.glb";
	}

private:

};

REGISTER_ENTITY(WeaponPickupSawedOffhand, "item_weapon_sawed_offhand")
