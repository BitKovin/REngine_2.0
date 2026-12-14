#include "NpcSituation.h"

#include "CombatCoordinator.h"
#include "../NpcBase.h"

#include <algorithm>
#include <cstdio>
#include <limits>

// ── Base ────────────────────────────────────────────────────────────────────────────────────────────────────────

const SituationMember* NpcSituation::FindMember(const std::string& npcId) const
{
	for (const SituationMember& member : members)
	{
		if (member.npcId == npcId) return &member;
	}
	return nullptr;
}

SituationMember* NpcSituation::FindMember(const std::string& npcId)
{
	return const_cast<SituationMember*>(static_cast<const NpcSituation*>(this)->FindMember(npcId));
}

NpcOrder NpcSituation::OrderOf(const std::string& npcId) const
{
	const SituationMember* member = FindMember(npcId);
	return member ? member->order : NpcOrder();
}

void NpcSituation::Join(const std::string& npcId)
{
	SituationMember member;
	member.npcId = npcId;
	members.push_back(std::move(member));
}

void NpcSituation::Leave(const std::string& npcId)
{
	members.erase(std::remove_if(members.begin(), members.end(),
		[&](const SituationMember& member) { return member.npcId == npcId; }), members.end());
}

void NpcSituation::Absorb(const NpcSituation& other)
{
	for (const SituationMember& incoming : other.members)
	{
		if (FindMember(incoming.npcId) != nullptr) continue;

		SituationMember member;
		member.npcId = incoming.npcId;
		member.alarmPosition = incoming.alarmPosition;

		const NpcRole role = incoming.order.role;
		const bool taken = std::any_of(members.begin(), members.end(), [&](const SituationMember& m) { return m.order.role == role; });
		member.order.role = taken ? NpcRole::None : role;
		members.push_back(std::move(member));
	}
}

json NpcSituation::Serialize(double now) const
{
	json data;
	data["kind"] = kind;
	data["subject"] = subject;
	data["id"] = id;
	data["statusId"] = statusId;

	json list = json::array();
	for (const SituationMember& member : members)
	{
		json item;
		item["npcId"] = member.npcId;
		item["role"] = member.order.role;
		item["claim"] = member.claim;
		item["alarmPosition"] = member.alarmPosition;
		list.push_back(std::move(item));
	}
	data["members"] = std::move(list);

	return data;
}

void NpcSituation::Deserialize(const json& data, double now)
{
	members.clear();
	statusId = data.value("statusId", 0);

	for (const json& item : data.value("members", json::array()))
	{
		SituationMember member;
		member.npcId = item.value("npcId", std::string());
		member.order.role = item.value("role", NpcRole::None);
		member.claim = item.value("claim", -1);
		member.alarmPosition = item.value("alarmPosition", glm::vec3(0.0f));
		members.push_back(std::move(member));
	}
}
