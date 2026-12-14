// The director itself (NPC_AI_DESIGN.md §4, §7 and §10): the frame of it, the NPCs and the situations it keeps, the requests
// and the barks it takes from them, the voices, the save and the debug panel. NpcBase sends and delivers their messages.

#include "CombatCoordinator.h"

#include "../AlarmPoint.h"
#include "../AreaZone.h"
#include "../NpcBase.h"
#include "../NpcPerf.h"
#include "../Skills/PanicCrowd.h"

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
		case SituationKind::Combat: return std::make_unique<CombatSituation>(subject, id);
		default: return std::make_unique<SearchSituation>(subject, id);
		}
	}
}

CombatCoordinator::CombatCoordinator()
{
	ClassName = "combat_coordinator";
	SaveGame = true;

	// No message of the level before this one is on its way.
	NpcBase::SetPendingMessages({});

	// No crowd of the level before this one runs: the crowds are not saved.
	PanicCrowd::Clear();
}

CombatCoordinator::~CombatCoordinator()
{
	if (instance == this)
		instance = nullptr;
}

CombatCoordinator& CombatCoordinator::Ensure()
{
	if (instance != nullptr && Level::Current != nullptr && Level::Current->FindEntityWithId(instance->Id) == instance)
		return *instance;

	CombatCoordinator* director = static_cast<CombatCoordinator*>(LevelObjectFactory::instance().create("combat_coordinator"));
	director->Name = "npcDirector";
	Level::Current->AddEntity(director);
	director->Start();
	return *director;
}

void CombatCoordinator::Start()
{
	Entity::Start();
	instance = this;
}

void CombatCoordinator::LateUpdate()
{
	ZoneScopedN("CombatCoordinator::Step");
	Step(Time::GameTime, Time::DeltaTimeF);
}

// ── NPCs ────────────────────────────────────────────────────────────────────────────────────────────────────────

void CombatCoordinator::Register(NpcBase* npc)
{
	if (std::find(npcs.begin(), npcs.end(), npc) == npcs.end())
		npcs.push_back(npc);
}

void CombatCoordinator::Unregister(NpcBase* npc)
{
	if (instance == nullptr) return;

	std::vector<NpcBase*>& list = instance->npcs;
	list.erase(std::remove(list.begin(), list.end(), npc), list.end());
}

NpcBase* CombatCoordinator::FindActing(const std::string& npcId) const
{
	for (NpcBase* npc : npcs)
	{
		if (npc->Id == npcId)
			return npc->CanAct() ? npc : nullptr;
	}
	return nullptr;
}

// ── Reading ─────────────────────────────────────────────────────────────────────────────────────────────────────

bool CombatCoordinator::FindMembership(const std::string& npcId, SituationKind kind, Membership& membership) const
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

bool CombatCoordinator::FindOrder(const std::string& npcId, SituationKind kind, NpcOrder& order, std::string& subject)
{
	Membership membership;
	if (instance == nullptr || instance->FindMembership(npcId, kind, membership) == false) return false;

	order = membership.order;
	subject = membership.situation->Subject();
	return true;
}

void CombatCoordinator::MembershipsOf(const std::string& npcId, std::vector<std::pair<SituationKind, std::string>>& out) const
{
	for (const auto& situation : situations)
	{
		if (situation->FindMember(npcId))
			out.emplace_back(situation->Kind(), situation->Subject());
	}
}

bool CombatCoordinator::IsMember(const std::string& npcId, SituationKind kind, const std::string& subject) const
{
	return FindSituationOf(npcId, kind, subject) != nullptr;
}

const NpcSituation* CombatCoordinator::FindSituation(SituationKind kind, const std::string& subject) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject)
			return situation.get();
	}
	return nullptr;
}

const NpcSituation* CombatCoordinator::FindSituation(SituationKind kind, const std::string& subject, int statusId) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject && situation->StatusId() == statusId)
			return situation.get();
	}
	return nullptr;
}

