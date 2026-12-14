#include "NpcTuning.h"

#include <AiPerception/Observer.h>

namespace
{
	NpcSituationTuning situations;
}

void NpcVisionTuning::ApplyTo(Observer& observer) const
{
	observer.useVisionProfile = true;

	VisionProfile& vision = observer.vision;
	vision.focusRange = focusRange;
	vision.focusHalfAngleDeg = focusHalfAngle;
	vision.focusWideRange = focusWideRange;
	vision.focusWideHalfAngleDeg = focusWideHalfAngle;
	vision.peripheralRange = peripheralRange;
	vision.peripheralHalfAngleDeg = peripheralHalfAngle;
	vision.peripheralFactor = peripheralFactor;
	vision.nearRange = nearRange;
	vision.nearFactor = nearFactor;
	vision.hysteresis = hysteresis;
	vision.closeDistance = closeDistance;
	vision.farFactor = farFactor;
	vision.darkFactor = darkFactor;
	vision.litLevel = litLevel;
}

const NpcPerceptionTuning& NpcPerceptionTuning::Get()
{
	static const NpcPerceptionTuning instance;
	return instance;
}

const NpcSituationTuning& NpcSituationTuning::Get()
{
	return situations;
}

#ifndef DISTRIBUTION
NpcSituationTuning& NpcSituationTuning::ForTests()
{
	return situations;
}
#endif

const NpcTaskTuning& NpcTaskTuning::Get()
{
	static const NpcTaskTuning instance;
	return instance;
}

const NpcSoundTuning& NpcPerceptionTuning::SoundFor(const std::string& name) const
{
	static const NpcSoundTuning fallback;

	const auto found = sounds.find(name);
	return found == sounds.end() ? fallback : found->second;
}

const NpcBarkTuning& NpcBarkTuning::Get()
{
	static const NpcBarkTuning instance;
	return instance;
}

std::string NpcBarkTuning::EventFor(const std::string& voice, const std::string& bark, int tier)
{
	return "event:/Character/" + voice + "/" + bark + "_t" + std::to_string(tier);
}

int NpcBarkTuning::TierForUse(int use) const
{
	if (use < tierUses[0]) return 1;
	if (use < tierUses[1]) return 2;
	return 3;
}

const NpcFactionTable& NpcFactionTable::Get()
{
	static const NpcFactionTable instance;
	return instance;
}

const NpcFactionTraits& NpcFactionTable::TraitsOf(const std::string& faction)
{
	const NpcFactionTable& table = Get();
	const auto found = table.factions.find(faction);
	return found == table.factions.end() ? table.fallback : found->second;
}

NpcRelation NpcFactionTable::RelationOf(const std::string& from, const std::string& to)
{
	if (from == to) return NpcRelation::Friend;

	const auto& relations = TraitsOf(from).relations;
	const auto found = relations.find(to);
	if (found == relations.end()) return NpcRelation::Neutral;

	return found->second == "friend" ? NpcRelation::Friend : (found->second == "hostile" ? NpcRelation::Hostile : NpcRelation::Neutral);
}

const NpcCrimeTuning* NpcFactionTable::CrimeOf(const std::string& crime)
{
	const NpcFactionTable& table = Get();
	const auto found = table.crimes.find(crime);
	return found == table.crimes.end() ? nullptr : &found->second;
}

const NpcDifficultyLevel& NpcDifficulty::Get()
{
	static const NpcDifficultyLevel fallback;
	static const NpcDifficulty difficulty;

	const auto found = difficulty.levels.find(difficulty.current);
	return found == difficulty.levels.end() ? fallback : found->second;
}
