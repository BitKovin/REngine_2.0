#include "SkillInvestigate.h"

#include "../NpcBase.h"

bool InvestigateSkill::Wants(const NpcContext& context) const
{
	// An alarm is a search (SearchSkill, ChaseSkill) and a hostile is a fight (FightSkill).
	const NpcConcern* concern = context.mind.TopConcern();
	if (concern == nullptr || concern->type != NpcConcernType::Curious) return false;

	// Only the one who walks there takes the body; the others look from where they are.
	return context.npc.WalksToInvestigate(context.now);
}

void InvestigateSkill::Update(NpcContext& context)
{
	NpcBase& npc = context.npc;
	Investigation* investigation = npc.CurrentInvestigation();
	if (investigation == nullptr) return;

	if (investigation->Update(context))
	{
		description = investigation->Describe(context.now);
		return;
	}

	const std::string causer = investigation->causer;
	npc.EndInvestigation();
	context.mind.Resolve(causer);

	if (context.mind.TopConcern() == nullptr)
		context.mind.FinishSearch(context.now);
}
