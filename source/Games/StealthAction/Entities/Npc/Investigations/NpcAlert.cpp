#include "NpcAlert.h"
#include "../NpcBase.h"

#include <AiPerception/AiPerceptionSystem.h>

#include <algorithm>

namespace
{
	// One goes there and the others only look. For everything else everybody comes.
	bool OneIsEnough(InvestigationReason reason)
	{
		return reason == InvestigationReason::Suspicious || reason == InvestigationReason::LoudNoise || reason == InvestigationReason::Noise;
	}

	// Who goes rather than the others, 0 is the first.
	int GetSearchOrder(NpcType type)
	{
		switch (type)
		{
		case NpcType::Guard: return 0;
		case NpcType::Civilian: return 1;
		case NpcType::VIP: return 2;
		default: return 3;
		}
	}

	bool Hears(const NpcBase& npc, const vec3& from, float radius)
	{
		const vec3 ears = npc.observer->position;

		return distance(from, ears) < radius && AiPerceptionSystem::MuffledDistance(from, ears) < radius;
	}

	// Everybody who hears it, and who looks into it already without having heard this one.
	std::vector<NpcBase*> GetNpcs(InvestigationReason reason, const vec3& place, const vec3& from, float radius)
	{
		std::vector<NpcBase*> npcs;

		for (const auto& observer : AiPerceptionSystem::GetObservers())
		{
			NpcBase* npc = dynamic_cast<NpcBase*>(observer->ownerPtr);

			if (npc && (npc->IsInvestigating(reason, place) || Hears(*npc, from, radius)))
				npcs.push_back(npc);
		}

		return npcs;
	}

	// Guards, then civilians, then VIPs. In each group: who looks into it already, then the nearest to the place.
	void SortBySearchOrder(std::vector<NpcBase*>& npcs, InvestigationReason reason, const vec3& place)
	{
		std::sort(npcs.begin(), npcs.end(), [&](const NpcBase* a, const NpcBase* b)
		{
			const int orderA = GetSearchOrder(a->npcType);
			const int orderB = GetSearchOrder(b->npcType);

			if (orderA != orderB) return orderA < orderB;

			const bool goesA = a->IsInvestigating(reason, place);
			const bool goesB = b->IsInvestigating(reason, place);

			if (goesA != goesB) return goesA;

			return distance(a->Position, place) < distance(b->Position, place);
		});
	}
}

void NpcAlert::Send(InvestigationReason reason, const vec3& place, const std::string& causer, const vec3& from, float radius)
{
	std::vector<NpcBase*> npcs = GetNpcs(reason, place, from, radius);

	if (OneIsEnough(reason) == false)
	{
		for (NpcBase* npc : npcs)
			npc->TryStartInvestigation(reason, place, causer);

		return;
	}

	SortBySearchOrder(npcs, reason, place);

	NpcBase* searcher = nullptr;

	for (NpcBase* npc : npcs)
	{
		if (searcher == nullptr && npc->isStunned() == false)
		{
			// Whoever is busy with something more important does not take it, then the next one is asked.
			if (npc->TryStartInvestigation(reason, place, causer) || npc->IsInvestigating(reason, place))
			{
				searcher = npc;
				continue;
			}
		}

		if (npc->IsInvestigating(reason, place))
			npc->StopInvestigation(reason); // somebody better goes

		npc->TryStartInvestigation(InvestigationReason::LookAt, place, causer);
	}
}

void NpcAlert::Scare(const Danger& danger, const vec3& from, float radius)
{
	for (const auto& observer : AiPerceptionSystem::GetObservers())
	{
		NpcBase* npc = dynamic_cast<NpcBase*>(observer->ownerPtr);

		if (npc && npc->CanPanic() && Hears(*npc, from, radius))
			npc->panic->Scare(danger);
	}
}
