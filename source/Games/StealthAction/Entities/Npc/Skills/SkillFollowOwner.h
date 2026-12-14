#pragma once

#include "NpcSkill.h"

// A dog with an owner keeps close behind him: it walks (runs when far) to a spot behind his shoulder when he has got away from it, and
// stands there looking where he looks. Wants more than the routine and less than anything that answers a noise, a body or a fight.
class FollowOwnerSkill : public NpcSkill
{
public:

	const char* Id() const override { return "follow_owner"; }

	bool Wants(const NpcContext& context) const override;
	void Start(NpcContext& context) override { moving = false; }
	void Update(NpcContext& context) override;

	std::string Describe(double now) const override { return moving ? "catching up with the owner" : "at the owner's side"; }

private:

	bool moving = false;   // on the way to the spot; it stops close to it and only sets off again when it is well away
};
