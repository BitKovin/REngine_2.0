#include "WeaponPickupBase.hpp"

class WeaponPickupGrenadeLauncher : public WeaponPickupBase
{
public:
	WeaponPickupGrenadeLauncher()
	{
		weaponName = "weapon_grenade_launcher";
		modelPath = "GameData/models/pickups/weapons/cannon.glb";
	}

private:

};

REGISTER_ENTITY(WeaponPickupGrenadeLauncher, "item_weapon_grenade_launcher")
