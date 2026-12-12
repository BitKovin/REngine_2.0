// The director itself (NPC_AI_DESIGN.md §4, §7 and §10): the frame of it, the NPCs and the situations it keeps,
// the messages that go between them, the voices, the save and the debug panel.

#include "NpcDirector.h"

#include "../AlarmPoint.h"
#include "../AreaZone.h"
#include "../Npc.h"
#include "../NpcPerf.h"
#include "../../Player/Player.hpp"

#include <AiPerception/AiPerceptionSystem.h>
#include <Level.hpp>
#include <LevelObjectFactory.h>
#include <MathHelper.hpp>
#include <Navigation/NavGrid.h>
#include <Physics.h>
#include <Time.hpp>

#include <imgui/imgui.h>

#include <tracy/tracy/Tracy.hpp>

#include <algorithm>
#include <cmath>
#include <functional>

namespace
{
	std::unique_ptr<NpcSituation> MakeSituation(SituationKind kind, const std::string& subject, int id)
	{
		switch (kind)
		{
		case SituationKind::Investigate: return std::make_unique<InvestigateSituation>(subject, id);
		case SituationKind::Combat: return std::make_unique<CombatSituation>(subject, id);
		case SituationKind::Escort: return std::make_unique<EscortSituation>(subject, id);
		case SituationKind::Panic: return std::make_unique<PanicSituation>(subject, id);
		default: return std::make_unique<SearchSituation>(subject, id);
		}
	}
}

NpcDirector::NpcDirector()
{
	ClassName = "npc_director";
	SaveGame = true;
}

NpcDirector::~NpcDirector()
{
	if (instance == this)
		instance = nullptr;
}

NpcDirector& NpcDirector::Ensure()
{
	if (instance != nullptr && Level::Current != nullptr && Level::Current->FindEntityWithId(instance->Id) == instance)
		return *instance;

	NpcDirector* director = static_cast<NpcDirector*>(LevelObjectFactory::instance().create("npc_director"));
	director->Name = "npcDirector";
	Level::Current->AddEntity(director);
	director->Start();
	return *director;
}

void NpcDirector::Start()
{
	Entity::Start();
	instance = this;
}

void NpcDirector::LateUpdate()
{
	ZoneScopedN("NpcDirector::Step");
	Step(Time::GameTime, Time::DeltaTimeF);
}

// ── NPCs ────────────────────────────────────────────────────────────────────────────────────────────────────────

void NpcDirector::Register(Npc* npc)
{
	if (std::find(npcs.begin(), npcs.end(), npc) == npcs.end())
		npcs.push_back(npc);
}

void NpcDirector::Unregister(Npc* npc)
{
	if (instance == nullptr) return;

	std::vector<Npc*>& list = instance->npcs;
	list.erase(std::remove(list.begin(), list.end(), npc), list.end());
}

Npc* NpcDirector::FindActing(const std::string& npcId) const
{
	for (Npc* npc : npcs)
	{
		if (npc->Id == npcId)
			return npc->CanAct() ? npc : nullptr;
	}
	return nullptr;
}

// ── Reading ─────────────────────────────────────────────────────────────────────────────────────────────────────

bool NpcDirector::FindMembership(const std::string& npcId, SituationKind kind, Membership& membership) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() != kind || situation->FindMember(npcId) == nullptr) continue;

		membership.situation = situation.get();
		membership.order = situation->OrderOf(npcId);
		return true;
	}
	return false;
}

bool NpcDirector::FindOrder(const std::string& npcId, SituationKind kind, NpcOrder& order, std::string& subject)
{
	Membership membership;
	if (instance == nullptr || instance->FindMembership(npcId, kind, membership) == false) return false;

	order = membership.order;
	subject = membership.situation->Subject();
	return true;
}

void NpcDirector::MembershipsOf(const std::string& npcId, std::vector<std::pair<SituationKind, std::string>>& out) const
{
	for (const auto& situation : situations)
	{
		if (situation->FindMember(npcId))
			out.emplace_back(situation->Kind(), situation->Subject());
	}
}

