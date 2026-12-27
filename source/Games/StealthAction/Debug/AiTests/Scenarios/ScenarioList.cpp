// Every scenario the suite knows; each tier registers its own in its file. Planned scenarios are in NPC_AI_DESIGN.md §25.

#include "../AiTest.h"

#ifndef DISTRIBUTION

namespace AiTest
{
	void RegisterSenseScenarios();
	void RegisterStealthScenarios();
	void RegisterSocialScenarios();
	void RegisterBodyScenarios();
	void RegisterCombatScenarios();
	void RegisterCivilianScenarios();
	void RegisterFactionScenarios();
	void RegisterInfightingScenarios();
	void RegisterTaskScenarios();
	void RegisterPanicScenarios();
	void RegisterReactionScenarios();

	void RegisterAllScenarios()
	{
		RegisterSenseScenarios();
		RegisterStealthScenarios();
		RegisterSocialScenarios();
		RegisterBodyScenarios();
		RegisterCombatScenarios();
		RegisterCivilianScenarios();
		RegisterFactionScenarios();
		RegisterInfightingScenarios();
		RegisterTaskScenarios();
		RegisterPanicScenarios();
		RegisterReactionScenarios();
	}
}

#endif
