#pragma once

#include <string>
#include <json.hpp>

class NpcBase;

// What an NPC is doing: Combat, Investigation or Job. NpcBase::SelectState picks one, and only that one is updated.
class NpcState
{
public:
	NpcState(NpcBase* owner) { this->owner = owner; }
	virtual ~NpcState() = default;

	virtual void Enter() {} // he starts with it or comes back to it
	virtual void Exit() {} // he does something else now
	virtual void Update(float deltaTime) = 0; // AsyncUpdate: other NPCs may only be read
	virtual void LateUpdate() {} // here other NPCs can be changed

	virtual nlohmann::json Serialize() { return nlohmann::json::object(); }
	virtual void Deserialize(nlohmann::json& data) {}

	virtual std::string GetDebugText() const = 0;

	NpcBase* owner = nullptr;
};