bool NpcDirector::IsMember(const std::string& npcId, SituationKind kind, const std::string& subject) const
{
	return FindSituationOf(npcId, kind, subject) != nullptr;
}

const NpcSituation* NpcDirector::FindSituation(SituationKind kind, const std::string& subject) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject)
			return situation.get();
	}
	return nullptr;
}

const NpcSituation* NpcDirector::FindSituation(SituationKind kind, const std::string& subject, int statusId) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject && situation->StatusId() == statusId)
			return situation.get();
	}
	return nullptr;
}

const NpcSituation* NpcDirector::FindSituationOf(const std::string& npcId, SituationKind kind, const std::string& subject) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject && situation->FindMember(npcId) != nullptr)
			return situation.get();
	}
	return nullptr;
}

NpcSituation* NpcDirector::FindSituationMutable(SituationKind kind, const std::string& subject, int statusId)
{
	return const_cast<NpcSituation*>(FindSituation(kind, subject, statusId));
}

NpcSituation* NpcDirector::FindSituationOfMutable(const std::string& npcId, SituationKind kind, const std::string& subject)
{
	return const_cast<NpcSituation*>(FindSituationOf(npcId, kind, subject));
}

const NpcRecord* NpcDirector::Freshest(const NpcSituation& situation) const
{
	const NpcRecord* best = nullptr;

	for (const SituationMember& member : situation.Members())
	{
		Npc* npc = FindActing(member.npcId);
		if (npc == nullptr) continue;

		// A person, or the body that is what the situation is round: whichever the member knows of, the newest.
		const NpcMemory& memory = npc->GetMind().memory;
		const NpcRecord* record = memory.Find(situation.Subject(), NpcRecordKind::Person);
		const NpcRecord* body = memory.Find(situation.Subject(), NpcRecordKind::Body);
		if (body != nullptr && (record == nullptr || body->time > record->time))
			record = body;

		if (record != nullptr && (best == nullptr || record->time > best->time))
			best = record;
	}

	return best;
}

// ── The step ────────────────────────────────────────────────────────────────────────────────────────────────────

void NpcDirector::Step(double now, float dt)
{
	NpcPerf::Scope cost(NpcPerf::Layer::Director);

	LayScent(now);
	CollectFromNpcs(now);
	DeliverMessages(now);
	StepSituations(now, dt);
	StepStatuses(now);
	ArbitrateBarks(now);

	// A floor that has run out and leaves nothing behind is gone.
	floors.erase(std::remove_if(floors.begin(), floors.end(),
		[&](const AreaFloor& floor) { return floor.until >= 0.0 && now >= floor.until && floor.then == NpcAlert::Calm; }), floors.end());
}

NpcSituation& NpcDirector::OpenSituation(SituationKind kind, const std::string& subject, int statusId)
{
	situations.push_back(MakeSituation(kind, subject, nextSituationId++));
	situations.back()->SetStatusId(statusId);

	return *situations.back();
}

// What the NPCs queued on their own threads: messages wait for their time, requests are handled at once.
void NpcDirector::CollectFromNpcs(double now)
{
	const NpcMessageTuning& tuning = NpcSituationTuning::Get().messages;

	// Copied: a request can change who is registered (nothing does yet, but the loop must not care).
	const std::vector<Npc*> list = npcs;

	for (Npc* npc : list)
	{
		NpcOutbox& outbox = npc->mind.outbox;

		// Off means off: whoever cannot act sends nothing, not even what it queued just before.
		if (npc->CanAct() == false)
		{
			outbox = NpcOutbox();
			continue;
		}

		for (const NpcBarkRequest& bark : outbox.barks)
		{
			PendingBark pending;
			pending.npc = npc;
			pending.bark = bark.bark;
			pending.priority = NpcBarkTuning::Get().PriorityOf(bark.bark);
			barkQueue.push_back(std::move(pending));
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
				if (Npc* listener = FindActing(message.toId))
				{
					NpcListen listen;
					listen.at = npc->Position;
					listen.until = message.deliverAt;
					listener->mind.inbox.listens.push_back(listen);
				}
			}

			pending.push_back(std::move(message));
		}

		const std::vector<NpcRequest> requests = std::move(outbox.requests);
		outbox = NpcOutbox();

		for (const NpcRequest& request : requests)
			HandleRequest(*npc, request, now);
	}
}

