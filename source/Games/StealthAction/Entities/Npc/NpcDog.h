#pragma once

#include "NpcBase.h"

// A guard dog of the watch: fast, bites, and barks nothing to anybody.
class NpcDog : public NpcBase
{
public:
	NpcDog();

	void FromData(EntityData data) override;

	// The NPC this dog keeps close to (map key `owner`): null when it has none, or he is dead or gone.
	const NpcBase* Owner() const;

private:

	std::string ownerName;          // map key
	mutable std::string ownerId;    // his entity id, found the first time the dog looks for him
};
