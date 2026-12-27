#include "InteractableDoor.h"

#include <BSP/Quake3Bsp.h>
#include <Level.hpp>

InteractableDoor::InteractableDoor()
{
	SaveGame = true;
	Static = false;
	ConvexCollision = true;

	// MainBody: how NPCs find the door on their way. WorldOpaque: blocks sight and sound like a wall.
	DefaultBrushGroup = BodyType::MainBody | BodyType::WorldOpaque;
	DefaultBrushCollisionMask = (BodyType::GroupCollisionTest | BodyType::HitBox) & ~BodyType::World;
}

void InteractableDoor::FromData(EntityData data)
{
	Entity::FromData(data);

	openAngle = glm::abs(data.GetPropertyFloat("openAngle", openAngle));
	pairedDoorName = data.GetPropertyString("target");
}

void InteractableDoor::Start()
{
	Entity::Start();

	if (Drawables.empty())
	{
		Logger::Error("interactable_door '%s' has no brushes", Name.c_str());
		return;
	}

	closedBounds = Drawables[0]->GetBoundingBox();

	for (IDrawMesh* drawable : Drawables)
	{
		const BoundingBox bounds = drawable->GetBoundingBox();

		closedBounds.Min = glm::min(closedBounds.Min, bounds.Min);
		closedBounds.Max = glm::max(closedBounds.Max, bounds.Max);

		if (auto model = dynamic_cast<BSPModelRef*>(drawable))
			model->Static = false; // it moves, so no lightmap
	}

	const vec3 npcAreaSize = closedBounds.Max - closedBounds.Min + vec3(1.0f, 2.0f, 1.0f);

	Body* npcDetectionBody = Physics::CreateBoxBody(this, closedBounds.Center(), npcAreaSize, 1, true, BodyType::Area2, BodyType::CharacterCapsule);
	npcDetectionBody->SetIsSensor(true);
	Bodies.push_back(npcDetectionBody);
}

void InteractableDoor::Update()
{
	if (pendingClose && pendingCloseDelay.Wait() == false)
		CloseDoor();

	UpdateRotation();
	UpdateTransform();

	if (obstacleDirty)
	{
		UpdateObstacle();
		obstacleDirty = false;
	}
}

void InteractableDoor::UpdateRotation()
{
	const float maxStep = openSpeed * Time::DeltaTimeF;

	doorRotation += glm::clamp(targetDoorRotation - doorRotation, -maxStep, maxStep);
}

vec3 InteractableDoor::GetBrushPosition(float rotation) const
{
	return MathHelper::RotateAroundPoint(vec3(0), Position, vec3(0, rotation, 0));
}

void InteractableDoor::UpdateTransform()
{
	const vec3 brushPosition = GetBrushPosition(doorRotation);
	const vec3 brushRotation = vec3(0, doorRotation, 0);

	for (IDrawMesh* drawable : Drawables)
	{
		if (auto model = dynamic_cast<BSPModelRef*>(drawable))
		{
			model->Position = brushPosition;
			model->Rotation = brushRotation;
		}
	}

	Physics::MoveKinematic(LeadBody, brushPosition, brushRotation);
}

// Only an open door is an obstacle: NPCs plan their way through a closed one and open it.
void InteractableDoor::UpdateObstacle()
{
	NavigationSystem::RemoveObstacle(obstacleRef);
	obstacleRef = 0;

	if (isOpen == false) return;

	const BoundingBox openBounds = closedBounds.Transform(GetBrushPosition(targetDoorRotation), vec3(0, targetDoorRotation, 0));

	obstacleRef = NavigationSystem::CreateObstacleBox(openBounds.Min - vec3(0.3f), openBounds.Max + vec3(0.3f));
}

void InteractableDoor::Destroy()
{
	NavigationSystem::RemoveObstacle(obstacleRef);
	obstacleRef = 0;

	Entity::Destroy();
}

bool InteractableDoor::IsPairedWith(const InteractableDoor& other) const
{
	return pairedDoorName.empty() == false && pairedDoorName == other.Name;
}

std::vector<InteractableDoor*> InteractableDoor::GetDoorsToMove()
{
	std::vector<InteractableDoor*> doors = { this };

	for (LevelObject* object : Level::Current->LevelObjects)
	{
		auto other = dynamic_cast<InteractableDoor*>(object);

		if (other == nullptr || other == this || other->Destroyed) continue;

		if (IsPairedWith(*other) || other->IsPairedWith(*this))
			doors.push_back(other);
	}

	return doors;
}

void InteractableDoor::OpenFromPosition(vec3 requesterPosition)
{
	for (InteractableDoor* door : GetDoorsToMove())
		door->OpenSelf(requesterPosition);
}

void InteractableDoor::CloseDoor()
{
	for (InteractableDoor* door : GetDoorsToMove())
		door->CloseSelf();
}

void InteractableDoor::OpenSelf(vec3 requesterPosition)
{
	// where the door goes when it turns by a positive angle
	const vec3 hingeToDoor = closedBounds.Center() - Position;
	const vec3 positiveSide = cross(vec3(0, 1, 0), hingeToDoor);

	const bool requesterOnPositiveSide = dot(requesterPosition - Position, positiveSide) > 0;

	targetDoorRotation = requesterOnPositiveSide ? -openAngle : openAngle;

	isOpen = true;
	pendingClose = false;
	obstacleDirty = true;
}

void InteractableDoor::CloseSelf()
{
	targetDoorRotation = 0.0f;

	isOpen = false;
	pendingClose = false;
	obstacleDirty = true;
}

void InteractableDoor::Interact(Entity* interactingEntity)
{
	if (isOpen)
		CloseDoor();
	else
		OpenFromPosition(interactingEntity->Position);
}

void InteractableDoor::CloseWithDelay(float delay)
{
	// all of them, so that no door closes on an NPC who is still in the other half
	for (InteractableDoor* door : GetDoorsToMove())
	{
		door->pendingClose = true;
		door->pendingCloseDelay.AddDelay(delay);
	}
}

void InteractableDoor::OnBodyEntered(Body* body, Entity* entity)
{
	if (entity->HasTag("npc"))
		CloseWithDelay(2.0f);
}

void InteractableDoor::OnBodyExited(Body* body, Entity* entity)
{
	if (entity->HasTag("npc"))
		CloseWithDelay(1.0f);
}

void InteractableDoor::Serialize(json& target)
{
	Entity::Serialize(target);

	SERIALIZE_FIELD(target, isOpen);
	SERIALIZE_FIELD(target, doorRotation);
	SERIALIZE_FIELD(target, targetDoorRotation);
	SERIALIZE_FIELD(target, pendingClose);
	SERIALIZE_FIELD(target, pendingCloseDelay);
}

void InteractableDoor::Deserialize(json& source)
{
	Entity::Deserialize(source);

	DESERIALIZE_FIELD(source, isOpen);
	DESERIALIZE_FIELD(source, doorRotation);
	DESERIALIZE_FIELD(source, targetDoorRotation);
	DESERIALIZE_FIELD(source, pendingClose);
	DESERIALIZE_FIELD(source, pendingCloseDelay);

	obstacleDirty = true;
}

REGISTER_ENTITY(InteractableDoor, "interactable_door")