void NpcDirector::HandleRequest(Npc& npc, const NpcRequest& request, double now)
{
	switch (request.type)
	{
	case NpcRequestType::Join:
	{
		const int statusId = StatusIdForJoin(npc, request.kind, request.subject, now);
		NpcSituation* situation = FindSituationMutable(request.kind, request.subject, statusId);

		const bool opening = situation == nullptr;
		if (opening)
			situation = &OpenSituation(request.kind, request.subject, statusId);

		if (situation->FindMember(npc.Id) == nullptr)
			situation->Join(npc.Id);

		if (opening)
			situation->Open(*this, now);
		break;
	}

	case NpcRequestType::Leave:
		if (NpcSituation* situation = FindSituationOfMutable(npc.Id, request.kind, request.subject))
			situation->Leave(npc.Id);
		break;

	case NpcRequestType::Progress:
		if (NpcSituation* situation = FindSituationOfMutable(npc.Id, request.kind, request.subject))
			situation->OnProgress(*this, npc.Id, request.progress, now);
		break;

	case NpcRequestType::AreaEvent:
		RaiseAreaEvent(request.areaEvent, request.position, now);
		break;

	case NpcRequestType::RaiseAlarm:
		RingAlarm(npc, request, now);
		break;

	case NpcRequestType::Crime:
		ApplyCrime(npc.GetFractionTag(), request.subject, request.record.detail, now);
		break;

	case NpcRequestType::WakeBody:
	{
		// Somebody shakes a body awake: the one that lies there (it cannot act, so it is not looked for among those who can).
		for (Npc* other : npcs)
		{
			if (other->Id == request.subject && other->IsUnconscious())
				other->WakeUp();
		}
		break;
	}
	}
}

// A message is heard when its time comes and its sender can still act: killing the one who shouts before then keeps the
// others in the dark (§7).
void NpcDirector::DeliverMessages(double now)
{
	std::vector<NpcMessage> due;

	pending.erase(std::remove_if(pending.begin(), pending.end(), [&](NpcMessage& message)
	{
		if (message.deliverAt > now) return false;
		due.push_back(std::move(message));
		return true;
	}), pending.end());

	for (const NpcMessage& message : due)
	{
		if (FindActing(message.senderId) == nullptr) continue;
		Deliver(message);
	}
}

