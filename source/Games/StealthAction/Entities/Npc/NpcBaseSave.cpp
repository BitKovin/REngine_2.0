#include "NpcBase.h"


// ── Save and load ───────────────────────────────────────────────────────────────────────────────────────────────
void NpcBase::Serialize(json& target)
{
	BodySerialize(target);

	const double now = Time::GameTime;

	json brain;
	brain["mind"] = mind.Serialize(now);
	brain["skill"] = currentSkill ? currentSkill->Id() : "";
	if (currentInvestigation)
		brain["investigation"] = currentInvestigation->Serialize(now);

	json bodyState;
	bodyState["unconscious"] = unconscious;
	bodyState["unconsciousAge"] = now - unconsciousSince;
	bodyState["wakeIn"] = wakeAt - now;
	bodyState["woken"] = wokenPending;
	bodyState["hidden"] = bodyHidden;
	bodyState["deathAge"] = deathTime < 0.0 ? -1.0 : now - deathTime;
	bodyState["deathCause"] = deathCause;
	brain["body"] = std::move(bodyState);

	json skillStates = json::object();
	for (const auto& skill : skills)
		skillStates[skill->Id()] = skill->Serialize(now);
	brain["skills"] = std::move(skillStates);

	target["npcBrain"] = std::move(brain);
}
void NpcBase::Deserialize(json& source)
{
	// A loaded NPC starts with nothing simulated; one that was saved as a ragdoll or getting up is down.
	if (reaction)
		reaction->Reset();

	BodyDeserialize(source);

	if (reaction)
	{
		if (dead || isStunned())
			reaction->EnterFallen();
		animatedPose = mesh->GetAnimationPose();
		animatedPoseFresh = false;
	}

	if (source.contains("npcBrain") == false) return;

	const json& brain = source["npcBrain"];
	const double now = Time::GameTime;

	const json bodyState = brain.value("body", json::object());
	unconscious = bodyState.value("unconscious", false);
	unconsciousSince = now - bodyState.value("unconsciousAge", 1.0e9);
	wakeAt = now + bodyState.value("wakeIn", 0.0);
	wokenPending = bodyState.value("woken", false);
	bodyHidden = bodyState.value("hidden", false);
	const double deathAge = bodyState.value("deathAge", -1.0);
	deathTime = deathAge < 0.0 ? -1.0 : now - deathAge;
	deathCause = bodyState.value("deathCause", NpcBodyCause::Unknown);

	if (dead) return;

	mind.Deserialize(brain.value("mind", json::object()), now);

	if (brain.contains("skills"))
	{
		for (const auto& skill : skills)
		{
			if (brain["skills"].contains(skill->Id()))
				skill->Deserialize(brain["skills"][skill->Id()], now);
		}
	}

	currentInvestigation.reset();
	if (brain.contains("investigation"))
	{
		const json& saved = brain["investigation"];
		currentInvestigation = std::make_unique<Investigation>();
		currentInvestigation->Deserialize(saved, now);
	}

	// The skill that was running continues where it was: no Start, its state is what was saved.
	currentSkill = FindSkill(brain.value("skill", std::string()));
}
