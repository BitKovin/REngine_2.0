#pragma once

#include <Entity.h>
#include <Navigation/Navigation.hpp>
#include <InteractionSystem/IInteractive.h>

#include "IDoor.h"

// interactable_door: a door made of brushes. It turns around its Position (the origin of the entity) and opens away
// from the one who opens it, so it opens both ways. NPCs open it too, and it closes behind them.
// Paired doors ("target" of one is the name of the other) open and close together.
class InteractableDoor : public Entity, public IInteractive, public IDoor
{
public:

	InteractableDoor();

	float openAngle = 90.0f; // degrees, the same to both sides

	std::string pairedDoorName; // one of the two doors is enough to have it

	void FromData(EntityData data) override;

	void Start() override;

	void Update() override;

	void UpdatePhysics() override {} // Position stays the hinge, it doesn't follow the body

	void Destroy() override;

	void Serialize(json& target) override;
	void Deserialize(json& source) override;

	bool IsDoorOpen() const override { return isOpen; }
	void OpenFromPosition(vec3 requesterPosition) override;
	void CloseDoor();

	void OnBodyEntered(Body* body, Entity* entity) override;
	void OnBodyExited(Body* body, Entity* entity) override;

	void Interact(Entity* interactingEntity) override;

private:

	const float openSpeed = 90.0f; // degrees per second

	bool isOpen = false;

	float doorRotation = 0.0f;
	float targetDoorRotation = 0.0f;

	bool pendingClose = false;
	Delay pendingCloseDelay = Delay();

	BoundingBox closedBounds;

	dtObstacleRef obstacleRef = 0;
	bool obstacleDirty = false;

	// The brushes are built in world space, so a turn around the hinge moves their origin too.
	vec3 GetBrushPosition(float rotation) const;

	void UpdateRotation();
	void UpdateTransform();
	void UpdateObstacle();

	void CloseWithDelay(float delay);

	bool IsPairedWith(const InteractableDoor& other) const;

	// This door and the ones paired with it.
	std::vector<InteractableDoor*> GetDoorsToMove();

	// Only this door, without the paired one.
	void OpenSelf(vec3 requesterPosition);
	void CloseSelf();

};
