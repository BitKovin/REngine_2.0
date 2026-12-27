#pragma once

#include "../transformPoint.h"
#include <Logger.hpp>
#include <Network/NetworkedEntity.h>

#include <Navigation/Navigation.hpp>

class MovebleBrush : public NetworkedEntity
{
public:

	RS_CLASS_AS(MovebleBrush, Door, Entity);

	RS_EVENT0(OnOpened);
	RS_EVENT0(OnClosed);

	vec3 targetLocation = vec3();

	float time = 1;

	float progress = 0;

	bool open = false;

	// the pivot: the entity origin (the door turns around it and moves from it)
	vec3 offsetPosition = vec3();
	// "Turn by": how far the door has turned when fully open (pitch yaw roll, degrees, the engine's convention of angles)
	vec3 offsetRotation = vec3();

	float oldProgress = 0;

	Delay updateSleepDelay;

	bool useLightmap = false;

	dtObstacleRef obstacleRef = 0;

	MovebleBrush() : NetworkedEntity()
	{
		SaveGame = true;
		ConvexCollision = true;
		Static = false;
		DefaultBrushCollisionMask = BodyType::GroupCollisionTest & ~BodyType::World;
	}

	void Serialize(json& target)
	{

		Entity::Serialize(target);

		SERIALIZE_FIELD(target, open);
		SERIALIZE_FIELD(target, progress);

	}

	void Deserialize(json& source)
	{

		Entity::Deserialize(source);

		DESERIALIZE_FIELD(source, open);
		DESERIALIZE_FIELD(source, progress);

	}

	void FromData(EntityData data)
	{

		Entity::FromData(data);

		time = data.GetPropertyFloat("time", time);

		// "Move by" (positionOffset key): how far the door moves when open, along the world axes
		targetLocation = data.GetPropertyVectorPosition("targetLocation");

		// "Turn by" (rotationOffset key): the turn when open, around the entity origin, after the move. The entity's angles
		// are no longer the turn; a missing key means no turn.
		offsetRotation = data.GetPropertyVectorRotation("rotationOffset");

		useLightmap = data.GetPropertyBool("useLightmap");

		offsetPosition = Position;

	}

	void UpdateObstacle();

	void Start()
	{
		Entity::Start();


		for (auto model : Drawables)
		{
			BSPModelRef* m = (BSPModelRef*)model;

			if (m)
			{
				m->Static = useLightmap;
			}

		}
	}

	void LateUpdate()
	{

		Entity::LateUpdate();

		if (obstacleRef == 0)
		{
			UpdateObstacle();
		}

		if (open)
		{
			progress += Time::DeltaTime / time;
		}
		else
		{
			progress -= Time::DeltaTime / time;
		}

		progress = glm::clamp(progress, 0.0f, 1.0f);

		if (progress == oldProgress && updateSleepDelay.Wait() == false)
		{
			return;
		}

		vec3 startPos = Position;

		Position = lerp(vec3(0.0f), targetLocation, progress);

		Rotation = lerp(vec3(0.0f), offsetRotation, progress);

		Position -= offsetPosition;


		quat rotationQuat = MathHelper::GetRotationQuaternion(offsetRotation);

		Rotation = MathHelper::ToYawPitchRoll(slerp(quat(1.f, 0.f, 0.f, 0.f), rotationQuat, progress));

		rotationQuat = MathHelper::GetRotationQuaternion(Rotation);

		Position = rotationQuat * Position;

		Position += offsetPosition;


		Physics::MoveKinematic(LeadBody, Position, Rotation);

		for (const auto& drawable : Drawables)
		{

			BSPModelRef* model = (BSPModelRef*)drawable;

			model->Position = Position;
			model->Rotation = Rotation;

		}

		UpdateObstacle();


		if (oldProgress != progress)
		{
			updateSleepDelay.AddDelay(0.1);
		}

		oldProgress = progress;
		

	}

	void Open()
	{
		if (open == false)
		{
			open = true;
			updateSleepDelay.AddDelay(0.2);
			OnOpened();
		}
	}
	RS_METHOD(Open, "", "Opens the door");

	void Close()
	{
		if (open == true)
		{
			open = false;
			updateSleepDelay.AddDelay(0.2);
			OnClosed();
		}
	}
	RS_METHOD(Close, "", "Closes the door");

	bool IsOpen() const { return open; }
	RS_PURE_METHOD(IsOpen, "", "True while the door is open or opening");

	void OnAction(string action) 
	{

		Logger::Log(action);

		if (action == "open") Open();
		else if (action == "close") Close();

	}

	void NetSerialize(NetPacket& packet) override 
	{

		packet.WriteBool(open);
		packet.WriteFloat(progress);

	}
	void NetDeserialize(NetPacket& packet) override 
	{

		open = packet.ReadBool();

		float newProgress = packet.ReadFloat();

		if (newProgress > progress + 0.05f || newProgress < progress - 0.05f)
		{
			progress = newProgress;
		}

	}

private:
	 
};
