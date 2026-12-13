#include "NpcData.h"

#include <AiPerception/Observer.h>
#include <FileSystem/FileSystem.h>
#include <Logger.hpp>

#include <mutex>

namespace
{
	std::mutex dataMutex;

	bool loadedAll = false;   // set by NpcData::LoadAll; a lazy load before it is an error (dev builds say so)

	NpcPerceptionTuning perception;
	bool perceptionLoaded = false;

	NpcSituationTuning situations;
	bool situationsLoaded = false;

	NpcTaskTuning tasks;
	bool tasksLoaded = false;

	NpcBarkTuning barkTuning;
	bool barksLoaded = false;

	NpcFactionTable factionTable;
	bool factionsLoaded = false;

	NpcDifficulty difficulty;
	bool difficultyLoaded = false;

	std::map<std::string, NpcProfile> profiles;

	// Parses a JSON file into `value`; the defaults stay where the file or a key is missing.
	template <typename T>
	bool LoadJsonFile(const std::string& path, T& value)
	{
#ifndef DISTRIBUTION
		if (loadedAll == false)
			Logger::Error("NPC tuning read outside LoadAssets: %s", path.c_str());
#endif
		const std::string text = FileSystemEngine::ReadFile(path);
		if (text.empty())
		{
			Logger::Warning("NPC data file not found, using defaults: %s", path.c_str());
			return false;
		}

		const nlohmann::json parsed = nlohmann::json::parse(text, nullptr, false);
		if (parsed.is_discarded())
		{
			Logger::Error("NPC data file is not valid JSON: %s", path.c_str());
			return false;
		}

		value = parsed.get<T>();
		return true;
	}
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

void NpcPerceptionTuning::Load()
{
	std::lock_guard<std::mutex> lock(dataMutex);

	if (perceptionLoaded) return;
	perceptionLoaded = true;

	LoadJsonFile("GameData/ai/perception.json", perception);
}

const NpcPerceptionTuning& NpcPerceptionTuning::Get()
{
	Load();
	return perception;
}

void NpcSituationTuning::Load()
{
	std::lock_guard<std::mutex> lock(dataMutex);

	if (situationsLoaded) return;
	situationsLoaded = true;

	LoadJsonFile("GameData/ai/situations.json", situations);
}

const NpcSituationTuning& NpcSituationTuning::Get()
{
	Load();
	return situations;
}

#ifndef DISTRIBUTION
NpcSituationTuning& NpcSituationTuning::ForTests()
{
	Load();
	return situations;
}
#endif

void NpcTaskTuning::Load()
{
	std::lock_guard<std::mutex> lock(dataMutex);

	if (tasksLoaded) return;
	tasksLoaded = true;

	LoadJsonFile("GameData/ai/tasks.json", tasks);
}

const NpcTaskTuning& NpcTaskTuning::Get()
{
	Load();
	return tasks;
}

const NpcSoundTuning& NpcPerceptionTuning::SoundFor(const std::string& name) const
{
	static const NpcSoundTuning fallback;

	const auto found = sounds.find(name);
	return found == sounds.end() ? fallback : found->second;
}

const NpcProfile& NpcProfile::Get(const std::string& id)
{
	std::lock_guard<std::mutex> lock(dataMutex);

	const auto found = profiles.find(id);
	if (found != profiles.end())
		return found->second;

	NpcProfile profile;
	profile.id = id;
	LoadJsonFile("GameData/ai/roles/" + id + ".json", profile);
	profile.id = id;

	return profiles.emplace(id, std::move(profile)).first->second;
}

void NpcBarkTuning::Load()
{
	std::lock_guard<std::mutex> lock(dataMutex);

	if (barksLoaded) return;
	barksLoaded = true;

	LoadJsonFile("GameData/ai/barks.json", barkTuning);
}

const NpcBarkTuning& NpcBarkTuning::Get()
{
	Load();
	return barkTuning;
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

float NpcBarkTuning::PriorityOf(const std::string& bark) const
{
	const auto found = barks.find(bark);
	return found == barks.end() ? Bark().priority : found->second.priority;
}

void NpcFactionTable::Load()
{
	std::lock_guard<std::mutex> lock(dataMutex);

	if (factionsLoaded) return;
	factionsLoaded = true;

	LoadJsonFile("GameData/ai/factions.json", factionTable);
}

const NpcFactionTable& NpcFactionTable::Get()
{
	Load();
	return factionTable;
}

const NpcFactionTraits& NpcFactionTable::TraitsOf(const std::string& faction)
{
	Load();

	const auto found = factionTable.factions.find(faction);
	return found == factionTable.factions.end() ? factionTable.fallback : found->second;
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
	Load();

	const auto found = factionTable.crimes.find(crime);
	return found == factionTable.crimes.end() ? nullptr : &found->second;
}

void NpcDifficulty::Load()
{
	std::lock_guard<std::mutex> lock(dataMutex);

	if (difficultyLoaded) return;
	difficultyLoaded = true;

	LoadJsonFile("GameData/ai/difficulty.json", difficulty);
}

const NpcDifficultyLevel& NpcDifficulty::Get()
{
	static const NpcDifficultyLevel fallback;

	Load();

	const auto found = difficulty.levels.find(difficulty.current);
	return found == difficulty.levels.end() ? fallback : found->second;
}

namespace NpcData
{
	void LoadAll()
	{
		if (loadedAll) return;
		loadedAll = true;

		NpcPerceptionTuning::Get();
		NpcSituationTuning::Get();
		NpcTaskTuning::Get();
		NpcBarkTuning::Get();
		NpcFactionTable::Get();
		NpcDifficulty::Get();

		// Every role profile now, not on first use.
		for (const std::string& file : FileSystemEngine::GetFilesInPath("GameData/ai/roles/"))
		{
			std::string id = file;
			const size_t dot = id.rfind('.');
			if (dot != std::string::npos)
				id = id.substr(0, dot);
			NpcProfile::Get(id);
		}
	}
}
