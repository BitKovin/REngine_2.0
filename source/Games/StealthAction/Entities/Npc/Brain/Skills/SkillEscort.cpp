#include "SkillEscort.h"

#include "../../NpcBase.h"
#include "../../Director/NpcDirector.h"

#include <cmath>
#include <functional>

namespace
{
	float Flat(const vec3& a, const vec3& b)
	{
		return glm::length(MathHelper::XZ(a - b));
	}

	bool OrderOf(const NpcContext& context, NpcOrder& order, std::string& subject)
	{
		return NpcDirector::FindOrder(context.npc.Id, SituationKind::Escort, order, subject) && order.hasDestination;
	}
}

float EscortSkill::Want(const NpcContext& context) const
{
	NpcOrder order;
	std::string subject;
	if (OrderOf(context, order, subject) == false) return 0.0f;

	switch (order.role)
	{
	case NpcRole::Evacuee: return 91.0f;   // above a panic: the VIP runs to the safe room
	case NpcRole::Lead:
	case NpcRole::Rear: return 65.0f;      // below the fight: a bodyguard that sees the threat fights it from where it stands
	case NpcRole::Escort: return 45.0f;
	default: return 0.0f;
	}
}

void EscortSkill::Update(NpcContext& context)
{
	NpcOrder order;
	std::string subject;
	if (OrderOf(context, order, subject) == false) return;

	const NpcEscortTuning& tuning = NpcSituationTuning::Get().escort;
	NpcBase& npc = context.npc;
	BodyIntent& intent = context.intent;

	intent.weapon = NpcWeaponState::Held;

	// The sector outward from the VIP: the head sweeps across it, so the bodyguards cover each other's backs.
	if (order.hasLook)
	{
		const vec3 outward = MathHelper::XZ(order.look - npc.Position);
		const float yaw = order.role == NpcRole::Escort ? std::sin(static_cast<float>(context.now) * glm::two_pi<float>() / tuning.sweepPeriod) * tuning.sweepYaw : 0.0f;

		intent.hasGaze = true;
		intent.gazePoint = glm::length(outward) > 0.01f ? SweepGazePoint(context.body, glm::normalize(outward), yaw) : order.look;
		intent.glanceAllowed = false;
	}

	// Every so often a holding bodyguard looks round for its VIP, where it saw it last; that is how it finds the VIP gone or dead.
	bool checkingVip = false;
	vec3 vipPlace = vec3();

	if (order.role == NpcRole::Escort)
	{
		const NpcRecord* vip = context.mind.memory.Find(subject, NpcRecordKind::Ally);
		const float turn = static_cast<float>(std::hash<std::string>()(npc.Id) % 1000) / 1000.0f * tuning.checkPeriod;

		// The look goes on while what it looks at is being made out (a body takes a moment to know).
		const bool making = context.mind.Sees(subject) && context.mind.memory.Find(subject, NpcRecordKind::Body) == nullptr;

		if (vip != nullptr && (making || std::fmod(static_cast<float>(context.now) + turn, tuning.checkPeriod) < tuning.checkTime))
		{
			intent.hasGaze = true;
			intent.gazePoint = vip->position + vec3(0.0f, 0.5f, 0.0f);
			intent.glanceAllowed = false;
			mode = "check on the VIP";
			checkingVip = true;
			vipPlace = vip->position;
		}
	}

	const float distance = Flat(npc.Position, order.destination);

	if (distance <= tuning.arriveRadius)
	{
		mode = "hold";

		// Standing at its slot the bodyguard faces its sector (the head sweeps across it), and turns to where its VIP was for a look round: facing
		// the place is the point of both.
		if (checkingVip)
		{
			intent.FacePosition(vipPlace);
		}
		else if (order.hasLook)
		{
			const vec3 outward = MathHelper::XZ(order.look - npc.Position);
			intent.FacePosition(glm::length(outward) > 0.01f ? npc.Position + glm::normalize(outward) * 6.0f : order.look);
		}

		return;
	}

	const bool runs = order.role != NpcRole::Escort || distance > tuning.closeUp;

	intent.move = true;
	intent.destination = order.destination;
	intent.acceptRadius = tuning.arriveRadius * 0.5f;
	intent.gait = runs ? NpcGait::Run : NpcGait::Walk;
	mode = runs ? "run" : "follow";
}
