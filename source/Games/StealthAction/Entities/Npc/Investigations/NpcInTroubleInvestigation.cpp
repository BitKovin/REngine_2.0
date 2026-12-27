#include "NpcInTroubleInvestigation.h"
#include "../NpcBase.h"

// The fight moves, so he goes to where his colleague is now.
void NpcInTroubleInvestigation::LateUpdate()
{
	NpcBase* colleague = dynamic_cast<NpcBase*>(Level::Current->FindEntityWithId(causer));

	if (colleague && colleague->HasTag("dead") == false && colleague->IsInTrouble())
		TargetLocation = colleague->Position;

	AlertedInvestigationBase::LateUpdate();
}

void NpcInTroubleInvestigation::Finish()
{
	if (!causer.empty())
	{
		NpcBase* npcRef = dynamic_cast<NpcBase*>(Level::Current->FindEntityWithId(causer));

		if (npcRef)
			npcRef->needHelpStunned = false;
	}

	AlertedInvestigationBase::Finish();
}
