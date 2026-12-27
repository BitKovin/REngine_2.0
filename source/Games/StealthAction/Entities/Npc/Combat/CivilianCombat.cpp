#include "CivilianCombat.h"
#include "../NpcBase.h"

void CivilianCombat::Update(float deltaTime)
{
	if (owner->KnowsTargetLocation() == false)
		owner->TargetLost();
}