const NpcSituation* CombatCoordinator::FindSituationOf(const std::string& npcId, SituationKind kind, const std::string& subject) const
{
	for (const auto& situation : situations)
	{
		if (situation->Kind() == kind && situation->Subject() == subject && situation->FindMember(npcId) != nullptr)
			return situation.get();
	}
	return nullptr;
}

NpcSituation* CombatCoordinator::FindSituationMutable(SituationKind kind, const std::string& subject, int statusId)
{
	return const_cast<NpcSituation*>(FindSituation(kind, subject, statusId));
}

NpcSituation* CombatCoordinator::FindSituationOfMutable(const std::string& npcId, SituationKind kind, const std::string& subject)
{
	return const_cast<NpcSituation*>(FindSituationOf(npcId, kind, subject));
}

const NpcRecord* CombatCoordinator::Freshest(const NpcSituation& situation) const
{
	const NpcRecord* best = nullptr;

	for (const SituationMember& member : situation.Members())
	{
		NpcBase* npc = FindActing(member.npcId);
		if (npc == nullptr) continue;

		// A person, or the body that is what the situation is round: whichever the member knows of, the newest. Else the event it is
		// round (a friend in trouble).
		const NpcMemory& memory = npc->GetMind().memory;
		const NpcRecord* record = memory.Find(situation.Subject(), NpcRecordKind::Person);
		const NpcRecord* body = memory.Find(situation.Subject(), NpcRecordKind::Body);
		if (body != nullptr && (record == nullptr || body->time > record->time))
			record = body;
		if (record == nullptr)
			record = memory.Find(situation.Subject(), NpcRecordKind::Event);

		if (record != nullptr && (best == nullptr || record->time > best->time))
			best = record;
	}

	return best;
}

// ── The step ────────────────────────────────────────────────────────────────────────────────────────────────────

void CombatCoordinator::Step(double now, float dt)
{
	NpcPerf::Scope cost(NpcPerf::Layer::Director);

	CollectFromNpcs(now);
	StepSituations(now, dt);
	StepStatuses(now);
	ArbitrateBarks(now);

	// An alarm, or a claim, that has run out is gone.
	alarms.erase(std::remove_if(alarms.begin(), alarms.end(),
		[&](const AreaAlarm& alarm) { return now >= alarm.until; }), alarms.end());
	claims.erase(std::remove_if(claims.begin(), claims.end(),
		[&](const WalkerClaim& claim) { return now >= claim.until; }), claims.end());
}

NpcSituation& CombatCoordinator::OpenSituation(SituationKind kind, const std::string& subject, int statusId)
{
	situations.push_back(MakeSituation(kind, subject, nextSituationId++));
	situations.back()->SetStatusId(statusId);

	return *situations.back();
}

// What the NPCs queued on their own threads: requests are handled at once (NpcBase::SendMessages takes their messages).
void CombatCoordinator::CollectFromNpcs(double now)
{
	// Copied: a request can change who is registered (nothing does yet, but the loop must not care).
	const std::vector<NpcBase*> list = npcs;

	for (NpcBase* npc : list)
	{
		NpcOutbox& outbox = npc->mind.outbox;

		// Off means off: whoever cannot act asks for nothing, not even for what it queued just before.
		if (npc->CanAct() == false)
		{
			outbox.barks.clear();
			outbox.requests.clear();
			continue;
		}

		for (const NpcBarkRequest& bark : outbox.barks)
		{
			PendingBark pending;
			pending.npc = npc;
			pending.bark = bark.bark;
			barkQueue.push_back(std::move(pending));
		}

		const std::vector<NpcRequest> requests = std::move(outbox.requests);
		outbox.barks.clear();
		outbox.requests.clear();

		for (const NpcRequest& request : requests)
			HandleRequest(*npc, request, now);
	}
}

