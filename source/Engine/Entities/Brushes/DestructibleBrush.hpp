#pragma once

#include "../../Entity.h"


class DestructibleBrush : public Entity
{
public:

	RS_CLASS_AS(DestructibleBrush, Destructible, Entity);

	RS_EVENT0(OnBroken);

	DestructibleBrush() : Entity()
	{
		Static = false;
	}

	void OnDamage(float Damage, Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override
	{
		Break();
	}

	void Break()
	{
		OnBroken();
		Destroy();
	}
	RS_METHOD(Break, "", "Breaks the brush (it is destroyed)");

	void Start()
	{
		for (auto model : Drawables)
		{
			BSPModelRef* m = (BSPModelRef*)model;

			if (m)
			{
				m->Static = false;
			}

		}
	}

private:

};
