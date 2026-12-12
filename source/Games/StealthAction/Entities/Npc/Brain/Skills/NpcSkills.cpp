#include "NpcSkill.h"

#include "SkillAfraid.h"
#include "SkillAvoidHazard.h"
#include "SkillChase.h"
#include "SkillConfront.h"
#include "SkillEscort.h"
#include "SkillFlee.h"
#include "SkillFight.h"
#include "SkillInvestigate.h"
#include "SkillMelee.h"
#include "SkillRaiseAlarm.h"
#include "SkillReport.h"
#include "SkillRoutine.h"
#include "SkillSearch.h"
#include "SkillSupport.h"
#include "SkillTendBody.h"

#include <Logger.hpp>

std::unique_ptr<NpcSkill> CreateNpcSkill(const std::string& id)
{
	if (id == "routine") return std::make_unique<RoutineSkill>();
	if (id == "investigate") return std::make_unique<InvestigateSkill>();
	if (id == "chase") return std::make_unique<ChaseSkill>();
	if (id == "confront") return std::make_unique<ConfrontSkill>();
	if (id == "fight") return std::make_unique<FightSkill>();
	if (id == "search") return std::make_unique<SearchSkill>();
	if (id == "support") return std::make_unique<SupportSkill>();
	if (id == "tend_body") return std::make_unique<TendBodySkill>();
	if (id == "melee") return std::make_unique<MeleeSkill>();
	if (id == "flee") return std::make_unique<FleeSkill>();
	if (id == "surrender") return std::make_unique<SurrenderSkill>();
	if (id == "avoid_hazard") return std::make_unique<AvoidHazardSkill>();
	if (id == "raise_alarm") return std::make_unique<RaiseAlarmSkill>();
	if (id == "afraid") return std::make_unique<AfraidSkill>();
	if (id == "report") return std::make_unique<ReportSkill>();
	if (id == "escort") return std::make_unique<EscortSkill>();

	Logger::Warning("Unknown NPC skill '%s'", id.c_str());
	return nullptr;
}