void CombatCoordinator::HandleRequest(NpcBase& npc, const NpcRequest& request, double now)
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

	case NpcRequestType::RaiseAlarm:
		RingAlarm(npc, request, now);
		break;

	case NpcRequestType::Claim:
		Claim(npc, request.position, now);
		break;

	case NpcRequestType::WakeBody:
	{
		// Somebody shakes a body awake: the one that lies there (it cannot act, so it is not looked for among those who can).
		for (NpcBase* other : npcs)
		{
			if (other->Id == request.subject && other->IsUnconscious())
				other->WakeUp();
		}
		break;
	}
	}
}

// The walker keeps its claim fresh while it walks, and the claim follows the place as the news of it moves; a place somebody else holds
// stays theirs. A claim of a walker that can no longer act counts for nothing.
void CombatCoordinator::Claim(const NpcBase& npc, const glm::vec3& spot, double now)
{
	for (WalkerClaim& claim : claims)
	{
		// A claim of a walker that can no longer act is not "somebody else holds it".
		if (FindActing(claim.npcId) == nullptr) continue;

		if (now >= claim.until || glm::distance(claim.spot, spot) > ClaimReach) continue;

		if (claim.npcId == npc.Id)
		{
			claim.spot = spot;
			claim.until = now + ClaimTime;
		}
		return;
	}

	WalkerClaim claim;
	claim.spot = spot;
	claim.npcId = npc.Id;
	claim.until = now + ClaimTime;
	claims.push_back(std::move(claim));
}

std::string CombatCoordinator::WalkerAt(const glm::vec3& place, double now) const
{
	for (const WalkerClaim& claim : claims)
	{
		// A claim of a walker that is gone or cannot act is not a place somebody holds.
		if (FindActing(claim.npcId) == nullptr) continue;

		if (now < claim.until && glm::distance(claim.spot, place) <= ClaimReach)
			return claim.npcId;
	}
	return std::string();
}

// ── Voices ──────────────────────────────────────────────────────────────────────────────────────────────────────

int CombatCoordinator::SituationIdOf(const std::string& npcId) const
{
	for (const auto& situation : situations)
	{
		if (situation->FindMember(npcId))
			return situation->Id();
	}
	return 0;
}

// Who says what (18.2): a bark is dropped when its speaker said the same line a moment ago, or when another voice close by began
// lately. A new line of the same speaker cuts its last one short.
// The use counts of a bark in this level choose the tier of its line.
void CombatCoordinator::ArbitrateBarks(double now)
{
	if (barkQueue.empty()) return;

	const NpcBarkTuning& tuning = NpcBarkTuning::Get();

	const double keep = std::max({ static_cast<double>(tuning.npcSpacing), static_cast<double>(tuning.overlapTime) });
	voices.erase(std::remove_if(voices.begin(), voices.end(), [&](const Voice& voice) { return now - voice.time > keep; }), voices.end());

	for (const PendingBark& request : barkQueue)
	{
		NpcBase* npc = request.npc;
		if (npc->CanAct() == false) continue;

		bool allowed = true;

		for (const Voice& voice : voices)
		{
			const double age = now - voice.time;

			if (voice.npcId == npc->Id && voice.bark == request.bark && age < tuning.npcSpacing) allowed = false;
			if (voice.npcId != npc->Id && age < tuning.overlapTime && glm::distance(voice.position, npc->Position) <= tuning.overlapRadius) allowed = false;
		}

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
		voice.bark = request.bark;
		voice.position = npc->Position;
		voice.time = now;
		voices.push_back(std::move(voice));

		barkLog.push_back(std::move(entry));
		if (barkLog.size() > 128)
			barkLog.erase(barkLog.begin(), barkLog.begin() + 32);
	}

	barkQueue.clear();
}

int CombatCoordinator::PendingMessages() const
{
	return static_cast<int>(NpcBase::PendingMessages().size());
}

// ── Save and load ───────────────────────────────────────────────────────────────────────────────────────────────

