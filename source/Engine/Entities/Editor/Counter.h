#pragma once

#include "../../Entity.h"

class Counter : public Entity
{
public:

	RS_CLASS_AS(Counter, Counter, Entity);

	RS_EVENT0(OnReached);

	Counter()
	{

		SaveGame = true;

	}

	int num = 0;

	int targetNum = 0;

	std::string target = "";
	std::string eventName = "reached";

	void FromData(EntityData data)
	{

		Entity::FromData(data);

		num = data.GetPropertyFloat("startNum", num);

		targetNum = data.GetPropertyFloat("targetNum", targetNum);

		target = data.GetPropertyString("target", target);
		eventName = data.GetPropertyString("onReached", eventName);

	}

	void CheckNum()
	{

		if (num == targetNum)
		{

			OnReached();

			CallActionOnEveryEntityWithName(target, eventName);

		}

	}

	void Add()
	{
		num++;
		CheckNum();
	}
	RS_METHOD(Add, "", "Counts up by one; fires OnReached when the target number is hit");

	void Subtract()
	{
		num--;
		CheckNum();
	}
	RS_METHOD(Subtract, "", "Counts down by one; fires OnReached when the target number is hit");

	int GetCount() const { return num; }
	RS_PURE_METHOD(GetCount, "", "The current number");

	void OnAction(std::string action)
	{
		
		Entity::OnAction(action);

		if (action == "add") Add();
		else if (action == "sub") Subtract();

	}

	void Serialize(json& target)
	{

		Entity::Serialize(target);

		SERIALIZE_FIELD(target, num);

	}

	void Deserialize(json& source)
	{

		Entity::Deserialize(source);

		DESERIALIZE_FIELD(source, num);

	}

private:

};
