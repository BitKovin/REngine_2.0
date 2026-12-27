#pragma once

#include <Entity.h>
#include "CombatSquad.h"
#include "Hunt.h"
#include "../Panic/PanicCrowd.h"

// Keeps the guards who fight or hunt organised, and the civilians who panic. There is one in the level: the first one of them
// creates it, and it is saved with the level.
//
// A guard who attacks calls Report every frame (AttackCombatBase::LateUpdate). He is put into the squad of everybody who
// fights with the same target, and gets his order back. Whoever does not report any more is out of the squad.
// A guard who hunts does the same (HuntingInvestigation::LateUpdate) and is put into a hunt.
// A civilian who panics does it too (Panic::UpdateFear) and is put into a crowd.
// The squads, hunts and crowds think in AsyncUpdate, see CombatSquad, Hunt and PanicCrowd.
class NpcCombatCoordinator : public Entity
{
public:
	NpcCombatCoordinator();

	static NpcCombatCoordinator* Get(); // main thread only
	static NpcCombatCoordinator* Find(); // null when nobody has fought yet

	CombatOrder Report(const CombatReport& report); // main thread only
	HuntOrder Report(const HuntReport& report); // main thread only
	FleeWay Report(const PanicReport& report); // main thread only

	bool IsAnybodyAfter(const std::string& targetId) const; // guards fight or hunt it

	// For the HUD, from 1 to 0.
	float GetCombatTimeLeft(const std::string& targetId) const; // until they give up the fight, 1 = they know where the target is
	float GetHuntTimeLeft(const std::string& targetId) const; // 0 = nobody hunts it

	void AsyncUpdate() override;

	void Serialize(json& target) override;
	void Deserialize(json& source) override;

	void UpdateDebugUI() override;

	const std::vector<CombatSquad>& GetSquads() const { return squads; }
	const std::vector<Hunt>& GetHunts() const { return hunts; }
	const std::vector<PanicCrowd>& GetCrowds() const { return crowds; }

private:
	CombatSquad& GetSquad(const std::string& targetId, const std::string& fraction);

	Hunt& GetHunt(const HuntReport& report);

	std::vector<CombatSquad> squads;
	std::vector<Hunt> hunts;
	std::vector<PanicCrowd> crowds; // not saved, the civilians report again after loading
};
