// The messages between the NPCs (NPC_AI_DESIGN.md §7): what every NPC queued is sent once a frame, the messages whose time has
// come are delivered into the inboxes of the ones that can hear them. The CombatCoordinator keeps the situations, the requests
// and the barks; the messages never pass through it (§4.1 rule 3: nothing writes another NPC, everything goes through here).

#include "NpcBase.h"

#include "Combat/CombatCoordinator.h"

#include <AiPerception/AiPerceptionSystem.h>
#include <Physics.h>
#include <Time.hpp>

#include <algorithm>
#include <vector>

// ── The step ─────────────────────────────────────────────────────────────────────────────────────────────────────

void NpcBase::StepMessages(double now)
{
	SendMessages(now);
	DeliverMessages(now);
}

// What the NPCs queued on their own threads: a message that can be sent gets its sender, its origin and its time; the ones that
// cannot (a radio without a radio, a bell, which is rung at an alarm point) are dropped.
void NpcBase::SendMessages(double now)
{
	const NpcMessageTuning& tuning = NpcSituationTuning::Get().messages;

	// Copied: a message can change who is registered (nothing does yet, but the loop must not care).
	const std::vector<NpcBase*> list = CombatCoordinator::Get()->Npcs();

	for (NpcBase* npc : list)
	{
		NpcOutbox& outbox = npc->mind.outbox;

		// Off means off: whoever cannot act sends nothing, not even what it queued just before.
		if (npc->CanAct() == false)
		{
			outbox.messages.clear();
			continue;
		}

		for (NpcMessage& message : outbox.messages)
		{
			// Only those with a radio can use one; a bell is rung at an alarm point (RaiseAlarm), not sent.
			if (message.kind == NpcMessageKind::Radio && npc->GetProfile().radio == false) continue;
			if (message.kind == NpcMessageKind::Alarm) continue;

			// A shared fight (25.20) is not spoken: it is there at once, and its reach is the share radius.
			static const NpcMessageKindTuning instant{ 0.0f, 0.0f };
			const NpcMessageKindTuning& kind = message.kind == NpcMessageKind::Shout ? tuning.shout
				: (message.kind == NpcMessageKind::Report ? tuning.report : (message.kind == NpcMessageKind::Share ? instant : tuning.radio));

			message.senderId = npc->Id;
			message.origin = npc->Position;
			message.sentAt = now;
			message.deliverAt = now + kind.delay;

			// Told face to face: the one who is told stands and listens while it is told (7).
			if (message.kind == NpcMessageKind::Report)
			{
				if (NpcBase* listener = CombatCoordinator::Get()->FindActing(message.toId))
				{
					NpcListen listen;
					listen.at = npc->Position;
					listen.until = message.deliverAt;
					listener->mind.inbox.listens.push_back(listen);
				}
			}

			pendingMessages.push_back(std::move(message));
		}

		outbox.messages.clear();
	}
}

// A message is heard when its time comes and its sender can still act: killing the one who shouts before then keeps the
// others in the dark (§7).
void NpcBase::DeliverMessages(double now)
{
	std::vector<NpcMessage> due;

	pendingMessages.erase(std::remove_if(pendingMessages.begin(), pendingMessages.end(), [&](NpcMessage& message)
	{
		if (message.deliverAt > now) return false;
		due.push_back(std::move(message));
		return true;
	}), pendingMessages.end());

	for (const NpcMessage& message : due)
	{
		if (CombatCoordinator::Get()->FindActing(message.senderId) == nullptr) continue;
		Deliver(message);
	}
}

void NpcBase::Deliver(const NpcMessage& message)
{
	const NpcMessageTuning& tuning = NpcSituationTuning::Get().messages;
	const NpcBase* sender = CombatCoordinator::Get()->FindActing(message.senderId);
	if (sender == nullptr) return;

	const std::vector<NpcBase*> list = CombatCoordinator::Get()->Npcs();

	for (NpcBase* receiver : list)
	{
		if (receiver->Id == message.senderId || receiver->CanAct() == false || receiver->observer == nullptr) continue;

		const glm::vec3 ear = receiver->observer->position;
		bool heard = false;
		bool newsToo = true;   // false: only the sound of it reaches the receiver (a scream of the other side), not what it says

		switch (message.kind)
		{
		// What one side calls out is news only to its friends: a bandit's "there he is" does not make the watch guard he means a
		// hostile to the watch dog that overhears it. A scream is heard by everybody, but only as a sound.
		case NpcMessageKind::Shout:
			newsToo = Friends(*sender, *receiver);
			heard = (newsToo || message.scream) && AiPerceptionSystem::MuffledDistance(message.origin, ear) <= tuning.shout.radius;
			break;

		case NpcMessageKind::Report:
			heard = Friends(*sender, *receiver) && glm::distance(message.origin, ear) <= tuning.report.radius;
			break;

		case NpcMessageKind::Radio:
			heard = receiver->GetFractionTag() == sender->GetFractionTag() && glm::distance(message.origin, ear) <= tuning.radio.radius;
			break;

		case NpcMessageKind::Alarm:
			heard = glm::distance(message.origin, ear) <= message.radius || (message.bell.empty() == false && receiver->ReserveOf() == message.bell);
			break;

		case NpcMessageKind::Share:
			heard = ShareReaches(message, *sender, *receiver);
			break;
		}

		if (heard && newsToo)
		{
			receiver->mind.inbox.messages.push_back(message);
			CombatCoordinator::Get()->LinkStatuses(message, *receiver);
		}
		else if (heard)
		{
			NpcMessage sound = message;
			sound.records.clear();
			receiver->mind.inbox.messages.push_back(std::move(sound));
		}
	}
}

void NpcBase::SetPendingMessages(std::vector<NpcMessage> messages)
{
	pendingMessages = std::move(messages);
}

// The two factions are friends of each other (a faction is its own friend; neutral and hostile ones are not).
bool NpcBase::Friends(const NpcBase& a, const NpcBase& b)
{
	return CombatCoordinator::RelationOf(a.GetFractionTag(), b.GetFractionTag()) == NpcRelation::Friend && CombatCoordinator::RelationOf(b.GetFractionTag(), a.GetFractionTag()) == NpcRelation::Friend;
}

// A fight that `sender` passes on (25.20) reaches `receiver` when: they are within the share radius (eye to eye), the receiver can
// fight (a skill of the fight, not broken or given up), the two factions are friends of each other (a faction is its own friend;
// neutral and hostile ones are not), the receiver is not in Combat with that target already, and nothing of the world stands
// between the two pairs of eyes. The checks run from the cheapest to the line trace, so the trace is made only for the few
// receivers that would take the fight over.
bool NpcBase::ShareReaches(const NpcMessage& message, const NpcBase& sender, const NpcBase& receiver)
{
	if (sender.observer == nullptr) return false;

	const NpcShareTuning& tuning = NpcSituationTuning::Get().share;
	const glm::vec3 from = sender.observer->position;
	const glm::vec3 to = receiver.observer->position;

	if (glm::dot(from - to, from - to) > tuning.radius * tuning.radius) return false;

	const NpcMind& mind = receiver.GetMind();
	if (mind.CanFight() == false) return false;

	if (Friends(sender, receiver) == false) return false;

	for (const NpcRecord& record : message.records)
	{
		if (record.kind != NpcRecordKind::Person) continue;
		if (record.subject == receiver.Id || mind.InCombatWith(record.subject)) return false;
	}

	return Physics::LineTrace(from, to, BodyType::WorldOpaque).hasHit == false;
}
