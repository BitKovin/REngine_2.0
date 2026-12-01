#include "NpcDogAnimator.h"

namespace
{
	constexpr const char* DogModel = "GameData/models/enemies/dog/dog.glb";
}

void NpcDogAnimator::LoadAssets()
{
	// The layers of the base all play dog clips; the pistol layer is never used (a dog holds nothing) but the base swaps poses with it.
	locomotion      = AddAnimation(DogModel, "idle");
	pistol          = AddAnimation(DogModel, "idle", false);
	taskAnimation   = AddAnimation(DogModel, "idle", false);
	actionAnimation = AddAnimation(DogModel, "idle", false);

	taskAnimation->StopAnimation();
	actionAnimation->StopAnimation();
}

void NpcDogAnimator::Update()
{
	if (!loaded) return;

	const std::string desired = movementSpeed > 1.0f ? "run" : "idle";

	if (locomotion->currentAnimationData->animationName != desired)
		locomotion->PlayAnimation(desired, true, 0.2f);

	Animator::Update();
}
