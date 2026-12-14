#include "NpcGuard.h"

NpcGuardBase::NpcGuardBase()
{
	profile.alarmRunner = true;
	profile.confront.enabled = true;
	profile.fight.gun.missMin = 0.8f;
	profile.fight.gun.missMax = 1.6f;
}

NpcGuardRanged::NpcGuardRanged()
{
	profile.skills = { "avoid_hazard", "flee", "report", "raise_alarm", "fight", "tend_body", "chase", "support", "search", "confront", "investigate", "routine" };
	profile.fight.shoots = true;

	NpcMeleeAttack& kick = profile.melee.attacks["kick"];
	kick.clip = "sword_kick";
	kick.commit = 0.42f;
	kick.hit = 0.6f;
	kick.reach = 1.4f;
	kick.arc = 40.0f;
	kick.damage = 5.0f;
	kick.recovery = 0.45f;
	kick.cooldown = 3.0f;
	kick.knockback = 7.0f;
	kick.lift = 2.0f;
	kick.parryable = false;
	kick.breaksBlock = true;
}

NpcGuardMelee::NpcGuardMelee()
{
	profile.skills = { "avoid_hazard", "flee", "report", "raise_alarm", "melee", "tend_body", "chase", "support", "search", "confront", "investigate", "routine" };
	profile.melee.attacks["slash"].arc = 110.0f;
}

NpcGuardHybrid::NpcGuardHybrid()
{
	profile.skills = { "melee", "avoid_hazard", "flee", "report", "raise_alarm", "fight", "tend_body", "chase", "support", "search", "confront", "investigate", "routine" };
	profile.melee.attacks["slash"].arc = 110.0f;
	profile.melee.drawSwordUnder = 4.0f;
}