void NpcDirector::Deliver(const NpcMessage& message)
{
	const NpcMessageTuning& tuning = NpcSituationTuning::Get().messages;
	const Npc* sender = FindActing(message.senderId);

	for (Npc* receiver : npcs)
	{
		if (receiver->Id == message.senderId || receiver->CanAct() == false || receiver->observer == nullptr) continue;

		const glm::vec3 ear = receiver->observer->position;
		bool heard = false;

		switch (message.kind)
		{
		case NpcMessageKind::Shout:
			heard = AiPerceptionSystem::MuffledDistance(message.origin, ear) <= tuning.shout.radius;
			break;

		case NpcMessageKind::Report:
			heard = glm::distance(message.origin, ear) <= tuning.report.radius;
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

		if (heard)
		{
			receiver->mind.inbox.messages.push_back(message);
			LinkStatuses(message, *receiver);
		}
	}
}

// A fight that `sender` passes on (25.20) reaches `receiver` when: they are within the share radius (eye to eye), the receiver can fight (a skill of
// the fight, not broken or given up), the two factions are friends of each other (a faction is its own friend; neutral and hostile ones are not), the
// receiver is not in Combat with that target already, and nothing of the world stands between the two pairs of eyes. The checks run from the cheapest
// to the line trace, so the trace is made only for the few receivers that would take the fight over.
bool NpcDirector::ShareReaches(const NpcMessage& message, const Npc& sender, const Npc& receiver) const
{
	if (sender.observer == nullptr) return false;

	const NpcShareTuning& tuning = NpcSituationTuning::Get().share;
	const glm::vec3 from = sender.observer->position;
	const glm::vec3 to = receiver.observer->position;

	if (glm::dot(from - to, from - to) > tuning.radius * tuning.radius) return false;

	const NpcMind& mind = receiver.GetMind();
	if (mind.CanFight() == false) return false;

	const std::string& a = sender.GetFractionTag();
	const std::string& b = receiver.GetFractionTag();
	if (RelationOf(a, b) != NpcRelation::Friend || RelationOf(b, a) != NpcRelation::Friend) return false;

	for (const NpcRecord& record : message.records)
	{
		if (record.kind != NpcRecordKind::Person) continue;
		if (record.subject == receiver.Id || mind.InCombatWith(record.subject)) return false;
	}

	return Physics::LineTrace(from, to, BodyType::WorldOpaque).hasHit == false;
}

// ── Voices ──────────────────────────────────────────────────────────────────────────────────────────────────────

int NpcDirector::SituationIdOf(const std::string& npcId) const
{
	for (const auto& situation : situations)
	{
		if (situation->FindMember(npcId))
			return situation->Id();
	}
	return 0;
}

// Who says what (18.2): the most important of the barks asked for goes first; a bark is dropped when its speaker or its
// situation spoke a moment ago, when another voice that began lately is within earshot, or when enough barks have started
// in the last second already. The use counts of a bark in this level choose the tier of its line.
void NpcDirector::ArbitrateBarks(double now)
{
	if (barkQueue.empty()) return;

	const NpcBarkTuning& tuning = NpcBarkTuning::Get();

	std::stable_sort(barkQueue.begin(), barkQueue.end(), [](const PendingBark& a, const PendingBark& b) { return a.priority > b.priority; });

	const double keep = std::max({ static_cast<double>(tuning.situationSpacing), static_cast<double>(tuning.npcSpacing),
		static_cast<double>(tuning.overlapTime), static_cast<double>(tuning.globalWindow) });
	voices.erase(std::remove_if(voices.begin(), voices.end(), [&](const Voice& voice) { return now - voice.time > keep; }), voices.end());

	for (const PendingBark& request : barkQueue)
	{
		Npc* npc = request.npc;
		if (npc->CanAct() == false) continue;

		const int situation = SituationIdOf(npc->Id);

		bool allowed = true;
		int started = 0;

		for (const Voice& voice : voices)
		{
			const double age = now - voice.time;

			const bool outranks = request.priority > voice.priority;
			if (voice.npcId == npc->Id && age < tuning.npcSpacing && outranks == false) allowed = false;
			if (situation != 0 && voice.situation == situation && age < tuning.situationSpacing && outranks == false) allowed = false;
			if (voice.npcId != npc->Id && age < tuning.overlapTime && glm::distance(voice.position, npc->Position) <= tuning.overlapRadius && outranks == false) allowed = false;
			if (age < tuning.globalWindow) ++started;
		}

		if (started >= tuning.globalCap) allowed = false;
		if (allowed == false) continue;

		BarkEntry entry;
		entry.time = now;
		entry.npcId = npc->Id;
		entry.bark = request.bark;
		entry.tier = tuning.TierForUse(barkUses[request.bark]++);
		entry.event = NpcBarkTuning::EventFor(npc->GetProfile().voice, request.bark, entry.tier);

		npc->Speak(entry.event);

		Voice voice;
		voice.npcId = npc->Id;
		voice.position = npc->Position;
		voice.time = now;
		voice.situation = situation;
		voice.priority = request.priority;
		voices.push_back(std::move(voice));

		barkLog.push_back(std::move(entry));
		if (barkLog.size() > 128)
			barkLog.erase(barkLog.begin(), barkLog.begin() + 32);
	}

	barkQueue.clear();
}

// ── Save and load ───────────────────────────────────────────────────────────────────────────────────────────────

void NpcDirector::Serialize(json& target)
{
	Entity::Serialize(target);

	const double now = Time::GameTime;

	json data;
	data["nextSituationId"] = nextSituationId;
	data["nextStatusId"] = nextStatusId;

	json statusList = json::array();
	for (const TargetStatus& status : statuses)
	{
		json item;
		item["id"] = status.id;
		item["subject"] = status.subject;
		item["phase"] = static_cast<int>(status.phase);
		item["sinceAge"] = now - status.since;
		item["lostAge"] = status.lostSince < 0.0 ? -1.0 : now - status.lostSince;
		item["newsAge"] = now - status.newsAt;
		item["members"] = status.members;
		statusList.push_back(std::move(item));
	}
	data["statuses"] = std::move(statusList);

	json situationList = json::array();
	for (const auto& situation : situations)
		situationList.push_back(situation->Serialize(now));
	data["situations"] = std::move(situationList);

	json messageList = json::array();
	for (const NpcMessage& message : pending)
	{
		json item = message;
		item["sentAt"] = now - message.sentAt;
		item["deliverAt"] = message.deliverAt - now;
		item["records"] = NpcMemory::RecordsToJson(message.records, now);
		messageList.push_back(std::move(item));
	}
	data["pending"] = std::move(messageList);

	json floorList = json::array();
	for (const AreaFloor& floor : floors)
	{
		json item;
		item["type"] = floor.type;
		item["zone"] = floor.zone;
		item["center"] = floor.center;
		item["radius"] = floor.radius;
		item["level"] = floor.level;
		item["then"] = floor.then;
		item["remaining"] = floor.until < 0.0 ? -1.0 : floor.until - now;
		floorList.push_back(std::move(item));
	}
	data["floors"] = std::move(floorList);
	data["alarmsRung"] = alarmsRung;
	data["barkUses"] = barkUses;
	data["relations"] = relations;
	data["standing"] = standing;
	data["likeness"] = likeness;
	data["unnatural"] = unnatural;
	data["bellsCalled"] = bellsCalled;

	json applied = json::object();
	for (const auto& entry : crimesApplied)
		applied[entry.first] = now - entry.second;
	data["crimesApplied"] = std::move(applied);

	target["npcDirector"] = std::move(data);
}

void NpcDirector::Deserialize(json& source)
{
	Entity::Deserialize(source);

	situations.clear();
	statuses.clear();
	pending.clear();
	floors.clear();
	barkQueue.clear();
	voices.clear();
	barkLog.clear();
	barkUses.clear();
	relations.clear();
	standing.clear();
	likeness.clear();
	unnatural.clear();
	crimesApplied.clear();
	bellsCalled.clear();

	if (source.contains("npcDirector") == false) return;

	const json& data = source["npcDirector"];
	const double now = Time::GameTime;

	nextSituationId = data.value("nextSituationId", 1);
	nextStatusId = data.value("nextStatusId", 1);
	alarmsRung = data.value("alarmsRung", 0);
	barkUses = data.value("barkUses", std::map<std::string, int>());
	relations = data.value("relations", std::map<std::string, std::string>());
	standing = data.value("standing", std::map<std::string, std::map<std::string, float>>());
	likeness = data.value("likeness", std::map<std::string, std::string>());
	unnatural = data.value("unnatural", std::map<std::string, int>());
	bellsCalled = data.value("bellsCalled", std::vector<std::string>());

	for (const auto& entry : data.value("crimesApplied", json::object()).items())
		crimesApplied[entry.key()] = now - entry.value().get<double>();

	for (const json& item : data.value("floors", json::array()))
	{
		AreaFloor floor;
		floor.type = item.value("type", NpcAreaEvent::BodyFound);
		floor.zone = item.value("zone", std::string());
		floor.center = item.value("center", glm::vec3(0.0f));
		floor.radius = item.value("radius", 30.0f);
		floor.level = item.value("level", NpcAlert::Wary);
		floor.then = item.value("then", NpcAlert::Wary);

		const double remaining = item.value("remaining", -1.0);
		floor.until = remaining < 0.0 ? -1.0 : now + remaining;
		floors.push_back(floor);
	}

	for (const json& item : data.value("situations", json::array()))
	{
		const SituationKind kind = item.value("kind", SituationKind::Investigate);
		const std::string subject = item.value("subject", std::string());
		const int id = item.value("id", 0);

		std::unique_ptr<NpcSituation> situation = MakeSituation(kind, subject, id);

		situation->Deserialize(item, now);
		situations.push_back(std::move(situation));
	}

	for (const json& item : data.value("statuses", json::array()))
	{
		TargetStatus status;
		status.id = item.value("id", 0);
		status.subject = item.value("subject", std::string());
		status.phase = item.value("phase", 0) == 0 ? TargetPhase::Combat : TargetPhase::Hunting;
		status.since = now - item.value("sinceAge", 0.0);
		const double lostAge = item.value("lostAge", -1.0);
		status.lostSince = lostAge < 0.0 ? -1.0 : now - lostAge;
		status.newsAt = now - item.value("newsAge", 0.0);
		status.members = item.value("members", std::vector<std::string>());
		statuses.push_back(std::move(status));
	}

	for (const json& item : data.value("pending", json::array()))
	{
		NpcMessage message = item.get<NpcMessage>();
		message.sentAt = now - message.sentAt;
		message.deliverAt = now + message.deliverAt;
		message.records = NpcMemory::RecordsFromJson(item.value("records", json::array()), now);
		pending.push_back(std::move(message));
	}
}

// ── Debug panel ─────────────────────────────────────────────────────────────────────────────────────────────────

void NpcDirector::UpdateDebugUI()
{
	if (situations.empty() && statuses.empty() && pending.empty() && floors.empty() && barkLog.empty()) return;

	const double now = Time::GameTime;

	ImGui::Begin("npc director");

	ImGui::Text("%d NPCs, %d messages on the way", static_cast<int>(npcs.size()), static_cast<int>(pending.size()));

	for (const AreaFloor& floor : floors)
	{
		ImGui::Text("floor %s round %.0f %.0f %.0f (%.0f m): %s%s", floor.type == NpcAreaEvent::Alarm ? "alarm" : (floor.type == NpcAreaEvent::BodyFound ? "body" : "event"),
			floor.center.x, floor.center.y, floor.center.z, floor.radius, NpcAlertName(floor.level),
			floor.until < 0.0 ? ", for good" : (std::string(", ") + std::to_string(static_cast<int>(std::max(0.0, floor.until - now))) + " s").c_str());
	}

	if (barkLog.empty() == false)
	{
		const BarkEntry& last = barkLog.back();
		ImGui::Text("last bark: %s (%s, t%d) %.1f s ago", last.bark.c_str(), last.npcId.c_str(), last.tier, now - last.time);
	}

	static const char* const phaseNames[] = { "combat", "hunting" };
	for (const TargetStatus& status : statuses)
	{
		ImGui::Text("status of %s: %s for %.0f s (lost for %.0f s, news %.0f s old%s), %d NPCs", status.subject.c_str(), phaseNames[static_cast<int>(status.phase)],
			now - status.since, status.lostSince < 0.0 ? 0.0 : now - status.lostSince, now - status.newsAt, status.lost ? ", lost" : "", static_cast<int>(status.members.size()));
	}

	for (const auto& situation : situations)
	{
		ImGui::Separator();
		ImGui::Text("%s of %s: %s", SituationKindName(situation->Kind()), situation->Subject().c_str(), situation->Describe(now).c_str());

		for (const SituationMember& member : situation->Members())
			ImGui::Text("  %s: %s", member.npcId.c_str(), NpcRoleName(member.order.role));
	}

	ImGui::End();
}

REGISTER_ENTITY(NpcDirector, "npc_director")