void CombatCoordinator::Serialize(json& target)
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
	for (const NpcMessage& message : NpcBase::PendingMessages())
	{
		json item = message;
		item["sentAt"] = now - message.sentAt;
		item["deliverAt"] = message.deliverAt - now;
		item["records"] = NpcMemory::RecordsToJson(message.records, now);
		messageList.push_back(std::move(item));
	}
	data["pending"] = std::move(messageList);

	json alarmList = json::array();
	for (const AreaAlarm& alarm : alarms)
	{
		json item;
		item["centre"] = alarm.centre;
		item["radius"] = alarm.radius;
		item["remaining"] = alarm.until - now;
		alarmList.push_back(std::move(item));
	}
	data["alarms"] = std::move(alarmList);
	data["alarmsRung"] = alarmsRung;
	data["barkUses"] = barkUses;
	data["relations"] = relations;
	data["bellsCalled"] = bellsCalled;

	target["npcDirector"] = std::move(data);
}

void CombatCoordinator::Deserialize(json& source)
{
	Entity::Deserialize(source);

	situations.clear();
	statuses.clear();
	NpcBase::SetPendingMessages({});
	PanicCrowd::Clear();
	alarms.clear();
	barkQueue.clear();
	voices.clear();
	barkLog.clear();
	barkUses.clear();
	relations.clear();
	bellsCalled.clear();

	if (source.contains("npcDirector") == false) return;

	const json& data = source["npcDirector"];
	const double now = Time::GameTime;

	nextSituationId = data.value("nextSituationId", 1);
	nextStatusId = data.value("nextStatusId", 1);
	alarmsRung = data.value("alarmsRung", 0);
	barkUses = data.value("barkUses", std::map<std::string, int>());
	relations = data.value("relations", std::map<std::string, std::string>());
	bellsCalled = data.value("bellsCalled", std::vector<std::string>());

	for (const json& item : data.value("alarms", json::array()))
	{
		AreaAlarm alarm;
		alarm.centre = item.value("centre", glm::vec3(0.0f));
		alarm.radius = item.value("radius", 30.0f);
		alarm.until = now + item.value("remaining", 0.0);
		alarms.push_back(alarm);
	}

	for (const json& item : data.value("situations", json::array()))
	{
		const SituationKind kind = item.value("kind", SituationKind::Search);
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

	std::vector<NpcMessage> pending;
	for (const json& item : data.value("pending", json::array()))
	{
		NpcMessage message = item.get<NpcMessage>();
		message.sentAt = now - message.sentAt;
		message.deliverAt = now + message.deliverAt;
		message.records = NpcMemory::RecordsFromJson(item.value("records", json::array()), now);
		pending.push_back(std::move(message));
	}
	NpcBase::SetPendingMessages(std::move(pending));
}

// ── Debug panel ─────────────────────────────────────────────────────────────────────────────────────────────────

void CombatCoordinator::UpdateDebugUI()
{
	const std::vector<NpcMessage>& pending = NpcBase::PendingMessages();

	if (situations.empty() && statuses.empty() && pending.empty() && alarms.empty() && barkLog.empty() && PanicCrowd::Crowds().empty()) return;

	const double now = Time::GameTime;

	ImGui::Begin("npc director");

	ImGui::Text("%d NPCs, %d messages on the way", static_cast<int>(npcs.size()), static_cast<int>(pending.size()));

	for (const AreaAlarm& alarm : alarms)
	{
		ImGui::Text("alarm round %.0f %.0f %.0f (%.0f m): %.0f s left", alarm.centre.x, alarm.centre.y, alarm.centre.z, alarm.radius,
			std::max(0.0, alarm.until - now));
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

	for (const auto& entry : PanicCrowd::Crowds())
	{
		ImGui::Separator();
		ImGui::Text("panic of %s: %s", entry.first.c_str(), entry.second.Describe(now).c_str());
	}

	ImGui::End();
}

REGISTER_ENTITY(CombatCoordinator, "combat_coordinator")
