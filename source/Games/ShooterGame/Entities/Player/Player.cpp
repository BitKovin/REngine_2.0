#include "Player.hpp"

#include <Particle/GlobalParticleSystem.hpp>

#include <EngineMain.h>

#include <AiPerception/AiPerceptionSystem.h>

#include "Weapons/WeaponFirearm.h"

#include "RestrictedArea.h"

#include <SaveSystem/GameSaveSystem.h>
#include "../NpcSimulationManager.h"
#include <SpatialSound/SpatialSoundManager.h>

#include "../../UI/General/UiLocationTileDrop.h"

#include <Helpers/LightVisibilityHelper.h>
#include <UUID.hpp>

#include <PauseGameManager.hpp>

#include <Systems/ScoreSystem/ScoreSystem.h>

#include <World/WorldOrientationManager.h>
#include "RemotePlayer.h"

#include <Console/Console.h>
#include <Console/ConsoleRegister.h>

#include <BgfxResetManager.h>

#include <WeaponDefs.h>
#include <set>
#include <PlayerCharacters.h>
#include "../Enemy/Enemies/NpcHumanBase.h"
#include "../../UI/Player/WeaponIconBaker.h"

REGISTER_ENTITY(Player, "player")

Player* Player::Instance = nullptr;

string serializedPlayer = "";

void Player::Start()
{

	if (started) return;


	Camera::ViewmodelFOV = 60;


	Entity::Start();

	playerLight = new PointLight();
	Level::Current->AddEntity(playerLight);
	playerLight->Start();
	playerLight->intensity = 0.1f;
	playerLight->radius = 0;// 10;

	started = true;

	Instance = this;

	observationTarget = AiPerceptionSystem::CreateTarget(Position, Id, { "player" });

	controller.Init(this, Position, 0.4f);
	controller.gravity = 24;
	oldPos = controller.GetPosition();

	controller.crouchHeight = 1.1f;

	ParticleSystem::PreloadSystemAssets("decal_blood");
	ParticleSystem::PreloadSystemAssets("hit_flesh");



	ApplyCharacter(characterId);

	Hud.Init(this);

#ifndef DISTRIBUTION
	// Renders missing or outdated weapon grid icons (development builds only).
	WeaponIconBaker::StartIfNeeded();
#endif



	hitbox = Physics::CreateCharacterBody(this, Position, 0.25f, 1.0f, 0.1f, BodyType::HitBox, BodyType::None);
	hitbox->SetMotionType(JPH::EMotionType::Kinematic);
	//Physics::ExcludedDrawBodies.insert(hitbox);

	//PreloadEntityType("weapon_sword");
	//PreloadEntityType("weapon_twinsword");
	//PreloadEntityType("weapon_pistol");
	//PreloadEntityType("weapon_revolver");
	//PreloadEntityType("weapon_pistol_silent");
	//PreloadEntityType("weapon_shotgun");
	//PreloadEntityType("weapon_tommy");
	//PreloadEntityType("weapon_sniper");
	//PreloadEntityType("weapon_cannon");
	//PreloadEntityType("weapon_swords");
	//PreloadEntityType("weapon_mpsd");
	//PreloadEntityType("weapon_lefthand_empty");
	//PreloadEntityType("weapon_cane");

	// Add weapons based on current weapon system mode
	if (weaponSystemMode == WeaponSystemMode::Inventory)
	{
		// Inventory mode - add weapons to inventory
		Weapon* tempWeapon;
		WeaponSlotData weaponData;
		std::string firstWeaponUUID;

		AddItemToInventory("weapon_pistol"); // Add pistol to inventory first so it's equipped by default
		AddItemToInventory("weapon_shotgun");
		AddItemToInventory("weapon_tommy");
		//AddItemToInventory("weapon_cannon");
		AddItemToInventory("weapon_cane");
		AddItemToInventory("weapon_mpsd");

		/*
		// Add pistol
		tempWeapon = (Weapon*)LevelObjectFactory::instance().create("weapon_pistol");
		weaponData = tempWeapon->GetDefaultData();
		delete tempWeapon;
		firstWeaponUUID = AddItemToInventory("weapon_pistol", weaponData);

		// Add shotgun
		tempWeapon = (Weapon*)LevelObjectFactory::instance().create("weapon_shotgun");
		weaponData = tempWeapon->GetDefaultData();
		delete tempWeapon;
		AddItemToInventory("weapon_shotgun", weaponData);


		// Add tommy gun
		tempWeapon = (Weapon*)LevelObjectFactory::instance().create("weapon_tommy");
		weaponData = tempWeapon->GetDefaultData();
		delete tempWeapon;
		AddItemToInventory("weapon_tommy", weaponData);

		// Add sniper
		tempWeapon = (Weapon*)LevelObjectFactory::instance().create("weapon_sniper");
		weaponData = tempWeapon->GetDefaultData();
		delete tempWeapon;
		AddItemToInventory("weapon_sniper", weaponData);

		// Add offhand weapons to inventory
		WeaponSlotData caneData;
		tempWeapon = (Weapon*)LevelObjectFactory::instance().create("weapon_cane");
		caneData = tempWeapon->GetDefaultData();
		delete tempWeapon;
		AddItemToInventory("weapon_cane", InventoryItemType::OffhandWeapon, caneData);

		// Add dual weapon example (pistol + empty offhand for now)
		WeaponSlotData pistolData, emptyOffhand;
		tempWeapon = (Weapon*)LevelObjectFactory::instance().create("weapon_pistol");
		pistolData = tempWeapon->GetDefaultData();
		delete tempWeapon;

		tempWeapon = (Weapon*)LevelObjectFactory::instance().create("weapon_lefthand_empty");
		emptyOffhand = tempWeapon->GetDefaultData();
		delete tempWeapon;
		AddItemToInventory("pistol_dual", pistolData, emptyOffhand);
		*/

		// Equip first weapon
		if (!firstWeaponUUID.empty())
		{
			SwitchToInventoryItem(firstWeaponUUID, true);
		}
	}
	else
	{
		// Slots mode - use original system
		//AddWeaponByName("weapon_twinsword");
		//AddWeaponByName("weapon_shotgun");
		//AddWeaponByName("weapon_mpsd");
		//AddWeaponByName("weapon_cannon");

		// Offhand weapons for slots mode
		//offhandWeapons.push_back("weapon_cane");
		//desiredOffhandWeapon = 2;
	}

	cameraRotation.y = Rotation.y;

	//Spawn("testGravityController");

	//Spawn("TestSpatialSoundPlayer")->Start();

}

void Player::PostLoadStart()
{

	RemotePlayer* remotePlayer = new RemotePlayer();
	remotePlayer->Position = Position;
	remotePlayer->Rotation = Rotation;
	remotePlayer->referencePlayer = this;
	remotePlayer->LocalProxy = this;

	Level::Current->AddEntity(remotePlayer, true);

	networkProxyId = remotePlayer->networkId;

}

void Player::Heal(float healthToAdd)
{

	if (dead)return;

	Health += healthToAdd;

	Health = glm::clamp(Health, 0.0f, MaxHealth);

}

void Player::UpdateWalkMovement(vec2 input)
{



	if (numTouchingLadders == 1 && moveState != MoveState::OnLadder)
		EnterLadder(input.y);

	switch (moveState)
	{
	case MoveState::Mantling: UpdateMantle();            break;
	case MoveState::OnLadder: UpdateStateLadder(input);  break;
	default:                  UpdateStateGroundAir(input); break;
	}

	bool runAnimation = RunProgress > 0.9 && currentWeapon == nullptr && currentOffhandWeapon == nullptr && IsSliding() == false;

	auto currentAnim = armsMesh->GetAnimationName();

	std::string desiredAnimation = "idle";

	if (runAnimation)
	{
		desiredAnimation = "run";
	}

	if (currentAnim != desiredAnimation)
	{
		armsMesh->PlayAnimation(desiredAnimation, true, 0.2f);
	}
	armsMesh->Update(1);
}

void Player::UpdateStateGroundAir(vec2 input)
{
	// ── Direction vectors ─────────────────────────────────────────────────
	vec3 right = MathHelper::GetRightVector(Camera::rotation);
	vec3 forward = MathHelper::GetForwardVector(vec3(0, Camera::rotation.y, 0));
	if (freeFly) forward = Camera::Forward();

	vec3 wishDir3 = MathHelper::XZ(input.x * right + input.y * forward);
	vec3 movement = input.x * right + input.y * forward;

	velocity = controller.GetVelocity();
	bool onGround = OnGround();

	// ── Auto-detect mantleable ledge ─────────────────────────────────────────
	if (!onGround && velocity.y > -30.0f && (Input::GetAction("jump")->Holding() || input.y > 0.5f))
		TryMantle();

	// If TryMantle() just succeeded this frame, don't run ground/air movement.
	if (IsMantling()) return;

	if (onGround && !IsSliding())
		bobProgress += glm::length(MathHelper::XZ(velocity)) * Time::DeltaTime * 0.60f;

	// ── Slope info ────────────────────────────────────────────────────────
	const vec3& groundNormal = controller.currentGroundNormal;
	vec3  downhillDir;
	float netSlopeAccel;
	GetSlopeInfo(groundNormal, downhillDir, netSlopeAccel);

	// ── Track vertical velocity while airborne ────────────────────────────
	if (!onGround)
		airVerticalVelocity = velocity.y;

	// ─────────────────────────────────────────────────────────────────────
	// LANDING EVENT
	// ─────────────────────────────────────────────────────────────────────
	bool justLanded = onGround && !wasOnGround;
	if (justLanded)
	{
		float fallSpeed = -airVerticalVelocity;
		float slopeSlant = glm::length(vec2(groundNormal.x, groundNormal.z));

		if (fallSpeed > 1.0f && slopeSlant > 0.01f)
		{
			float transferred = fallSpeed * slopeSlant * LandingTransferScale;
			vec3  horVel = MathHelper::XZ(velocity) + downhillDir * transferred;
			velocity.x = horVel.x;
			velocity.z = horVel.z;
			controller.SetVelocity(vec3(horVel.x, controller.GetVelocity().y, horVel.z));
			velocity = controller.GetVelocity();
		}

		if (controller.isCrouched && !IsSliding())
		{
			float horSpeed = glm::length(MathHelper::XZ(velocity));
			if (horSpeed > CrouchSpeed)
				StartSlide(velocity);
		}
	}

	// ─────────────────────────────────────────────────────────────────────
	// CANCEL SLIDE IF AIRBORNE
	// ─────────────────────────────────────────────────────────────────────
	if (IsSliding() && !onGround)
		StopSlide();

	// ─────────────────────────────────────────────────────────────────────
	// CROUCH TOGGLE
	// ─────────────────────────────────────────────────────────────────────
	if (Input::GetAction("crouch")->Pressed())
	{
		if (controller.isCrouched)
		{
			StopSlide();
			controller.UnCrouch();
		}
		else
		{
			float horSpeed = glm::length(MathHelper::XZ(velocity));
			if (onGround && horSpeed > CrouchSpeed)
				StartSlide(velocity);
			else
				controller.Crouch();
		}
	}

	// ─────────────────────────────────────────────────────────────────────
	// AUTO-SLIDE FROM SLOPE
	// ─────────────────────────────────────────────────────────────────────
	if (!IsSliding() && onGround && controller.isCrouched)
	{
		if (ShouldAutoSlide(downhillDir, netSlopeAccel, wishDir3))
			StartSlide(velocity);
	}

	// ─────────────────────────────────────────────────────────────────────
	// MOVEMENT
	// ─────────────────────────────────────────────────────────────────────
	if (IsSliding() && onGround)
	{
		UpdateSlide(input, downhillDir, netSlopeAccel);

		if (!IsSliding() && controller.isCrouched)
		{
			vec3  horVel = MathHelper::XZ(velocity);
			float movingDown = (glm::length(horVel) > 0.1f)
				? glm::dot(glm::normalize(horVel), downhillDir)
				: 0.0f;

			if (netSlopeAccel > 0.0f && movingDown > 0.3f)
				StartSlide(velocity);
		}
	}
	else if (onGround)
	{
		velocity = UpdateGroundVelocity(movement, velocity);
	}
	else
	{
		velocity = UpdateAirVelocity(movement, velocity);
	}

	if (controller.isCrouched)
	{
		slideInterp += Time::DeltaTime * 5.0f;
	}
	else
	{
		slideInterp -= Time::DeltaTime * 5.0f;
	}
	slideInterp = glm::clamp(slideInterp, 0.0f, 1.0f);

	velocity.y = controller.GetVelocity().y;

	if (freeFly)
		velocity = movement * 20.0f;

	controller.SetVelocity(velocity);

	// ─────────────────────────────────────────────────────────────────────
	// JUMP
	// ─────────────────────────────────────────────────────────────────────
	if (Input::GetAction("jump")->PressedBuffered())
	{
		if (dashProgress.Wait() && onGround)
		{
			// Out of a dash: free, and it keeps the full speed of the dash.
			wasDashing = false;
			dashProgress.AddDelay(-1);
			StopSlide();
			controller.SetVelocity(dashVector);
			Jump();
		}
		else if (onGround)
		{
			StopSlide();
			Jump();
		}
		else
		{
			TryMantle();
			if (!IsMantling())
			{
				// The wall comes first, the double jump is for open air.
				const bool canJump = !jumpDelay.Wait();
				TryWallJump();
				if (canJump && !jumpDelay.Wait())
					DoubleJump();
				velocity = controller.GetVelocity();
				dashVector = glm::normalize(dashVector) * 15.0f;
				controller.SetVelocity(velocity);
			}
		}
	}

	// ─────────────────────────────────────────────────────────────────────
	wasOnGround = onGround;
}

void Player::GetSlopeInfo(const vec3& groundNormal,
	vec3& outDownhillDir,
	float& outNetAccel) const
{
	vec3  g = vec3(0.0f, -controller.gravity, 0.0f);
	vec3  slopeForce = g - glm::dot(g, groundNormal) * groundNormal;
	vec3  slopeXZ = MathHelper::XZ(slopeForce);
	float slopeAccel = glm::length(slopeXZ) * SlopeGravityScale;

	outDownhillDir = slopeAccel > 0.01f ? glm::normalize(slopeXZ) : vec3(0.0f);
	outNetAccel = slopeAccel - SlideFriction;
}

// Called once when the player initiates a slide.
// Applies the initial speed boost and starts the crouch.
void Player::StartSlide(const vec3& currentVelocity)
{
	moveState = MoveState::Sliding;

	vec3  horVel = MathHelper::XZ(currentVelocity);
	float speed = glm::length(horVel);

	slideDir = (speed > 0.1f)
		? glm::normalize(horVel)
		: glm::normalize(MathHelper::XZ(MathHelper::GetForwardVector(vec3(0, cameraRotation.y, 0))));

	if (!slideBoostCooldown.Wait())
	{
		vec3 boostedVel = slideDir * (speed + SlideInitialBoost);
		boostedVel.y = currentVelocity.y;
		controller.SetVelocity(boostedVel);
		slideBoostCooldown.AddDelay(SlideBoostCooldownTime);
	}

	controller.Crouch();
}

// Called when the slide should end for any reason.
// Does NOT modify velocity — momentum carries over naturally.
void Player::StopSlide()
{
	if (IsSliding())
		moveState = MoveState::Default;
}

bool Player::ShouldAutoSlide(const vec3& downhillDir, float netSlopeAccel,
	const vec3& wishDir) const
{
	if (netSlopeAccel < SlopeTriggerThreshold) return false;
	if (glm::length(downhillDir) < 0.01f)     return false;

	// Check 2: current velocity must not be going significantly uphill.
	vec3  horVel = MathHelper::XZ(velocity);
	float velLen = glm::length(horVel);

	if (velLen < 1.0f) return false;

	if (velLen > 0.2f)
	{
		float velDownhill = glm::dot(glm::normalize(horVel), downhillDir);
		if (velDownhill < -0.3f)  // moving more than ~17° into the uphill side
			return false;
	}

	// Check 3: input alignment.  Skip if no input (let slope pull freely).
	float wishLen = glm::length(wishDir);
	if (wishLen > 0.1f)
	{
		float inputDownhill = glm::dot(glm::normalize(wishDir), downhillDir);
		if (inputDownhill < SlideInputAlignment)  // tighter than 45° cone
			return false;
	}

	return true;
}

// Stages:
//   1. Apply slope-projected gravity (acceleration on downhill, drag on uphill).
//   2. Apply friction (higher multiplier when going uphill).
//   3. Gently steer velocity toward WASD input without adding speed.
//   4. End slide when speed drops below CrouchSpeed.
// ---------------------------------------------------------------------------
void Player::UpdateSlide(vec2 input, const vec3& downhillDir, float netSlopeAccel)
{
	vec3  horVel = MathHelper::XZ(velocity);
	float speed = glm::length(horVel);

	if (speed > 0.1f)
		slideDir = glm::normalize(horVel);

	vec3 right = MathHelper::GetRightVector(Camera::rotation);
	vec3 fwd = MathHelper::GetForwardVector(vec3(0, cameraRotation.y, 0));
	vec3 wishXZ = MathHelper::XZ(input.x * right + input.y * fwd);

	float rawSlopeAccel = 0;

	if (dot(wishXZ, normalize(downhillDir)) > -0.0 || length(input) < 0.5)
	{
		// ── 1. Slope gravity ──────────────────────────────────────────────────
		float rawSlopeAccel = netSlopeAccel + SlideFriction;
		if (glm::length(downhillDir) > 0.01f)
			horVel += downhillDir * (rawSlopeAccel * SlopeGravityScale * Time::DeltaTimeF);
	}

	// ── 2. Friction ───────────────────────────────────────────────────────
	// Heading uphill → more friction so the player actually slows down.
	float frictionMul = 1.0f;
	if (glm::length(downhillDir) > 0.01f && speed > 0.01f)
	{
		float uphillDot = glm::dot(slideDir, -downhillDir); // +1 = pure uphill
		frictionMul += glm::max(0.0f, uphillDot) * 2.0f;
	}

	float newSpeed = glm::max(0.0f, glm::length(horVel) - SlideFriction * frictionMul * Time::DeltaTimeF);
	horVel = (glm::length(horVel) > 0.01f) ? glm::normalize(horVel) * newSpeed : vec3(0.0f);

	// ── 3. Steering ───────────────────────────────────────────────────────
	if (newSpeed > 0.1f)
	{

		if (glm::length(wishXZ) > 0.01f)
		{
			vec3 wishDir = glm::normalize(wishXZ);

			// ── 4. Cancel if player pushes significantly against the slide ──
			// "Significantly" means the input opposes the current slide dir
			// strongly enough — the player wants to stop sliding and walk.
			if (glm::dot(wishDir, slideDir) < SlideCancelAlignment)
			{
				StopSlide();
				velocity.x = horVel.x;
				velocity.z = horVel.z;
				return;
			}

			vec3 steered = glm::normalize(
				glm::mix(glm::normalize(horVel), wishDir, SlideSteerStrength * Time::DeltaTimeF)
			);
			horVel = steered * newSpeed;
		}
	}

	velocity.x = horVel.x;
	velocity.z = horVel.z;

	// ── 5. End by speed ───────────────────────────────────────────────────
	if (newSpeed < CrouchSpeed && rawSlopeAccel == 0)
		StopSlide();
}

void Player::Launch(const vec3& launchVelocity, bool postKickFloat)
{
	if (dead || IsMantling())
		return;

	if (IsOnLadder())
		ExitLadder();

	StopSlide();
	slam.Cancel();

	launch.ApplyBallistic(controller, launchVelocity, LaunchTuning::PlayerGravityScale, postKickFloat);
	velocity = launchVelocity;

	// Same as Jump(): keeps the ground check from holding the player down right after leaving the floor.
	jumpDelay.AddDelay(0.3);
}

void Player::OnFinisherThrow()
{
	stamina = std::min(stamina + 1.0f, MaxStamina);
	airJumps = 1;
	Heal(LaunchTuning::FinishPlayerHealth);
}

void Player::DoubleJump()
{
	if (dead || freeFly || airJumps <= 0) return;
	airJumps--;

	controller.UnCrouch();

	// Out of a dash in the air: the dash ends here and its speed stays.
	vec3 velocity = controller.GetVelocity();
	if (dashProgress.Wait())
	{
		wasDashing = false;
		dashProgress.AddDelay(-1);
		velocity = dashVector;
	}

	// Always the same lift, however fast the player falls. A faster rise (a launch) is not cut short.
	velocity.y = std::max(velocity.y, DoubleJumpSpeed);
	controller.SetVelocity(velocity);

	jumpDelay.AddDelay(0.3);
}

void Player::Death()
{

	dead = true;
	kick.Cancel();
	launch.Clear(controller);
	deathAnimDelay.AddDelay(0.35f);

	ANALYTICS_SEND_EVENT("player_death", std::unordered_map<std::string, std::string>{
		{"position", to_string(Position)},
		{ "gameTime", to_string(Time::GameTime) }
	});

}

void Player::UpdateBikeMovement(vec2 input)
{
	// Bike movement parameters
	const float maxSpeed = 15.0f;
	const float acceleration = 15.0f;
	const float lateralFriction = 1.5f;
	const float deltaTime = Time::DeltaTimeF; // Implement time handling

	vec3 moveRot = vec3(0, Camera::rotation.y - (input.x * 45.0 * 0), 0);

	// Get bike's forward direction (based on camera yaw)
	vec3 forward = MathHelper::GetForwardVector(moveRot);
	vec3 right = MathHelper::GetRightVector(moveRot);



	// Always move forward (override input)
	input = vec2(0, 1);
	vec3 movementDirection = input.x * right + input.y * forward;


	velocity = controller.GetVelocity();

	// Separate vertical and horizontal components
	float verticalVelocity = velocity.y;
	vec3 horizontalVelocity = vec3(velocity.x, 0.0f, velocity.z);

	// Calculate forward speed and lateral velocity
	float currentForwardSpeed = glm::dot(horizontalVelocity, forward);
	vec3 lateralVelocity = horizontalVelocity - (forward * currentForwardSpeed);

	// Apply forward acceleration with speed cap
	currentForwardSpeed = glm::min(currentForwardSpeed + acceleration * deltaTime, maxSpeed);

	// Apply lateral friction (drift effect)
	lateralVelocity *= glm::max(1.0f - lateralFriction * deltaTime, 0.0f);

	// Combine new velocity components
	vec3 newHorizontalVelocity = (forward * currentForwardSpeed) + lateralVelocity;
	vec3 newVelocity = vec3(newHorizontalVelocity.x, verticalVelocity, newHorizontalVelocity.z);

	// Update physics body velocity
	controller.SetVelocity(newVelocity);

	bikeMesh->Rotation.z = -dot(velocity, right) * 2.5f;
	bikeMesh->Rotation.y -= bikeMesh->Rotation.z * 0.2f;


	AnimationPose pose = bikeMesh->GetAnimationPose();

	MathHelper::Transform frontRot = pose.GetBoneTransform("pelvis");
	MathHelper::Transform wheelRot = pose.GetBoneTransform("wheel_front");
	MathHelper::Transform rightArm = pose.GetBoneTransform("upperarm_r");

	frontRot.Rotation -= vec3(0, bikeMesh->Rotation.z * 1.0, 0);
	wheelRot.Rotation += vec3(Time::GameTime * 1000.0f, 0, 0);

	if (currentWeapon)
	{
		rightArm.Scale = vec3(0);
	}

	pose.SetBoneTransformEuler("pelvis", frontRot);
	pose.SetBoneTransformEuler("wheel_front", wheelRot);
	pose.SetBoneTransformEuler("upperarm_r", rightArm);

	bikeMesh->PasteAnimationPose(pose);
	armsMesh->PasteAnimationPose(bikeMesh->GetAnimationPose());
	armsMesh->Rotation = bikeMesh->Rotation;

	if (Input::GetAction("jump")->Holding())
	{
		if (OnGround())
		{
			Jump();
		}
		else
		{
			TryWallJump();
		}
	}



}

void Player::TryWallJump()
{
	if (jumpDelay.Wait()) return;

	vec3 verticalOffset = vec3(0.0f, -0.2f, 0.0f);

	auto hit = Physics::SphereTrace(Position + verticalOffset, Position + verticalOffset + velocity * 0.01f, 0.6f, BodyType::GroupCharacter & ~BodyType::CharacterCapsule, {}, { this }, true);

	bool weakJump = false;

	if (hit.hasHit)
	{

		if (abs(hit.normal.y) > 0.35) return;

		if (length(lastWallNormal) > 0.5)
		{
			if (dot(hit.normal, lastWallNormal) > 0.99f)
			{
				weakJump = true;
			}
		}


		if (freeWalljumps > 0)
		{
			freeWalljumps--;
		}
		else
		{
			if (HasStamina(0.5f) == false) return;

			ConsumeStamina(0.5f);
		}

		lastWallNormal = hit.normal;

		vec3 vectorToHit = normalize(hit.position - Position);

		auto newHit = Physics::LineTrace(Position, vectorToHit + Position, BodyType::GroupCharacter & ~BodyType::CharacterCapsule, {}, { this });

		if (newHit.hasHit)
			hit = newHit;

		DebugDraw::Line(hit.position, hit.normal + hit.position);

		vec3 wallNormal = hit.normal;

		vec3 velocity = controller.GetVelocity();

		// Decompose velocity into parallel and perpendicular components relative to the wall
		float perpMagnitude = glm::dot(velocity, wallNormal);
		vec3 perpComponent = wallNormal * perpMagnitude;   // into/away from wall
		vec3 paraComponent = velocity - perpComponent;     // sliding along wall

		// Keep all parallel (tangent) velocity, set perpendicular to a fixed launch speed
		const float wallJumpOutSpeed = 5.0f;
		const float wallJumpUpSpeed = 9.5f;

		vec3 newVelocity = paraComponent;                        // preserve lateral momentum
		newVelocity += wallNormal * wallJumpOutSpeed;        // fixed push off wall
		newVelocity.y = wallJumpUpSpeed;                      // override vertical

		if (weakJump)
		{
			newVelocity.y = 4.5f;
		}

		controller.SetVelocity(newVelocity);

		jumpDelay.AddDelay(0.3f);
	}
}

void Player::UpdatePowerUps()
{

	if (currentWeapon)
	{
		WeaponFirearm* firearm = dynamic_cast<WeaponFirearm*>(currentWeapon);

		if (firearm)
		{
			firearm->akimbo = firearm->pairMode || powerUpManager.IsPowerUpActive(PowerUpManager::PowerUpType::Akimbo);
		}

	}

}

bool Player::CanSwitchSlot(int slot)
{
	if (!currentWeapon) return true;
	if (slot == currentSlot) return false;
	return currentWeapon->CanChangeSlot();
}

void Player::SwitchWeapon(const WeaponSlotData& data, bool pair)
{
	DestroyWeapon();

	//UiLocationTileDrop::PlayTitleCard(data.className);

	if (!data.className.empty())
	{
		// data may be a stale copy (e.g. from weaponSlots) - resolve to the
		// tracked owned-weapon instance, if any, so per-instance state
		// (magazine ammo) carries over correctly.
		WeaponSlotData resolved = ResolveOwnedWeaponData(data);

		currentWeapon = (Weapon*)Spawn(resolved.className);
		currentWeapon->owner = this;

		// SetData before Start: Start() (via its own initial Update() call) may
		// immediately act on this weapon's state (e.g. offer to reload), so Data
		// needs to be the real thing by then, not a still-default placeholder.
		currentWeapon->SetData(resolved);

		// Pair (akimbo) entry of the weapon grid. Set before Start(): its first
		// Update() sees akimbo != akimboPrev and brings the left gun in.
		if (WeaponFirearm* firearm = dynamic_cast<WeaponFirearm*>(currentWeapon))
		{
			firearm->pairMode = pair;
			firearm->akimbo = pair;
		}

		currentWeapon->LoadAssetsIfNeeded();
		currentWeapon->Start();
		//UpdateBody();
	}
}

void Player::SwitchWeaponOffhand(const string& classname)
{

	if (currentOffhandWeapon)
		if (classname == currentOffhandWeapon->ClassName) return;

	DestroyWeaponOffhand();


	if (!classname.empty())
	{
		currentOffhandWeapon = (Weapon*)Spawn(classname);
		currentOffhandWeapon->owner = this;

		// Slots mode only tracks offhand weapons by class name (see
		// offhandWeapons), so there's no uuid to resolve by here - fall back to
		// the first owned instance of this class, if any (mirrors AddWeapon,
		// which registers every offhand pickup into ownedWeapons).
		auto ownedIt = std::find_if(ownedWeapons.begin(), ownedWeapons.end(),
			[&classname](const WeaponSlotData& weapon) { return weapon.className == classname; });

		if (ownedIt != ownedWeapons.end())
			currentOffhandWeapon->SetData(*ownedIt);

		currentOffhandWeapon->LoadAssetsIfNeeded();
		currentOffhandWeapon->Start();
	}

}

void Player::DestroyWeaponOffhand()
{

	if (currentOffhandWeapon != nullptr)
	{
		SyncOwnedWeaponData(currentOffhandWeapon->Data);

		currentOffhandWeapon->Destroy();
		currentOffhandWeapon = nullptr;

	}

	currentOffhandWeaponUUID = "";


}

ItemDbEntry Player::GetItemData(const std::string& itemID)
{
	return ItemsDataBase::GetItemData(itemID);
}

void Player::SwitchToSlot(int slot, bool forceChange)
{
	if ((!forceChange && !CanSwitchSlot(slot)) || weaponSuppressed)
	{
		if (slot != currentSlot) // currentWeapon->IsMelee() && 
		{
			lastSlot = currentSlot;
			currentSlot = slot;
		}
		return;
	}

	if (slot < 0 || slot >= weaponSlots.size()) return;
	if (weaponSlots[slot].className.empty()) return;

	lastSlot = currentSlot;
	currentSlot = slot;
	SwitchWeapon(weaponSlots[slot]);
}

void Player::SwitchToMeleeWeapon(bool forceChange)
{
	if (!forceChange && currentWeapon && currentWeapon->IsMelee())
		return;

	if (!forceChange && currentWeapon && !currentWeapon->CanChangeSlot())
		return;

	if (!meleeWeapon.className.empty())
	{
		currentSlot = -1;
		SwitchWeapon(meleeWeapon);
	}
}

void Player::AddWeapon(const WeaponSlotData& weaponDataIn)
{
	// The weapon table owns grid columns; GetDefaultData().slot is the fallback
	// for classes without a row.
	WeaponSlotData weaponData = weaponDataIn;
	if (const WeaponDef* def = WeaponDefs::Find(weaponData.className))
		weaponData.slot = def->slot;

	int slot = weaponData.slot;

	if (weaponData.AmmoType != WeaponAmmoType::None)
	{
		AddAmmo((WeaponAmmoType)weaponData.AmmoType, weaponData.startAmmo);
	}

	// Every pickup is a distinct physical weapon instance, even if the player
	// already owns one of the same class - track it independently so its state
	// (magazine ammo) doesn't collide with any other copy, and so it's findable
	// later regardless of whether it ends up reachable via a slot/offhand key.
	WeaponSlotData owned = weaponData;
	RegisterOwnedWeapon(owned);

	if (!weaponData.offhand)
		RebuildWeaponGrid();

	if (weaponData.offhand)
	{

		auto findRes = std::find(offhandWeapons.begin(), offhandWeapons.end(), weaponData.className);


		if (findRes != offhandWeapons.end()) return;

		offhandWeapons.push_back(weaponData.className);

		desiredOffhandWeapon = offhandWeapons.size() - 1;

	}
	else
	{

		if (slot < 0 || slot >= weaponSlots.size()) return;

		if (weaponSlots[slot].className.empty() ||
			weaponSlots[slot].priority < weaponData.priority)
		{
			weaponSlots[slot] = owned;


			//currentSlot = slot;

		}
	}


}

void Player::AddWeaponByName(const string& className)
{

	PreloadEntityTypeAsync(className);

	Weapon* weap = (Weapon*)LevelObjectFactory::instance().create(className);

	if (weap == nullptr)
		return;

	AddWeapon(weap->GetDefaultData());

	delete(weap);

}

void Player::CreateWeapon(const string& className)
{

	Weapon* weap = (Weapon*)Spawn(className);

	weap->Start();
	weap->LoadAssetsIfNeeded();

	currentWeapon = weap;

}

void Player::DestroyWeapon()
{
	if (currentWeapon)
	{
		SyncOwnedWeaponData(currentWeapon->Data);

		currentWeapon->Destroy();
		currentWeapon = nullptr;
	}
	currentMainWeaponUUID = "";
}

std::string Player::RegisterOwnedWeapon(WeaponSlotData& data)
{
	if (data.inventoryUUID.empty())
		data.inventoryUUID = UUID::generate_uuid();

	ownedWeapons.push_back(data);
	return data.inventoryUUID;
}

WeaponSlotData* Player::FindOwnedWeapon(const std::string& uuid, bool offhand)
{
	if (uuid.empty())
		return nullptr;

	for (auto& weapon : ownedWeapons)
	{
		if (weapon.inventoryUUID == uuid && weapon.offhand == offhand)
			return &weapon;
	}

	return nullptr;
}

WeaponSlotData Player::ResolveOwnedWeaponData(const WeaponSlotData& data)
{
	WeaponSlotData* owned = FindOwnedWeapon(data.inventoryUUID, data.offhand);
	return owned != nullptr ? *owned : data;
}

void Player::SyncOwnedWeaponData(const WeaponSlotData& data)
{
	WeaponSlotData* owned = FindOwnedWeapon(data.inventoryUUID, data.offhand);

	if (owned != nullptr)
		*owned = data;
}

bool Player::RemoveOwnedWeapon(const std::string& uuid, bool offhand)
{
	auto it = std::find_if(ownedWeapons.begin(), ownedWeapons.end(),
		[&uuid, offhand](const WeaponSlotData& weapon) { return weapon.inventoryUUID == uuid && weapon.offhand == offhand; });

	if (it == ownedWeapons.end())
		return false;

	ownedWeapons.erase(it);
	RebuildWeaponGrid();
	return true;
}

int Player::CountOwnedWeapons(const std::string& className) const
{
	int count = 0;
	for (const WeaponSlotData& owned : ownedWeapons)
	{
		if (!owned.offhand && owned.className == className)
			++count;
	}
	return count;
}

bool Player::ConsumeHeldWeapon()
{
	if (currentWeapon == nullptr)
		return false;

	const std::string uuid = currentWeapon->Data.inventoryUUID;
	const std::string className = currentWeapon->Data.className;
	const WeaponGridEntry previous = lastEntry;

	if (!RemoveOwnedWeapon(uuid, false))
		return false;

	// RemoveOwnedWeapon rebuilt the grid, which keeps the selection valid by falling back to
	// the first entry. What should really come next is decided here.
	const WeaponGridEntry* next = nullptr;

	// 1. Another copy of the weapon that was just used up.
	for (const WeaponGridEntry& entry : weaponGrid)
	{
		if (entry.className == className && !entry.pair)
		{
			next = &entry;
			break;
		}
	}

	// 2. The weapon held before it.
	if (next == nullptr && !previous.Empty() && previous.className != className)
	{
		const WeaponGridEntry* found = FindGridEntry(previous.uuid, previous.pair);
		if (found != nullptr && !IsGridEntryEmpty(*found))
			next = found;
	}

	if (next != nullptr)
		currentEntry = *next;

	// Another copy of the same weapon: the weapon in the hand simply becomes that copy.
	bool sameWeaponStays = false;
	if (next != nullptr && next->className == className && !next->pair)
	{
		if (const WeaponSlotData* owned = FindOwnedWeapon(next->uuid, false))
		{
			currentWeapon->SetData(*owned);
			sameWeaponStays = true;
		}
	}

	if (lastEntry.className == className)
		lastEntry = WeaponGridEntry();

	// The legacy slot table must not keep pointing at the instance that is gone.
	for (WeaponSlotData& slotData : weaponSlots)
	{
		if (slotData.inventoryUUID != uuid)
			continue;

		slotData = WeaponSlotData();
		for (const WeaponSlotData& owned : ownedWeapons)
		{
			if (!owned.offhand && owned.className == className)
			{
				slotData = owned;
				break;
			}
		}
	}

	if (!currentEntry.Empty())
		currentSlot = currentEntry.column;

	weaponGridShowRequests++;   // show the grid: the HUD reacts to this counter
	weaponGridRevision++;

	return sameWeaponStays;
}

// ============================================================================
// WEAPON GRID (Slots mode)
// ============================================================================

void Player::RebuildWeaponGrid()
{
	weaponGrid.clear();

	struct Sortable { WeaponGridEntry entry; int order; };
	std::vector<Sortable> rows;
	std::set<std::string> seenClasses;

	for (const WeaponSlotData& owned : ownedWeapons)
	{
		if (owned.offhand || owned.className.empty())
			continue;

		// The player can own several copies of one weapon (every pickup is its own
		// instance). The grid shows one icon per weapon class: the first copy.
		if (!seenClasses.insert(owned.className).second)
			continue;

		const WeaponDef* def = WeaponDefs::Find(owned.className);

		WeaponGridEntry entry;
		entry.uuid = owned.inventoryUUID;
		entry.className = owned.className;
		entry.column = def ? def->slot : std::clamp(owned.slot, 0, 5);
		const int order = def ? def->slotOrder : 100;

		const bool single = def ? def->HasSingle() : true;
		const bool pair = def ? def->HasPair(AkimboPerk) : false;

		if (single)
		{
			entry.pair = false;
			rows.push_back({ entry, order });
		}
		if (pair)
		{
			entry.pair = true;
			rows.push_back({ entry, order });
		}
	}

	std::stable_sort(rows.begin(), rows.end(), [](const Sortable& a, const Sortable& b)
		{
			if (a.entry.column != b.entry.column) return a.entry.column < b.entry.column;
			if (a.order != b.order) return a.order < b.order;
			if (a.entry.className != b.entry.className) return a.entry.className < b.entry.className;
			return !a.entry.pair && b.entry.pair;   // single above its pair
		});

	int lastColumn = -1;
	int row = 0;
	for (Sortable& sortable : rows)
	{
		if (sortable.entry.column != lastColumn)
		{
			lastColumn = sortable.entry.column;
			row = 0;
		}
		sortable.entry.row = row++;
		weaponGrid.push_back(sortable.entry);
	}

	// Keep the selection valid (a pair can disappear when the character changes).
	// Only the selection changes here; Update() equips it when the held weapon allows.
	if (!currentEntry.Empty() && FindGridEntry(currentEntry.uuid, currentEntry.pair) == nullptr)
	{
		const WeaponGridEntry* fallback = FindGridEntry(currentEntry.uuid, !currentEntry.pair);
		currentEntry = fallback ? *fallback : (weaponGrid.empty() ? WeaponGridEntry() : weaponGrid.front());
	}
	else if (currentEntry.Empty() && !weaponGrid.empty())
	{
		// First weapon the player gets is taken in hand.
		currentEntry = weaponGrid.front();
	}
	else if (const WeaponGridEntry* same = FindGridEntry(currentEntry.uuid, currentEntry.pair))
	{
		currentEntry = *same;   // refresh row/column
	}

	if (!currentEntry.Empty())
		currentSlot = currentEntry.column;

	weaponGridRevision++;
}

const WeaponGridEntry* Player::FindGridEntry(const std::string& uuid, bool pair) const
{
	if (uuid.empty())
		return nullptr;

	for (const WeaponGridEntry& entry : weaponGrid)
	{
		if (entry.uuid == uuid && entry.pair == pair)
			return &entry;
	}
	return nullptr;
}

bool Player::IsGridEntryEmpty(const WeaponGridEntry& entry) const
{
	// The held weapon's live Data is the accurate one (ownedWeapons is only
	// refreshed when a weapon is put away).
	const WeaponSlotData* data = nullptr;
	if (currentWeapon && currentWeapon->Data.inventoryUUID == entry.uuid)
		data = &currentWeapon->Data;
	else
	{
		for (const WeaponSlotData& owned : ownedWeapons)
		{
			if (owned.inventoryUUID == entry.uuid && !owned.offhand)
			{
				data = &owned;
				break;
			}
		}
	}

	if (data == nullptr || data->AmmoType == WeaponAmmoType::None)
		return false;

	auto pool = ammoCounts.find(data->AmmoType);
	if (pool != ammoCounts.end() && pool->second > 0)
		return false;

	return data->magazineAmmo <= 0;   // -1 (never loaded) with an empty pool is empty too
}

bool Player::IsHoldingGridEntry(const WeaponGridEntry& entry) const
{
	if (currentWeapon == nullptr || currentWeapon->Data.inventoryUUID != entry.uuid)
		return false;

	const WeaponFirearm* firearm = dynamic_cast<const WeaponFirearm*>(currentWeapon);
	const bool holdingPair = firearm != nullptr && firearm->pairMode;
	return holdingPair == entry.pair;
}

void Player::EquipGridEntry(const WeaponGridEntry& entry)
{
	WeaponSlotData* owned = FindOwnedWeapon(entry.uuid, false);
	if (owned == nullptr)
		return;

	SwitchWeapon(*owned, entry.pair);
	currentSlot = entry.column;
}

void Player::SelectGridEntry(const WeaponGridEntry& entry, bool forceChange)
{
	if (entry.Empty())
		return;

	if (!currentEntry.Same(entry))
	{
		lastEntry = currentEntry;
		currentEntry = entry;
		currentSlot = entry.column;
		weaponGridRevision++;
	}

	if (forceChange && !weaponSuppressed && !IsHoldingGridEntry(entry))
		EquipGridEntry(entry);
}

void Player::PressSlotKey(int column)
{
	weaponGridShowRequests++;
	gridCursorOffhand = false;

	std::vector<const WeaponGridEntry*> entries;
	for (const WeaponGridEntry& entry : weaponGrid)
	{
		if (entry.column == column)
			entries.push_back(&entry);
	}
	if (entries.empty())
		return;

	// Pressing the key of the column that holds the selection steps down it
	// (wrapping); another column starts at its top. Empty weapons are skipped.
	int start = -1;
	for (int i = 0; i < (int)entries.size(); ++i)
	{
		if (entries[i]->Same(currentEntry))
			start = i;
	}

	const int count = (int)entries.size();
	for (int step = 0; step < count; ++step)
	{
		const int index = start < 0 ? step : (start + 1 + step) % count;
		if (!IsGridEntryEmpty(*entries[index]))
		{
			SelectGridEntry(*entries[index]);
			return;
		}
	}
}

void Player::CycleOffhand(int direction)
{
	weaponGridShowRequests++;
	gridCursorOffhand = true;

	const int count = (int)offhandWeapons.size();
	if (count <= 1)
		return;   // only the empty hand

	// Index 0 is the empty hand and must never be selectable: once there is any
	// offhand weapon, one of them is always selected. Cycle over 1..count-1 only.
	const int weaponCount = count - 1;
	int index = desiredOffhandWeapon - 1;   // 0-based among the real weapons
	if (index < 0 || index >= weaponCount)
		index = direction > 0 ? -1 : 0;     // invalid/empty selection: re-enter the cycle
	index = ((index + direction) % weaponCount + weaponCount) % weaponCount;
	desiredOffhandWeapon = index + 1;
}

void Player::GridMoveColumn(int direction)
{
	weaponGridShowRequests++;

	if (gridCursorOffhand)
	{
		if (direction > 0)
			gridCursorOffhand = false;   // back to the column of the weapon in hand
		return;
	}

	auto selectable = [&](int column)
		{
			for (const WeaponGridEntry& entry : weaponGrid)
				if (entry.column == column && !IsGridEntryEmpty(entry))
					return true;
			return false;
		};

	const int from = currentEntry.Empty() ? (direction > 0 ? -1 : 6) : currentEntry.column;
	for (int column = from + direction; column >= 0 && column < 6; column += direction)
	{
		if (selectable(column))
		{
			PressSlotKey(column);   // another column: starts at its top
			return;
		}
	}

	// Past the leftmost weapon: the left-hand column, if there is anything to hold.
	if (direction < 0 && offhandWeapons.size() > 1)
		gridCursorOffhand = true;
}

void Player::GridMoveRow(int direction)
{
	if (gridCursorOffhand)
	{
		CycleOffhand(direction);
		return;
	}

	weaponGridShowRequests++;
	if (currentEntry.Empty())
		return;

	std::vector<const WeaponGridEntry*> entries;
	int start = -1;
	for (const WeaponGridEntry& entry : weaponGrid)
	{
		if (entry.column != currentEntry.column)
			continue;
		if (entry.Same(currentEntry))
			start = (int)entries.size();
		entries.push_back(&entry);
	}

	const int count = (int)entries.size();
	for (int step = 1; step < count; ++step)
	{
		const int index = ((start + direction * step) % count + count) % count;
		if (!IsGridEntryEmpty(*entries[index]))
		{
			SelectGridEntry(*entries[index]);
			return;
		}
	}
}

void Player::StepWeapon(int direction)
{
	weaponGridShowRequests++;
	gridCursorOffhand = false;

	const int count = (int)weaponGrid.size();
	if (count == 0)
		return;

	int start = -1;
	for (int i = 0; i < count; ++i)
	{
		if (weaponGrid[i].Same(currentEntry))
			start = i;
	}
	if (start < 0)
		start = direction > 0 ? -1 : 0;

	for (int step = 1; step <= count; ++step)
	{
		const int index = ((start + direction * step) % count + count) % count;
		if (!IsGridEntryEmpty(weaponGrid[index]))
		{
			SelectGridEntry(weaponGrid[index]);
			return;
		}
	}
}

void Player::MigrateOldSlotSelection()
{
	if (currentSlot < 0 || currentSlot >= (int)weaponSlots.size())
		return;

	const WeaponSlotData& old = weaponSlots[currentSlot];
	for (const WeaponGridEntry& entry : weaponGrid)
	{
		if (entry.className == old.className && !entry.pair)
		{
			currentEntry = entry;
			return;
		}
	}
}

void Player::ApplyCharacter(const std::string& id)
{
	const PlayerCharacterDef* def = PlayerCharacters::Find(id);
	if (def == nullptr && id != PlayerCharacters::DefaultId)
		def = PlayerCharacters::Find(PlayerCharacters::DefaultId);

	characterId = def ? def->id : id;
	AkimboPerk = def ? def->akimboPerk : false;
	hudSilhouette = def ? def->hudSilhouette : "";

	RebuildWeaponGrid();
}

int Player::GetAmmoLimit(WeaponAmmoType type)
{
	return ammoLimits[type];
}

int Player::GetAmmo(WeaponAmmoType type)
{
	auto it = ammoCounts.find(type);
	if (it == ammoCounts.end())
		return 0;

	return it->second;
}

int Player::SetAmmo(WeaponAmmoType type, int amount)
{
	int limit = 0;
	auto limitIt = ammoLimits.find(type);
	if (limitIt != ammoLimits.end())
		limit = limitIt->second;

	// clamp
	if (amount < 0) amount = 0;
	if (amount > limit) amount = limit;

	ammoCounts[type] = amount;
	return ammoCounts[type];
}

int Player::ConsumeAmmo(WeaponAmmoType type, int amount)
{
	if (amount <= 0)
		return GetAmmo(type);

	int current = GetAmmo(type);

	current -= amount;
	if (current < 0)
		current = 0;

	ammoCounts[type] = current;
	return current;
}

int Player::AddAmmo(WeaponAmmoType type, int amount)
{
	if (amount <= 0)
		return GetAmmo(type);

	int current = GetAmmo(type);

	int limit = 0;
	auto limitIt = ammoLimits.find(type);
	if (limitIt != ammoLimits.end())
		limit = limitIt->second;

	current += amount;
	if (current > limit)
		current = limit;

	ammoCounts[type] = current;
	return current;
}

// ============================================================================
// INVENTORY SYSTEM IMPLEMENTATION
// ============================================================================

void Player::SetWeaponSystemMode(WeaponSystemMode mode)
{
	weaponSystemMode = mode;

	// When switching modes, clear the current weapon to avoid conflicts
	if (mode == WeaponSystemMode::Inventory)
	{
		currentSlot = -1;
		// Optionally preserve current weapon in inventory
	}
	else // Switching to Slots mode
	{
		currentInventoryUUID = "";
		desiredInventoryUUID = "";
		pendingInventorySwitch = false;
	}
}

// Add main weapon only (backwards compatible)
std::string Player::AddItemToInventory(const std::string& itemID, int stackSize)
{
	// Check if item already exists and can be stacked
	int existingIndex = FindInventoryItemByID(itemID);

	if (existingIndex >= 0)
	{
		// Stack with existing item if possible
		inventory[existingIndex].stackSize += stackSize;
		return inventory[existingIndex].uid;
	}

	// Add as new item
	InventoryItem newItem(itemID, stackSize);
	newItem.uid = UUID::generate_uuid();

	auto itemData = GetItemData(itemID);

	if (itemData.weaponClassName.empty() == false)
	{
		auto tempWeapon = (Weapon*)LevelObjectFactory::instance().create(itemData.weaponClassName);
		newItem.mainWeaponData = tempWeapon->GetDefaultData();
		newItem.mainWeaponData.inventoryUUID = newItem.uid; // Link weapon data to inventory item
		delete tempWeapon;

		RegisterOwnedWeapon(newItem.mainWeaponData); // uuid already set above, so this just tracks it
	}

	if (itemData.weaponOffhandClassName.empty() == false)
	{
		auto tempWeapon = (Weapon*)LevelObjectFactory::instance().create(itemData.weaponOffhandClassName);
		newItem.offhandWeaponData = tempWeapon->GetDefaultData();
		newItem.offhandWeaponData.inventoryUUID = newItem.uid; // Link weapon data to inventory item
		delete tempWeapon;

		RegisterOwnedWeapon(newItem.offhandWeaponData); // same uuid as mainWeaponData above, but offhand=true disambiguates
	}

	inventory.push_back(newItem);
	return newItem.uid;
}


bool Player::RemoveItemFromInventory(const std::string& uuid)
{
	// Find the item by UUID
	auto it = std::find_if(inventory.begin(), inventory.end(),
		[&uuid](const InventoryItem& item) { return item.uid == uuid; });

	if (it == inventory.end())
		return false;

	// If this is the currently equipped item, destroy the weapon objects directly
	// without going through DestroyWeapon() — that function clears UUID state and
	// looks indistinguishable from a manual deselect, which confuses the inventory.
	if (uuid == currentInventoryUUID || uuid == currentMainWeaponUUID)
	{
		if (currentWeapon)
		{
			currentWeapon->Destroy();
			currentWeapon = nullptr;
		}
		currentMainWeaponUUID = "";
		currentInventoryUUID = "";
		weaponSuppressed = false;
		mainWasSuppressed = false;
	}

	if (uuid == currentOffhandWeaponUUID)
	{
		if (currentOffhandWeapon)
		{
			currentOffhandWeapon->Destroy();
			currentOffhandWeapon = nullptr;
		}
		currentOffhandWeaponUUID = "";
		offhandWasSuppressed = false;
	}

	// Update pending switch if it was pointing to this item
	if (uuid == desiredInventoryUUID)
	{
		desiredInventoryUUID = "";
		pendingInventorySwitch = false;
	}

	// The item (and whatever weapon(s) it represents) is gone entirely - drop the
	// matching entries from the owned-weapon registry too, so it doesn't keep
	// listing weapons the player no longer has.
	RemoveOwnedWeapon(it->mainWeaponData.inventoryUUID, false);
	RemoveOwnedWeapon(it->offhandWeaponData.inventoryUUID, true);

	// Remove the item
	inventory.erase(it);
	return true;
}

bool Player::RemoveItemByID(const std::string& itemID)
{
	int index = FindInventoryItemByID(itemID);
	if (index >= 0)
	{
		return RemoveItemFromInventory(inventory[index].uid);
	}
	return false;
}

InventoryItem* Player::GetInventoryItem(const std::string& uuid)
{
	return FindInventoryItemByUUID(uuid);
}

InventoryItem* Player::FindInventoryItemByUUID(const std::string& uuid)
{
	auto it = std::find_if(inventory.begin(), inventory.end(),
		[&uuid](const InventoryItem& item) { return item.uid == uuid; });

	if (it != inventory.end())
		return &(*it);
	return nullptr;
}

int Player::FindInventoryItemByID(const std::string& itemID)
{
	for (int i = 0; i < inventory.size(); i++)
	{
		if (inventory[i].itemID == itemID)
			return i;
	}
	return -1;
}

int Player::GetInventorySlotIdByUUID(const std::string& uuid)
{

	if (uuid.empty())
		return -1;

	int index = 0;

	for (auto& item : inventory)
	{

		if (item.uid == uuid) return index;

		index++;

	}

	return -1;
}

bool Player::CanSwitchToInventoryItem(const std::string& uuid)
{
	if (uuid.empty())
		return false;

	// Check if item exists
	InventoryItem* item = FindInventoryItemByUUID(uuid);
	if (!item)
		return false;

	//if (uuid == currentInventoryUUID)
	//	return false;

	if (!currentWeapon)
		return true;

	return currentWeapon->CanChangeSlot();
}

void Player::SwitchToInventoryItem(std::string uuid, bool forceChange)
{

	Logger::Log("Attempting to switch to inventory (UUID: " + uuid + ")");


	// Validate UUID and check if item exists
	if (uuid.empty())
		return;

	InventoryItem* itemPtr = FindInventoryItemByUUID(uuid);
	if (!itemPtr)
		return;


	if (weaponSuppressed && !forceChange)
	{
		desiredInventoryUUID = uuid;
		pendingInventorySwitch = true;
		return;
	}

	// Check if we can switch
	if (!forceChange && !CanSwitchToInventoryItem(uuid))
	{
		// Set up lazy switching - wait for weapon to allow change
		desiredInventoryUUID = uuid;
		pendingInventorySwitch = true;
		return;
	}

	// Clear any pending switch
	pendingInventorySwitch = false;
	desiredInventoryUUID = "";

	auto newItemData = GetItemData(itemPtr->itemID);

	InventoryItem* currentItem = FindInventoryItemByUUID(currentInventoryUUID);
	auto itemData = ItemDbEntry();

	if (currentItem)
	{
		itemData = GetItemData(currentItem->itemID);
	}

	if (itemData.offhandCompatible == false && newItemData.itemType == InventoryItemType::OffhandWeapon)
	{
		DestroyWeapon();
	}

	// Save current weapon state back to inventory before switching
	if (currentWeapon && !currentInventoryUUID.empty())
	{

		if (currentItem)
		{

			// Save based on item type
			if (itemData.itemType == InventoryItemType::MainWeapon ||
				itemData.itemType == InventoryItemType::DualWeapon)
			{
				currentItem->mainWeaponData = currentWeapon->Data;
			}

			if (itemData.itemType == InventoryItemType::DualWeapon && currentOffhandWeapon)
			{
				currentItem->offhandWeaponData = currentOffhandWeapon->Data;
			}
			else if (itemData.itemType == InventoryItemType::OffhandWeapon && currentOffhandWeapon)
			{
				currentItem->offhandWeaponData = currentOffhandWeapon->Data;
			}
		}
	}



	if (currentMainWeaponUUID == uuid || (currentOffhandWeaponUUID == uuid))
	{

		auto itemData = newItemData;

		// Handle different item types
		switch (itemData.itemType)
		{
		case InventoryItemType::MainWeapon:
		{
			// Equip main weapon only
			DestroyWeapon();
			currentInventoryUUID = "";
			return;
			break;
		}

		case InventoryItemType::OffhandWeapon:
		{
			DestroyWeaponOffhand();
			currentInventoryUUID = "";
			return;
			break;
		}

		case InventoryItemType::DualWeapon:
		{
			DestroyWeapon();
			DestroyWeaponOffhand();
			currentInventoryUUID = "";
			return;
		}

		case InventoryItemType::CustomLogic:
		{

		}
		}
	}

	// Track last inventory UUID for quick switching
	if (uuid != currentInventoryUUID && !currentInventoryUUID.empty())
	{
		lastInventoryUUID = currentInventoryUUID;
	}

	// Update current inventory UUID
	currentInventoryUUID = uuid;

	currentItem = FindInventoryItemByUUID(currentInventoryUUID);
	itemData = ItemDbEntry();

	if (currentItem != nullptr)
	{
		itemData = GetItemData(currentItem->itemID);


		// Handle different item types
		switch (itemData.itemType)
		{
		case InventoryItemType::MainWeapon:
		{

			if (itemData.offhandCompatible == false)
			{
				// If new main weapon is not compatible with offhand, destroy current offhand weapon
				DestroyWeaponOffhand();
			}

			// Equip main weapon only
			SwitchWeapon(currentItem->mainWeaponData);
			currentMainWeaponUUID = uuid;
			break;
		}

		case InventoryItemType::OffhandWeapon:
		{
			// Equip offhand weapon only
			//DestroyWeapon(); // Clear main weapon
			if (!currentItem->offhandWeaponData.className.empty())
			{
				SwitchWeaponOffhand(currentItem->offhandWeaponData.className);
				if (currentOffhandWeapon)
				{
					currentOffhandWeapon->SetData(ResolveOwnedWeaponData(currentItem->offhandWeaponData));
				}
			}

			currentOffhandWeaponUUID = uuid;

			break;
		}

		case InventoryItemType::DualWeapon:
		{

			// Equip both main and offhand weapons
			SwitchWeapon(currentItem->mainWeaponData);
			if (!currentItem->offhandWeaponData.className.empty())
			{
				SwitchWeaponOffhand(currentItem->offhandWeaponData.className);
				if (currentOffhandWeapon)
				{
					currentOffhandWeapon->SetData(ResolveOwnedWeaponData(currentItem->offhandWeaponData));
				}
			}

			currentMainWeaponUUID = uuid;
			currentOffhandWeaponUUID = uuid;

			break;
		}

		case InventoryItemType::CustomLogic:
		{

			if (itemData.interactionEntityClassname.empty() == false)
			{
				Spawn(itemData.interactionEntityClassname);

				if (itemData.destroyOnUse)
				{
					// Decrease stack size and remove if depleted
					currentItem->stackSize--;
					if (currentItem->stackSize <= 0)
					{
						RemoveItemFromInventory(uuid);
					}
				}

			}

			break;
		}
		}
	}
}

void Player::UpdateInventoryWeaponSwitch()
{
	// Only process in inventory mode
	if (weaponSystemMode != WeaponSystemMode::Inventory)
		return;

	if (weaponSuppressed)
		return;

	// Check if there's a pending switch
	if (pendingInventorySwitch && !desiredInventoryUUID.empty())
	{
		// Try to switch again
		if (CanSwitchToInventoryItem(desiredInventoryUUID))
		{
			SwitchToInventoryItem(desiredInventoryUUID, true);
		}
	}


	// Update current weapon data in inventory based on item type
	if (!currentInventoryUUID.empty())
	{
		InventoryItem* currentItem = FindInventoryItemByUUID(currentInventoryUUID);

		if (currentItem)
		{
			auto itemData = GetItemData(currentItem->itemID);
			// Update main weapon data
			if (currentWeapon && (itemData.itemType == InventoryItemType::MainWeapon ||
				itemData.itemType == InventoryItemType::DualWeapon))
			{
				currentItem->mainWeaponData = currentWeapon->Data;
			}

			// Update offhand weapon data
			if (currentOffhandWeapon && (itemData.itemType == InventoryItemType::OffhandWeapon ||
				itemData.itemType == InventoryItemType::DualWeapon))
			{
				currentItem->offhandWeaponData = currentOffhandWeapon->Data;
			}
		}
	}
}

// ============================================================================
// END INVENTORY SYSTEM
// ============================================================================

bool Player::CanHoldWeapon() const
{
	if (dead)         return false;
	if (IsMantling()) return false;
	if (IsOnLadder()) return false;   // ← new: hide weapon while climbing
	if (on_bike)      return false;
	if (RunProgress >= 0.65f) return false;
	return true;
}

bool Player::CanSuppressWeapons() const
{
	if (currentWeapon && !currentWeapon->CanChangeSlot())        return false;
	if (currentOffhandWeapon && !currentOffhandWeapon->CanChangeSlot()) return false;
	return true;
}


bool Player::TrySuppressWeapons(bool forceSuppress)
{
	// forceSuppress = true during mantle / death: ignore CanChangeSlot() so
	// the weapon is always removed immediately (e.g. mid-reload during a mantle).
	if (!forceSuppress && !CanSuppressWeapons())
		return false;

	weaponSuppressed = true;

	// Snapshot before Destroy — DestroyWeapon/DestroyWeaponOffhand clear these fields.
	const std::string savedMainUUID = currentMainWeaponUUID;
	const std::string savedOffhandUUID = currentOffhandWeaponUUID;

	mainWasSuppressed = (currentWeapon != nullptr) || !currentMainWeaponUUID.empty();
	if (mainWasSuppressed)
		DestroyWeapon();

	offhandWasSuppressed = (currentOffhandWeapon != nullptr) || !currentOffhandWeaponUUID.empty();
	if (offhandWasSuppressed)
		DestroyWeaponOffhand();

	// Restore the UUIDs so RestoreWeapons() can read them.
	currentMainWeaponUUID = savedMainUUID;
	currentOffhandWeaponUUID = savedOffhandUUID;

	return true;
}

void Player::RestoreWeapons()
{
	weaponSuppressed = false;

	// Snapshot everything before any Switch call mutates these fields.
	const std::string mainTarget = !desiredInventoryUUID.empty()
		? desiredInventoryUUID
		: currentMainWeaponUUID;
	const std::string offhandTarget = currentOffhandWeaponUUID;

	// ── Main slot ─────────────────────────────────────────────────────────────
	if (mainWasSuppressed)
	{
		if (weaponSystemMode == WeaponSystemMode::Inventory)
		{
			if (!mainTarget.empty())
			{
				currentMainWeaponUUID = "";
				currentInventoryUUID = "";
				// Clear offhand UUID too: for DualWeapon items the UUID is shared
				// between both slots, so leaving it set triggers the toggle-off
				// branch inside SwitchToInventoryItem instead of recreating the weapon.
				currentOffhandWeaponUUID = "";
				SwitchToInventoryItem(mainTarget, /*forceChange=*/true);
			}
		}
		else if (!currentEntry.Empty())
		{
			EquipGridEntry(currentEntry);
		}
	}

	// ── Offhand slot ──────────────────────────────────────────────────────────
	if (offhandWasSuppressed)
	{
		if (weaponSystemMode == WeaponSystemMode::Inventory)
		{
			if (!offhandTarget.empty())
			{
				// If the main-slot restore already recreated the offhand (DualWeapon
				// items equip both slots together), skip to avoid a double-restore
				// that would trigger the toggle-off path and destroy the weapon again.
				if (currentOffhandWeapon != nullptr)
				{
					// Already alive — main restore handled it (e.g. DualWeapon).
				}
				else
				{
					currentOffhandWeaponUUID = "";
					DestroyWeaponOffhand();

					// offhandTarget is an inventory UUID, not an itemID —
					// look up the item first, then re-equip via the normal path
					// so ammo / state data is also restored correctly.
					InventoryItem* offhandItem = FindInventoryItemByUUID(offhandTarget);
					if (offhandItem)
					{
						SwitchToInventoryItem(offhandTarget, /*forceChange=*/true);
					}
				}
			}
		}
		else
		{
			if (offhandWeapon >= 0
				&& offhandWeapon < static_cast<int>(offhandWeapons.size())
				&& !offhandWeapons[offhandWeapon].empty())
			{

				if (currentWeapon && currentWeapon->SupportsOffhandWeapon)
				{
					currentOffhandWeaponUUID = "";
					DestroyWeaponOffhand();
					SwitchWeaponOffhand(offhandWeapons[offhandWeapon]);
				}

			}
		}
	}

	mainWasSuppressed = false;
	offhandWasSuppressed = false;
}

void Player::UpdateWeaponSuppression()
{
	const bool shouldSuppress = !CanHoldWeapon();

	if (shouldSuppress && !weaponSuppressed)
	{
		// Mantling and death are hard stops — the weapon must disappear
		// immediately, even if it is mid-reload (CanChangeSlot returns false).
		// For all other cases (e.g. bike) we wait for the weapon to allow it.
		const bool forceSuppress = dead || IsMantling();
		TrySuppressWeapons(forceSuppress);
	}
	else if (!shouldSuppress && weaponSuppressed)
	{
		RestoreWeapons();
	}
}

vec3 Player::GetBobForMainWeapon()
{

	vec3 bobT = vec3(0);

	bobT.y = (float)(sin(bobProgress * bobSpeed * 2) + 0.2f) * -0.15f;
	bobT.x = (float)((sin(bobProgress * bobSpeed * 1)) - 0.17f) * 0.3f;

	return bobT * 0.04f;
}

IInteractive* Player::UpdateInteractionRaycast(Entity*& hitEntity)
{
	hitEntity = nullptr;

	auto hit = Physics::LineTrace(Camera::position, Camera::position + Camera::Forward() * 2.0f, BodyType::GroupHitTest, {}, { this, currentWeapon, currentOffhandWeapon });

	if (hit.hasHit == false) return nullptr;

	auto interactive = dynamic_cast<IInteractive*>(hit.entity);
	if (interactive) hitEntity = hit.entity;

	return interactive;

}

void Player::UpdateInteraction()
{

	// The object we were looking at may have been destroyed since the last tick (picked up, killed, removed): drop it
	// without calling into it.
	if (currentInteractionObject && currentInteractionHandle.Resolve() == nullptr)
	{
		currentInteractionObject = nullptr;
		interactionProgress = 0;
		startedInteracting = false;
	}

	Entity* newEntity = nullptr;
	IInteractive* newInteractive = UpdateInteractionRaycast(newEntity);

	if (newInteractive != currentInteractionObject)
	{
		if (currentInteractionObject)
		{
			currentInteractionObject->InterruptedSecondaryInteractionHold(interactionProgress);
		}

		interactionProgress = 0;
		currentInteractionObject = newInteractive;
		currentInteractionHandle = newEntity ? EntityHandle::FromEntity(newEntity) : EntityHandle();

		startedInteracting = false;
	}

	if (!currentInteractionObject)
	{

		startedInteracting = false;
		interactionProgress = 0;

		return;
	}

	if (Input::GetAction("interact")->Pressed())
	{
		startedInteracting = true;
	}

	if (startedInteracting == false) return;

	if (currentInteractionObject->HasSecondaryInteraction() == false)
	{

		if (Input::GetAction("interact")->Pressed())
		{

			if (currentInteractionObject->CanBeInteracted())
			{
				currentInteractionObject->Interact(this);
				startedInteracting = false;
			}

		}

		return;
	}

	if (Input::GetAction("interact")->Released())
	{
		if (interactionProgress > 0)
		{
			currentInteractionObject->InterruptedSecondaryInteractionHold(interactionProgress);
			interactionProgress = 0;
		}
		else
		{
			if (Input::GetAction("interact")->GetHoldTime() < 0.3f || true)
			{
				if (currentInteractionObject->CanBeInteracted())
				{
					currentInteractionObject->Interact(this);
				}
			}
		}
		startedInteracting = false;
	}
	else if (Input::GetAction("interact")->Holding())
	{
		if (Input::GetAction("interact")->GetHoldTime() > 0.2f)
		{
			if (currentInteractionObject->HasSecondaryInteraction() && currentInteractionObject->CanBeInteractedSecondary())
			{
				interactionProgress += Time::DeltaTimeF / currentInteractionObject->GetSecondaryInteractionHoldTime();

				currentInteractionObject->PerformingSecondaryInteractionHold(interactionProgress);

				if (interactionProgress >= 1.0f)
				{
					startedInteracting = false;

					currentInteractionObject->InteractSecondary(this);

					interactionProgress = 0;
				}
			}
		}
	}

}

bool Player::HasStamina(float required)
{
	return stamina >= required - 0.05f;
}

void Player::ConsumeStamina(float amount)
{

	stamina = std::max(stamina - amount, 0.0f);
}

void Player::UpdateStamina()
{

	if (dashProgress.Wait()) return;

	if (OnGround())
	{
		freeWalljumps = 1;
		airJumps = 1;
		lastWallNormal = vec3(0);
	}

	stamina = std::min(stamina + Time::DeltaTimeF * StaminaRegen, MaxStamina);

}

void Player::UpdateWeapon()
{

	vec3 bob = GetBobForMainWeapon();

	vec3 forwardOffset = Camera::Forward() * Camera::rotation.x * 0.01f;

	observationTarget->tags = { "player" };

	if (violanceCrimeActiveDelay.Wait())
	{
		observationTarget->tags.insert("violentCrime");
	}

	auto firearm = dynamic_cast<WeaponFirearm*>(currentWeapon);

	if (firearm != nullptr)
	{

		disableOffhandWeapon = firearm->akimbo
			|| (currentWeapon && currentWeapon->SupportsOffhandWeapon == false);
	}
	else
	{
		disableOffhandWeapon = currentWeapon && currentWeapon->SupportsOffhandWeapon == false;
	}

	vec3 relativeWeaponPos = vec3();

	vec3 currentWeaponSlideRotation = lerp(vec3(), weaponSlideRotation, slideInterp);

	// A weapon with its own run clips (HasOwnLocomotion) is not tilted and lowered by the sprint pose of the others
	const float mainRunProgress = (currentWeapon != nullptr && currentWeapon->HasOwnLocomotion()) ? 0.0f : RunProgress;

	vec3 currentWeaponRunRotation = lerp(currentWeaponSlideRotation, weaponRunRotation, mainRunProgress);

	vec3 rotatedWeaponPos = MathHelper::RotateAroundPoint(relativeWeaponPos, runRotatePoint, currentWeaponRunRotation);

	glm::quat qCurrent = MathHelper::GetRotationQuaternion(lerp(cameraRotation, Camera::rotation, 0.75f));
	glm::quat qAdd = MathHelper::GetRotationQuaternion(currentWeaponRunRotation);

	vec3 runHideRotation = vec3(glm::mix(0.0f, 20.0f, RunProgress), 0, 0);

	glm::quat qRunHide = MathHelper::GetRotationQuaternion(vec3(glm::mix(0.0f, 20.0f, mainRunProgress), 0, 0));

	glm::quat qResult = qCurrent * qRunHide * qAdd;

	rotatedWeaponPos -= mix(vec3(), vec3(-0.05f, 0.02, 0.05), mainRunProgress);

	rotatedWeaponPos -= mix(vec3(), vec3(0, 0.025, 0), slideInterp);

	float bobBlendIn = length(MathHelper::XZ(velocity)) / WalkSpeed;
	bobBlendIn = std::clamp(bobBlendIn, 0.0f, 1.0f);

	vec3 scaledBob = bob * mix(vec3(bobBlendIn), vec3(2.5, 2.2f, 2.2f), RunProgress);

	const float kickLower = kick.WeaponLower();   // 0..1, see PlayerKick::WeaponLower

	// ── Left-hand ownership between the main weapon and an offhand weapon ──────
	// See Weapon::UsesLeftHand() for the full explanation. Short version: an
	// offhand weapon is drawn only while it is itself mid-action (its own
	// UsesLeftHand() == true), whatever the main weapon is, and the main weapon
	// gives up its left hand for exactly that time. The offhand weapon's own
	// draw/hide is always smoothed (see the UpdateLeftHandBlend call below).
	// SupressOffhandWeapon() is also folded in here: a weapon that's currently
	// reloading needs both hands for that regardless of how many it normally
	// uses, so a one-handed weapon reloading should hide the offhand weapon
	// too, not just refuse to let it act (that refusal alone, in weapon_cane's
	// IsSuppressedByMainWeapon() check, doesn't touch visibility).
	bool mainNeedsLeftHand = currentWeapon != nullptr && (currentWeapon->UsesLeftHand() || currentWeapon->SupressOffhandWeapon());
	bool offhandInUse = currentOffhandWeapon != nullptr && currentOffhandWeapon->UsesLeftHand();
	bool handoffToOffhand = mainNeedsLeftHand && offhandInUse;

	if (currentWeapon)
	{

		if (mainNeedsLeftHand)
		{
			currentWeapon->UpdateLeftHandBlend(handoffToOffhand, Time::DeltaTimeF);
			currentWeapon->HideWeapon = currentWeapon->LeftHandBlend;
		}
		else if (currentOffhandWeapon != nullptr)
		{
			// An offhand item is equipped but the main weapon does not need the
			// left hand: the hand is handed over only while the offhand weapon is
			// in use (it is drawn on use, not held out), through the same smoothing
			// as the branch above.
			currentWeapon->UpdateLeftHandBlend(offhandInUse, Time::DeltaTimeF);
			currentWeapon->HideWeapon = currentWeapon->LeftHandBlend;
		}
		else
		{
			// No offhand weapon at all - HideWeapon just follows bike_progress,
			// which does its own smoothing elsewhere. Keep LeftHandBlend
			// mirroring it so that if an offhand weapon gets equipped next
			// frame, the branch above picks up from the right starting point
			// instead of popping from a stale value.
			currentWeapon->HideWeapon = bike_progress;
			currentWeapon->LeftHandBlend = currentWeapon->HideWeapon;
		}

		currentWeapon->Position = MathHelper::TransformVector(rotatedWeaponPos, Camera::GetMatrix()) + MathHelper::TransformVector(scaledBob, Camera::GetRotationMatrix()) * currentWeapon->bobScale 
			+ Camera::Forward() * 0.03f;
		currentWeapon->Rotation = MathHelper::ToYawPitchRoll(qResult);// +vec3(40.0f, 30.0f, 30.0f) * bike_progress;

		if (dead)
			currentWeapon->Rotation.x += std::min(deathAnimDelay.GetProgress(), 1.0f) * 50.0f;

		// The kick: hidden while its viewmodel is up, then rises back from below like a draw.
		currentWeapon->Visible = !kick.HidesWeapons();
		currentWeapon->Position -= Camera::Up() * (LaunchTuning::KickWeaponLowerDrop * kickLower);
		currentWeapon->Rotation.x += LaunchTuning::KickWeaponLowerPitch * kickLower;

		if (currentWeapon->Illegal)
		{
			observationTarget->tags.insert("illegal_weapon");
		}
	}


	if (currentOffhandWeapon != nullptr)
	{

		// The offhand weapon is drawn only while it is in use, whatever the main
		// weapon is. Always smoothed (never snapped) so drawing and holstering use
		// the same timing.
		currentOffhandWeapon->UpdateLeftHandBlend(offhandInUse, Time::DeltaTimeF);

		if (currentOffhandWeapon->AltBob)
		{
			currentOffhandWeapon->Position = Camera::position + MathHelper::TransformVector(vec3(0, -bob.y + 0.001, bob.x) * 1.0f, Camera::GetRotationMatrix());
		}
		else
		{
			currentOffhandWeapon->Position = Camera::position + MathHelper::TransformVector(scaledBob, Camera::GetRotationMatrix());
		}

		currentOffhandWeapon->Position += Camera::Forward() * 0.03f;

		currentOffhandWeapon->Rotation = lerp(cameraRotation, Camera::rotation, 0.3f) + runHideRotation;
		if (dead)
			currentOffhandWeapon->Rotation.x += std::min(deathAnimDelay.GetProgress(), 1.0f) * 30.0f;

		currentOffhandWeapon->Visible = !kick.HidesWeapons();
		currentOffhandWeapon->Position -= Camera::Up() * (LaunchTuning::KickWeaponLowerDrop * kickLower);
		currentOffhandWeapon->Rotation.x += LaunchTuning::KickWeaponLowerPitch * kickLower;

	}

}

char* debug_level_name = new char[100];

void Player::UpdateDebugUI()
{

	auto draw = ImGui::GetForegroundDrawList();

	string fps = "fps: " + to_string((int)(1.0 / Time::DeltaTimeNoTimeScale));

	draw->AddText(NULL, 24.0f, ImVec2(10, 10), IM_COL32(255, 255, 255, 255), fps.c_str());

	//for (size_t i = 0; i < 10; i++)
	//{
	//	Level::Current->BspData.FindPath(testStart, Position);
	//}


	if (EngineMain::MainInstance->Paused == false) return;

	ImGui::Begin("navigation");

	ImGui::Checkbox("draw nav mesh", &NavigationSystem::DebugDrawNavMeshEnabled);
	ImGui::Checkbox("draw nav grid", &NavGrid::DebugDrawEnabled);
	ImGui::Checkbox("draw perception", &AiPerceptionSystem::DebugDrawEnabled);

	if (ImGui::Button("PlaceObstacle"))
	{
		NavigationSystem::RemoveObstacle(playerObstacle);
		playerObstacle = NavigationSystem::CreateObstacleBox(Position - vec3(1, 1, 1), Position + vec3(1, 1, 1));
	}

	if (ImGui::Button("place start location"))
	{
		testStart = Position;
		DebugDraw::Line(Position, Position - vec3(0, 1, 0), 2, 0.1);
	}

	if (ImGui::Button("calculate path to player"))
	{

		auto path = Level::Current->BspData.FindPath(testStart, Position);

		DebugDraw::Path(path, 10);

	}



	ImGui::End();

	ImGui::Begin("weapon");
	ImGui::DragFloat3("weaponRotationPoint", &runRotatePoint.x, 0.01);
	ImGui::DragFloat3("weaponRotation", &weaponRunRotation.x, 0.01);
	ImGui::End();

	ImGui::Begin("graphics");
	ImGui::SliderInt("multisample count", &EngineMain::MainInstance->MainRenderer->MultiSampleCount, 0, 8);
	ImGui::SliderFloat("resolution scale", &EngineMain::MainInstance->MainRenderer->ResolutionScale, 0, 10);

	ImGui::End();

	ImGui::Begin("debug");

	ImGui::DragFloat("time scale", &Time::TimeScale, 0.01f, 0.f, 3);
	ImGui::Checkbox("fixed simulation tick rate", &Time::SimulationLikeFixedTimeStep);

	if (ImGui::Checkbox("fly", &freeFly))
	{
		if (freeFly)
		{
			controller.SetCollisionMask(BodyType::None);
			controller.SetCollisionMask(BodyType::None);
		}
		else
		{
			controller.SetCollisionMask(BodyType::GroupCollisionTest);
			controller.SetCollisionMask(BodyType::CharacterCapsule);
		}
	}

	ImGui::InputText("level name", debug_level_name, 100);
	ImGui::SameLine();
	if (ImGui::Button("load"))
	{
		Level::LoadLevelFromFile(string(debug_level_name));
	}

	ImGui::Checkbox("draw physics", &Physics::DebugDraw);

	if (ImGui::Button("spawn guard npc"))
	{
		Entity* entity = Spawn("npc_guard");
		entity->Position = Camera::position + Camera::Forward() * 2.0f;
		entity->Start();
	}

	if (ImGui::Button("spawn civilian npc"))
	{
		Entity* entity = Spawn("npc_civilian");
		entity->Position = Camera::position + Camera::Forward() * 2.0f;
		entity->Start();
	}

	if (ImGui::Button("test serialization"))
	{

		json jPlayer;
		Serialize(jPlayer);

		serializedPlayer = jPlayer.dump(4);

		Logger::Log(serializedPlayer);

	}

	if (ImGui::Button("test DEserialization"))
	{

		//json jPlayer = json::parse(serializedPlayer);
		//Deserialize(jPlayer);

		//Logger::Log(jPlayer.dump(4));

	}

	ImGui::End();


}

bool Player::OnGround()
{
	return (coyoteTime.Wait() || afterStepDelay.Wait()) && jumpDelay.Wait() == false;
}

void Player::PerformAttack()
{


}

void Player::TryStep(vec3 dir)
{
	return;
	/*
	if (stepDelay.Wait()) return;

	vec3 pos = Position + dir/1.3f;

	if (pos == vec3())
		return;

	auto hit = Physics::LineTrace(pos, (pos - vec3(0, 0.85f, 0)), Physics::GetCollisionMask(LeadBody), {LeadBody});

	if (hit.hasHit == false)
		return;

	DebugDraw::Line(hit.position, hit.position + hit.normal);
	if (hit.normal.y < 0.9)
		return;



	vec3 hitPoint = hit.position;

	if (hitPoint == vec3())
		return;

	if (Physics::LineTrace(hitPoint + vec3(0, 0.05, 0), Position - vec3(0, 0.87f, 0), Physics::GetCollisionMask(LeadBody), { LeadBody }).hasHit == false)
	{
		return;
	}



	if (hitPoint.y > Position.y - 1 + 0.8f)
		return;

	if (Physics::SphereTrace(hitPoint + vec3(0,1,0) * 0.33f, hitPoint + vec3(0, 1, 0), 0.3f, Physics::GetCollisionMask(LeadBody), { LeadBody }).hasHit)
		return;

	if (Physics::SphereTrace(Position, Position + normalize(dir) * 0.2f, 0.3f, Physics::GetCollisionMask(LeadBody), { LeadBody }).hasHit)
		return;

	if (distance(hitPoint, Position) > 1.4)
		return;

	hit = Physics::LineTrace(Position, mix(Position, hitPoint, 1.1f) + vec3(0,1,0) * 0.2f, Physics::GetCollisionMask(LeadBody), {LeadBody});

	if (hit.hasHit)
	{

		return;
	}


	vec3 lerpPose = mix(Position, hitPoint, 0.0f);

	lerpPose.y = hitPoint.y + 1;

	float newOffset = Position.y - lerpPose.y;

	cameraHeightOffset += newOffset;
	Position.y -= newOffset;

	controller.SetPosition(lerpPose);

	Physics::SetBodyPosition(LeadBody,lerpPose);
	//DebugDraw::Line(lerpPose - vec3(0, 0.9f, 0), lerpPose + vec3(0, 1, 0), 10, 0.1f);

	//stepForceWalkDirection = normalize(MathHelper::XZ(hitPoint - Position));

	stepDelay.AddDelay(0.05f);
	afterStepDelay.AddDelay(0.1f);
	*/
}

void Player::Update()
{


	if (Input::GetAction("block")->Pressed())
	{

		Entity* test = Spawn("networkTestCube");

		test->Position = Camera::position + Camera::Forward() * 2.0f;
		test->Start();

	}

	/*
	vec3 lightmapColor = Level::Current->BspData.LinetraceLightmapColor(Camera::position * MAP_SCALE, (Camera::position + Camera::Forward() * 10.0f) * MAP_SCALE);

	Logger::Log(to_string(lightmapColor));


	for (int i = 0; i < 200; i++)
	{
		Level::Current->BspData.LinetraceLightmapColor(Camera::position * MAP_SCALE, (Camera::position + Camera::Forward() * 10.0f) * MAP_SCALE);
	}
	*/

	if (EngineMain::MainInstance->SimulatingGameTicks) return;

	UpdateWeaponSuppression();

	UpdateStamina();

	//auto lightData = Level::Current->BspData.GetLightvolColorPoint(Position * MAP_SCALE, true);

	//float lightLevel = LightVisibility::Compute(lightData);

	//printf("light level: %f \n", lightLevel);

	//Logger::Log("Voxel world memory: " + std::to_string(memMB) + " MB");


	//int value = SpatialSoundManager::GetVoxelValueAt(Camera::position);

	//Logger::Log("player sound voxel: " + to_string(value));

	//printf("%i \n",SkeletalMesh::skelMeshes);

	if (Input::GetAction("cameraView")->Pressed())
	{
		ThirdPersonView = !ThirdPersonView;
	}


	if (teleported == false && freeFly == false && false)
	{

		vec3 dif = controller.GetPosition() - oldPos;

		if (length(dif) > 0.25)
		{
			vec3 dir = normalize(controller.GetPosition() - oldPos);



			auto hit = Physics::LineTrace(oldPos, controller.GetPosition(), BodyType::World | BodyType::WorldSkybox);

			if (hit.hasHit)
			{
				controller.SetPosition(hit.position - dir * 0.5f);

			}

			vec3 offset = vec3(0, 0.1f, 0);

			hit = Physics::SphereTrace(oldPos + offset, controller.GetPosition() + offset, 0.3f, BodyType::World | BodyType::WorldSkybox);

			if (hit.hasHit)
			{
				controller.SetPosition(hit.shapePosition - offset);

			}
		}

	}
	teleported = false;
	oldPos = controller.GetPosition();

	Position = controller.GetSmoothPosition();


	if (controller.onGround)
	{
		coyoteTime.AddDelay(0.1f);
	}


	if (Input::LockCursor && dead == false)
	{

		

		//fovScale = mix(fovScale, 1.0f, 0.5f);

		float fovScale = Camera::FOV / 75.0f;

		cameraRotation.y += Input::MouseDelta.x * fovScale;
		cameraRotation.x -= Input::MouseDelta.y * fovScale;

		vec2 touchMovement = Hud.ScreenControls->TouchArea->GetTouchMovement();

		touchMovement /= -2.0;

		cameraRotation.y += touchMovement.x * fovScale;
		cameraRotation.x -= touchMovement.y * fovScale;

		cameraRotation.x = glm::clamp(cameraRotation.x, -80.0f, 80.0f);

		if (on_bike)
		{
			cameraRotation.x = glm::clamp(cameraRotation.x, -50.0f, 59.0f);
		}

	}


	vec2 input = Input::GetLeftStickPosition();

	input += Hud.ScreenControls->Joystick->InputPosition;

	if (Input::GetAction("forward")->Holding())
		input += vec2(0, 1);

	if (Input::GetAction("backward")->Holding())
		input += vec2(0, -1);

	if (Input::GetAction("left")->Holding())
		input += vec2(-1, 0);

	if (Input::GetAction("right")->Holding())
		input += vec2(1, 0);

	if (length(input) > 1)
		input = normalize(input);

	if (dead)
	{
		input = vec2(0);
	}

	moveInput = input;

	if (canRun)
	{

		if (Input::GetAction("dash")->Holding() && input.y > 0.4f && OnGround() && controller.isCrouched == false)
		{
			RunProgress += Time::DeltaTimeF * 4.0f;
		}
		else
		{
			RunProgress -= Time::DeltaTimeF * 4.0f;
		}
	}

	RunProgress = std::clamp(RunProgress, 0.0f, 1.0f);

	maxSpeed = controller.isCrouched ? CrouchSpeed : std::lerp(WalkSpeed, RunSpeed, RunProgress);

	//if(powerUpManager.IsPowerUpActive(PowerUpManager::IsPowerUpActive(PowerUpManager::PowerUpType::)))

	if (dead)
		maxSpeed = 0;

	kick.UpdateBeforeMovement();
	launch.Update(controller);
	launch.DrawDebug(Position);

	if (on_bike == false)
	{
		UpdateWalkMovement(input);
	}

	if (on_bike)
	{
		bike_progress += Time::DeltaTimeF * 3;
	}
	else
	{
		bike_progress -= Time::DeltaTimeF * 3;
	}

	bike_progress = glm::clamp(bike_progress, 0.0f, 1.0f);

	bikeMesh->Position = Position - vec3(0, 0.9f - 0.8f, 0);
	bikeMesh->Rotation = vec3(0, cameraRotation.y, 0);
	bikeMesh->Update();
	if (on_bike)
	{
		UpdateBikeMovement(input);
	}

	Position = controller.GetSmoothPosition();

	if (on_bike)
	{
		armsMesh->Rotation = bikeMesh->Rotation;
		armsMesh->Position = bikeMesh->Position;
		armsMesh->PasteAnimationPose(bikeMesh->GetAnimationPose());
	}
	else
	{

	}


	vec3 playerForward = MathHelper::GetForwardVector(vec3(0, cameraRotation.y, 0));

	cameraHeightOffset = mix(cameraHeightOffset, 0.0f, Time::DeltaTimeF * 5.0f);
	Camera::position = Position + vec3(0, 0.7, 0) - vec3(0, 0.25f, 0) * bike_progress + vec3(0, 1, 0) * cameraHeightOffset + playerForward * 0.1f;



	Camera::rotation = cameraRotation;
	Camera::ApplyCameraShake(Time::DeltaTimeF);

	vec3 right = MathHelper::GetRightVector(Camera::rotation);

	Camera::rotation.z = -dot(velocity, right) * mix(-0.2f, 0.3f, bike_progress);

	if (dead)
		Camera::rotation.z = lerp(Camera::rotation.z, 30, std::min(deathAnimDelay.GetProgress(), 1.0f));

	if (InThirdPerson() == false)
	{
		UpdateBody();
	}



	if (Input::GetAction("bike")->Holding() && OnGround())
	{
		StartBike();
	}
	else
	{
		StopBike();
	}

	bool dashEnded = false;

	if (wasDashing && dashProgress.Wait() == false)
	{
		dashEnded = true;
	}

	wasDashing = false;
	if (dashProgress.Wait())
	{
		controller.SetVelocity(dashVector);
		wasDashing = true;
	}
	else
	{

		if (dashEnded)
		{
			controller.SetVelocity(normalize(dashVector) * DashExitSpeed);
			dashExit.AddDelay(DashExitTime);
		}

		if (Input::GetAction("dash")->Pressed() && canDash && HasStamina())
		{

			vec3 dashDir = right * input.x + playerForward * input.y;

			if (length(input) < 0.1)
			{
				dashDir = playerForward;
			}

			dashVector = dashDir * DashSpeed;

			dashProgress.AddDelay(DashTime);

			ConsumeStamina();

		}
	}

	// After the dash: the kick lunge sets the velocity the physics uses next.
	kick.Update();
	slam.Update();


	if (dead == false)
	{
		if (Input::GetAction("qSave")->Pressed())
		{
			GameSaveSystem::SaveGameToFile("quicksave");
			Hud.ShowMinorMessage("Saved game to slot: quicksave");
		}
	}

	if (Input::GetAction("qLoad")->Pressed())
	{
		GameSaveSystem::LoadGameFromFile("quicksave");
	}

	if (dead == false)
	{

		// Weapon switching logic based on current mode
		if (weaponSystemMode == WeaponSystemMode::Slots && !weaponSuppressed)
		{
			// Lazy switching: the selection (currentEntry) changes at once, the
			// weapon follows as soon as the held one allows it.
			if (!currentEntry.Empty() && !IsHoldingGridEntry(currentEntry))
			{
				if (currentWeapon == nullptr || currentWeapon->CanChangeSlot())
					EquipGridEntry(currentEntry);
			}
		}
		else if (weaponSystemMode == WeaponSystemMode::Inventory)
		{
			// Inventory-based weapon switching with lazy loading
			UpdateInventoryWeaponSwitch();
		}

		if (currentWeapon && currentWeapon->SupportsOffhandWeapon == false)
			disableOffhandWeapon = true;

		// Offhand weapon management (Slots mode only)
		// In Inventory mode, offhand is managed through OffhandWeapon or DualWeapon items
		if (weaponSystemMode == WeaponSystemMode::Slots && !weaponSuppressed)
		{
			if (disableOffhandWeapon)
			{
				offhandWeapon = 0;
			}
			else
			{
				// An owned offhand weapon is always selected - never leave the slot on
				// the empty hand (index 0), e.g. after loading an older save.
				if (offhandWeapons.size() > 1
					&& (desiredOffhandWeapon < 1 || desiredOffhandWeapon >= (int)offhandWeapons.size()))
					desiredOffhandWeapon = 1;

				offhandWeapon = desiredOffhandWeapon;
			}

			if (offhandWeapons.empty() == false)
			{

				if (currentOffhandWeapon != nullptr)
				{
					if (currentOffhandWeapon->ClassName != offhandWeapons[offhandWeapon])
					{
						if (currentOffhandWeapon->CanChangeSlot())
						{
							SwitchWeaponOffhand(offhandWeapons[offhandWeapon]);
						}

					}
				}
				else
				{
					SwitchWeaponOffhand(offhandWeapons[offhandWeapon]);
				}
			}
		}

		// Adaptive input handling - works with both Slots and Inventory modes
		if (weaponSystemMode == WeaponSystemMode::Slots)
		{
			// Left-hand column: Q steps through the offhand items.
			if (Input::GetAction("slotMelee")->Pressed())
				CycleOffhand(1);

			// Gamepad: the D-pad drives the grid.
			if (Input::GetAction("gridLeft")->Pressed())
				GridMoveColumn(-1);
			if (Input::GetAction("gridRight")->Pressed())
				GridMoveColumn(1);
			if (Input::GetAction("gridUp")->Pressed())
				GridMoveRow(-1);
			if (Input::GetAction("gridDown")->Pressed())
				GridMoveRow(1);

			// Weapon grid: a key picks its column, pressing it again steps down.
			static const char* kSlotActions[] = { "slot1", "slot2", "slot3", "slot4", "slot5", "slot6" };
			for (int column = 0; column < 6; ++column)
			{
				if (Input::GetAction(kSlotActions[column])->Pressed())
					PressSlotKey(column);
			}

			if (Input::GetAction("lastSlot")->Pressed())
			{
				weaponGridShowRequests++;
				gridCursorOffhand = false;
				if (const WeaponGridEntry* last = FindGridEntry(lastEntry.uuid, lastEntry.pair))
					SelectGridEntry(*last);
			}

			// Mouse wheel: up = previous, down = next.
			if (Input::MouseScrollDelta > 0.0f)
				StepWeapon(-1);
			else if (Input::MouseScrollDelta < 0.0f)
				StepWeapon(1);
		}
		else if (weaponSystemMode == WeaponSystemMode::Inventory)
		{
			// Inventory-based system (uses inventory indices)
			// Pressing the same weapon key twice will hide/unequip the weapon

			if (Input::GetAction("slot1")->Pressed())
			{
				if (inventory.size() > 0)
				{
					SwitchToInventoryItem(inventory[0].uid, false);
				}
			}

			if (Input::GetAction("slot2")->Pressed())
			{
				if (inventory.size() > 1)
				{
					SwitchToInventoryItem(inventory[1].uid, false);
				}
			}

			if (Input::GetAction("slot3")->Pressed())
			{
				if (inventory.size() > 2)
				{
					SwitchToInventoryItem(inventory[2].uid, false);
				}
			}

			if (Input::GetAction("slot4")->Pressed())
			{
				if (inventory.size() > 3)
				{
					SwitchToInventoryItem(inventory[3].uid, false);
				}
			}

			if (Input::GetAction("slot5")->Pressed())
			{
				if (inventory.size() > 4)
				{
					SwitchToInventoryItem(inventory[4].uid, false);
				}
			}

			if (Input::GetAction("slot6")->Pressed())
			{

				Logger::Log("Inventory size: " + to_string(inventory.size()));

				if (inventory.size() > 5)
				{
					SwitchToInventoryItem(inventory[5].uid, false);
				}
			}

			if (Input::GetAction("lastSlot")->Pressed())
			{
				SwitchToInventoryItem(lastInventoryUUID, false);
			}

			if (Input::GetAction("inventory")->Pressed())
			{
				Spawn("inventory_menu")->Start();
			}

		}

		UpdateInteraction();
	}

	UpdateWeapon();

}

void Player::AsyncUpdate()
{

	if (EngineMain::MainInstance->SimulatingGameTicks) return;

	if (InThirdPerson())
	{
		UpdateBody();
	}

	{
		auto pose = bodyAnimator.GetResultPose();
		//pose.SetBoneTransform();

		if (InThirdPerson())
		{
			if (currentWeapon && !kick.HidesWeapons())
			{

				pose = currentWeapon->ApplyWeaponAnimation(pose);

			}
		}
		else
		{
			mat4 scale0 = scale(vec3(0));
			pose.SetBoneTransform("neck_01", scale0);
			pose.SetBoneTransform("upperarm_r", scale0);
			pose.SetBoneTransform("upperarm_l", scale0);

			if (cameraRotation.x < 0)
				pose.SetBoneTransform("spine_03", scale0);
		}


		bodyMesh->PasteAnimationPose(pose);
	}

	controller.Update(Time::DeltaTimeF);
	bodyAnimator.Update();

	UpdateCurrentRestrictedArea();

	auto& portals = Level::Current->BspData.portals;

	for (auto& portal : portals)
	{
		//DebugDraw::Path(portal.vertices, 0.01f, 0.1f);
	}

	Rotation = vec3(0, cameraRotation.y, 0);

}

void Player::LateUpdate()
{

	if (EngineMain::MainInstance->Paused == false)
		if (Input::GetAction("pause")->Pressed())
		{
			PauseGameManager::SetGamePaused(!PauseGameManager::GetGamePaused());

		}


	if (CurrentMaxRestrictionLevel > CurrentClearance)
	{
		observationTarget->tags.insert("trespassing");
	}

	Hud.Update();

	if (EngineMain::MainInstance->Paused)
	{
		return;
	}

	float fovScale = Camera::FOV / 75.0f;

	glm::vec3 rotationDelta(0.0f);

	const glm::vec2 lateDelta =
		EngineMain::MainInstance->PullAdditionalMouseDelta();

	rotationDelta.y = lateDelta.x * fovScale;
	rotationDelta.x = -lateDelta.y * fovScale;

	// Preserve the previous pitch.
	const float previousPitch = cameraRotation.x;

	// Update the entire rotation accumulator.
	cameraRotation += rotationDelta;

	// Clamp pitch.
	cameraRotation.x = glm::clamp(cameraRotation.x, -80.0f, 80.0f);

	// Calculate the actual applied rotation.
	// Horizontal movement remains completely unchanged.
	rotationDelta.x = cameraRotation.x - previousPitch;

	// Apply the same rotation to the camera.
	Camera::rotation += rotationDelta;

	// Apply the exact same rotation to weapons.
	if (currentOffhandWeapon)
	{
		currentOffhandWeapon->Rotation += rotationDelta;
		currentOffhandWeapon->Position = MathHelper::RotateAroundPoint(
			currentOffhandWeapon->Position,
			Camera::position,
			rotationDelta
		);
	}

	if (currentWeapon)
	{
		currentWeapon->Rotation += rotationDelta;
		currentWeapon->Position = MathHelper::RotateAroundPoint(
			currentWeapon->Position,
			Camera::position,
			rotationDelta
		);
	}

	// The kick: the orbit's mouse speed and pitch limits in its pause, and the kick viewmodel on the final camera.
	kick.UpdateCamera();

	if (playerLight)
	{
		playerLight->Position = Camera::position;
		playerLight->Rotation = Camera::rotation;

	}

	armsMesh->Rotation = Camera::rotation;
	armsMesh->Position = Camera::position;
	armsMesh->Visible = !kick.HidesWeapons();   // the kick viewmodel is a whole body with its own arms; the bare arms would clip into it
	bodyMesh->Visible = !(kick.IsKicking() && !InThirdPerson());   // and so is a second body: hidden while the kick viewmodel shows

	

}

void Player::UpdateThirdPersonCamera()
{

	vec3 forward = normalize(MathHelper::XZ(Camera::Forward()));

	Camera::position = Position;
	Camera::position -= forward * 0.1f;

	vec3 startPos = Position + vec3(0, 1, 0);

	vec3 targetCameraPos = Camera::position + vec3(0, 0.4f, 0);

	targetCameraPos += Camera::Forward() * -2.4f;
	targetCameraPos += Camera::Up() * 0.7f;
	//targetCameraPos += Camera::Right() * 0.05f;

	auto hit = Physics::SphereTrace(startPos, targetCameraPos, 0.3f, BodyType::GroupCollisionTest, {}, { this });
	if (hit.hasHit)
	{
		Camera::position = hit.shapePosition;
	}
	else
	{
		Camera::position = targetCameraPos;
	}



}

void Player::UpdateBody()
{

	if (EngineMain::MainInstance->SimulatingGameTicks) return;

	vec2 relativeMovement = vec2();
	relativeMovement.x = glm::dot(velocity, MathHelper::GetRightVector(bodyMesh->Rotation));
	relativeMovement.y = glm::dot(velocity, MathHelper::GetForwardVector(bodyMesh->Rotation));

	bodyAnimator.relativeMovement = relativeMovement;
	bodyAnimator.crouched = controller.isCrouched;

	vec3 playerForward = MathHelper::GetForwardVector(vec3(0, cameraRotation.y, 0));


	bodyMesh->Position = Position - vec3(0, controller.height / 2.0f, 0) - playerForward * 0.2f;
	bodyMesh->Rotation.y = cameraRotation.y;

	if (InThirdPerson())
	{
		bodyMesh->Position = Position - vec3(0, controller.height / 2.0f, 0);
	}


	//std::unordered_map<std::string, mat4> poseT;
	//poseT["thigh_r"] = translate(Camera::position + Camera::Forward()) * scale(vec3(0.01f));
	//bodyMesh->ApplyWorldSpaceBoneTransforms(poseT);

	float cameraHeight = controller.GetCameraHeight();

	if (InThirdPerson())
	{
		UpdateThirdPersonCamera();
	}
	else
	{
		//Camera::position = MathHelper::DecomposeMatrix(bodyMesh->GetBoneMatrixWorld("head")).Position + playerForward * 0.3f;



		if (dead)
		{
			cameraHeight = lerp(cameraHeight, 0.2f, std::min(deathAnimDelay.GetProgress(), 1.0f));
		}

		Camera::position = bodyMesh->Position + WorldOrientationManager::TransformDirectionToWorld(playerForward) * 0.3f + WorldOrientationManager::GetUpVector() * cameraHeight;

		float feetHeight = controller.GetSmoothPosition().y - controller.height / 2.0f;

		vec3 feetPos = controller.GetSmoothPosition();
		feetPos.y = feetHeight;

		float maxCameraHeight = 1.0f;

		auto hit = Physics::SphereTrace(feetPos + vec3(0, 0.5f, 0), feetPos + vec3(0, maxCameraHeight, 0), 0.2, BodyType::World);

		float distance = hit.fraction * (maxCameraHeight - 0.5f) + 0.5f;

		controller.cameraHeightCrouching = distance;

	}

	observationTarget->position = Position + vec3(0, 0.65f, 0);


	Physics::SetBodyPosition(hitbox, bodyMesh->Position + WorldOrientationManager::TransformDirectionToWorld(playerForward) * 0.1f + WorldOrientationManager::GetUpVector() * cameraHeight - vec3(0, 0.3, 0));


}

bool Player::InThirdPerson()
{

	if (currentWeapon)
	{
		return ThirdPersonView && !currentWeapon->ForceFirstPerson;
	}

	return ThirdPersonView;
}



void Player::OnDamage(float Damage, Entity* DamageCauser, Entity* Weapon)
{

	if (dead)return;

	if (freeFly)return;

	Entity::OnDamage(Damage, DamageCauser, Weapon);

	ScoreSystem::Instance().takeDamage(Damage);

	if (Health <= 0)
	{
		Death();
	}

}

void Player::OnRadialDamage(float Damage, vec3 Origin, Entity* DamageCauser, Entity* Weapon)
{
	// The player has no hit zone multipliers, so a blast hurts him like any other hit: with the camera shake and the blood.
	const vec3 point = Position;
	OnPointDamage(Damage, point, RadialDirection(Origin, point), "", DamageCauser, Weapon);
}

void Player::OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon)
{

	if (powerUpManager.IsPowerUpActive(PowerUpManager::PowerUpType::Invincibility))
	{
		return;
	}

	Entity::OnPointDamage(Damage, Point, Direction, bone, DamageCauser, Weapon);

	vec3 right = Camera::Right();
	vec3 forward = Camera::Forward();

	float hitFromRight = dot(Direction, right);
	float hitFromFront = dot(Direction, forward);

	// Damage scaling (clamped)
	float damageScale = lerp(glm::clamp(Damage / 6.0f, 0.02f, 1.0f), 0.2f, 0.2f);

	vec3 rotationAmplitude;
	rotationAmplitude.x = -hitFromFront * 4.0f * damageScale; // pitch
	rotationAmplitude.y = 0.0f;                                // yaw (unused)
	rotationAmplitude.z = -hitFromRight * 6.0f * damageScale;  // roll

	CameraShake damageShake(
		0.05f,                    // interp in (snappy)
		0.6f,                    // duration
		vec3(0.0f),               // position amplitude (none)
		vec3(0.0f),               // position frequency
		rotationAmplitude,        // rotation amplitude (degrees)
		vec3(15.4f),              // rotation frequency (sharp)
		1.0f,                     // falloff
		CameraShake::SingleWave
	);

	Camera::AddCameraShake(damageShake);

	GlobalParticleSystem::SpawnParticleAt("hit_flesh", Point - vec3(0, 0.5f, 0), MathHelper::FindLookAtRotation(Direction, vec3(0)), vec3(Damage / 10.0f));

}

void Player::UpdateCurrentRestrictedArea()
{

	int currentAreaLevel = 0;

	auto results = Physics::PointTrace(Position, BodyType::Area1);

	for (auto result : results)
	{

		RestrictedArea* area = dynamic_cast<RestrictedArea*>(result.entity);

		if (area == nullptr) continue;

		if (area->RestrictionLevel > currentAreaLevel)
			currentAreaLevel = area->RestrictionLevel;

	}

	CurrentMaxRestrictionLevel = currentAreaLevel;

}

void Player::Serialize(json& target)
{

	Entity::Serialize(target);

	SERIALIZE_FIELD(target, cameraRotation);
	SERIALIZE_FIELD(target, velocity);
	SERIALIZE_FIELD(target, currentSlot);
	SERIALIZE_FIELD(target, weaponSlots);
	SERIALIZE_FIELD(target, currentEntry);
	SERIALIZE_FIELD(target, lastEntry);
	SERIALIZE_FIELD(target, characterId);

	// The currently-equipped weapon(s) may have fired (or reloaded) since the
	// last time they were unequipped, which is the only other point their
	// ownedWeapons entry gets refreshed - bring it up to date now so the save
	// reflects their real, current magazine count rather than whatever it was
	// when they were last drawn.
	if (currentWeapon)
		SyncOwnedWeaponData(currentWeapon->Data);
	if (currentOffhandWeapon)
		SyncOwnedWeaponData(currentOffhandWeapon->Data);
	SERIALIZE_FIELD(target, ownedWeapons);

	SERIALIZE_FIELD(target, RunProgress);
	SERIALIZE_FIELD(target, weaponSuppressed);
	SERIALIZE_FIELD(target, mainWasSuppressed);
	SERIALIZE_FIELD(target, offhandWasSuppressed);

	SERIALIZE_FIELD(target, NpcSimulationManager::worldSimulationState);

	SERIALIZE_FIELD(target, offhandWeapons);
	SERIALIZE_FIELD(target, offhandWeapon);
	SERIALIZE_FIELD(target, desiredOffhandWeapon);

	// Serialize inventory system
	target["weaponSystemMode"] = static_cast<int>(weaponSystemMode);
	SERIALIZE_FIELD(target, inventory);
	SERIALIZE_FIELD(target, currentInventoryUUID);
	SERIALIZE_FIELD(target, lastInventoryUUID);

	SERIALIZE_FIELD(target, currentMainWeaponUUID);
	SERIALIZE_FIELD(target, currentOffhandWeaponUUID);
	SERIALIZE_FIELD(target, ammoCounts);

	target["moveState"] = static_cast<int>(moveState);
	SERIALIZE_FIELD(target, mantleDelay);
	SERIALIZE_FIELD(target, mantleStartPosition);
	SERIALIZE_FIELD(target, mantleTargetPosition);
	SERIALIZE_FIELD(target, mantleProgress);
	SERIALIZE_FIELD(target, mantleSnapPosition);



	SERIALIZE_FIELD(target, keysInventory);

	json mainWeaponData;
	if (currentWeapon)
	{
		currentWeapon->Serialize(mainWeaponData);
	}
	SERIALIZE_FIELD(target, mainWeaponData);

	json offhandWeaponData;
	if (currentOffhandWeapon)
	{
		currentOffhandWeapon->Serialize(offhandWeaponData);
	}
	SERIALIZE_FIELD(target, offhandWeaponData);


	SERIALIZE_FIELD(target, powerUpManager);

}

void Player::Deserialize(json& source)
{

	Entity::Deserialize(source);

	// Never saved: a loaded player is not launched or kicking (and the controller gets its gravity back).
	kick.Cancel();
	slam.Cancel();
	launch.Clear(controller);

	DESERIALIZE_FIELD(source, cameraRotation);
	DESERIALIZE_FIELD(source, velocity);
	DESERIALIZE_FIELD(source, currentSlot);
	DESERIALIZE_FIELD(source, weaponSlots);

	// Old saves won't have this field - ownedWeapons just starts empty, and every
	// weapon in weaponSlots/inventory falls back to its "never persisted, top up
	// fresh" default the next time it's equipped (see WeaponFirearm::SetData).
	DESERIALIZE_FIELD(source, ownedWeapons);

	DESERIALIZE_FIELD(source, characterId);
	ApplyCharacter(characterId);   // sets AkimboPerk and rebuilds the grid from ownedWeapons

	if (source.contains("currentEntry"))
	{
		DESERIALIZE_FIELD(source, currentEntry);
		DESERIALIZE_FIELD(source, lastEntry);
	}
	else
	{
		MigrateOldSlotSelection();
	}

	DESERIALIZE_FIELD(source, RunProgress);
	DESERIALIZE_FIELD(source, weaponSuppressed);
	DESERIALIZE_FIELD(source, mainWasSuppressed);
	DESERIALIZE_FIELD(source, offhandWasSuppressed);

	DESERIALIZE_FIELD(source, NpcSimulationManager::worldSimulationState);

	DESERIALIZE_FIELD(source, offhandWeapons);
	DESERIALIZE_FIELD(source, offhandWeapon);
	DESERIALIZE_FIELD(source, desiredOffhandWeapon);

	DESERIALIZE_FIELD(source, currentMainWeaponUUID);
	DESERIALIZE_FIELD(source, currentOffhandWeaponUUID);
	DESERIALIZE_FIELD(source, ammoCounts);

	// Deserialize inventory system
	if (source.contains("weaponSystemMode"))
	{
		weaponSystemMode = static_cast<WeaponSystemMode>(source["weaponSystemMode"].get<int>());
	}
	DESERIALIZE_FIELD(source, inventory);
	DESERIALIZE_FIELD(source, currentInventoryUUID);
	DESERIALIZE_FIELD(source, lastInventoryUUID);

	if (source.contains("moveState"))
		moveState = static_cast<MoveState>(source["moveState"].get<int>());
	DESERIALIZE_FIELD(source, mantleDelay);
	DESERIALIZE_FIELD(source, mantleStartPosition);
	DESERIALIZE_FIELD(source, mantleTargetPosition);
	DESERIALIZE_FIELD(source, mantleProgress);
	DESERIALIZE_FIELD(source, mantleSnapPosition);

	DESERIALIZE_FIELD(source, keysInventory);

	// Restore weapon based on mode
	if (weaponSystemMode == WeaponSystemMode::Slots)
	{
		DestroyWeapon();
		if (const WeaponGridEntry* entry = FindGridEntry(currentEntry.uuid, currentEntry.pair))
			EquipGridEntry(*entry);
		else if (!weaponGrid.empty())
			SelectGridEntry(weaponGrid.front(), true);
		SwitchWeaponOffhand(offhandWeapons[offhandWeapon]);
	}
	else if (weaponSystemMode == WeaponSystemMode::Inventory)
	{

		for (auto& item : inventory)
		{
			item.mainWeaponData.inventoryUUID = item.uid;
			item.offhandWeaponData.inventoryUUID = item.uid;
		}

		currentInventoryUUID = "";

		if (currentMainWeaponUUID.empty() == false)
		{

			std::string mainWeaponUUIDToSwitch = currentMainWeaponUUID;
			DestroyWeapon();
			currentMainWeaponUUID = "";

			SwitchToInventoryItem(mainWeaponUUIDToSwitch, true);
		}

		if (currentOffhandWeaponUUID.empty() == false)
		{

			std::string offhandWeaponUUIDToSwitch = currentOffhandWeaponUUID;
			DestroyWeaponOffhand();
			currentOffhandWeaponUUID = "";

			SwitchToInventoryItem(offhandWeaponUUIDToSwitch, true);
		}

	}


	controller.SetVelocity(velocity);
	Teleport(Position);

	if (currentWeapon)
	{
		json mainWeaponData;
		DESERIALIZE_FIELD(source, mainWeaponData);
		currentWeapon->Deserialize(mainWeaponData);
	}

	if (currentOffhandWeapon)
	{
		json offhandWeaponData;
		DESERIALIZE_FIELD(source, offhandWeaponData);
		currentOffhandWeapon->Deserialize(offhandWeaponData);
	}

	if (weaponSuppressed)
	{
		TrySuppressWeapons(true);
	}

	DESERIALIZE_FIELD(source, powerUpManager);

}

void Player::Teleport(vec3 target)
{

	teleported = true;

	Position = target;
	oldPos = Position;

	controller.SetPosition(target);
	controller.heightSmoothOffset = 0;


}

void Player::MoveTo(vec3 target)
{

	auto hit = Physics::SphereTrace(Position, target, 0.2f, BodyType::World | BodyType::WorldSkybox);

	if (hit.hasHit)
	{

		target = hit.shapePosition;

	}

	Position = target;

	controller.SetPosition(target);
	controller.heightSmoothOffset = 0;

}

void Player::StartBike()
{
	if (on_bike) return;

	bikeMesh->PlayAnimation("draw", true, 0.7f);
	on_bike = true;
}

void Player::StopBike()
{
	if (on_bike == false) return;

	bikeMesh->PlayAnimation("hide", true, 0.7f);
	on_bike = false;
}

void Player::ToggleBike()
{
	if (on_bike)
	{
		StopBike();
	}
	else
	{
		StartBike();
	}
}

void Player::LoadAssets()
{
	//bikeMesh->LoadFromFile("GameData/models/player/bike/bike.glb");
	//bikeMesh->TexturesLocation = "GameData/models/player/bike/textures/";
	//bikeMesh->PreloadAssets();
	bikeMesh->PlayAnimation("hide", true);

	armsMesh->LoadFromFile(Weapon::ArmsModelPath);
	armsMesh->PreloadAssets();
	armsMesh->IsViewmodel = true;

	bodyMesh->LoadFromFile("GameData/models/player/body/player_body.glb");
	bodyMesh->GravityAlignedRotation = true;
	//bodyMesh->LoadFromFile("GameData/models/npc/guard.glb/");
	bodyMesh->DepthPrePath = false;
	bodyMesh->Masked = true;
	//bodyMesh->TexturesLocation = "GameData/models/npc/guard.glb/";
	bodyMesh->PreloadAssets();
	bodyMesh->CastDetailShadows = false;
	bodyMesh->Scale = vec3(0.94f);

	kick.LoadAssets();   // the kick viewmodel (kick.glb)

	bodyAnimator.LoadAssetsIfNeeded();

}

void Player::OnLevelEnd()
{
	Hud.SetVisible(false);

	kick.Cancel();

	if (currentWeapon)
	{
		currentWeapon->Destroy();
		currentWeapon = nullptr;
	}


	if (currentOffhandWeapon)
	{
		currentOffhandWeapon->Destroy();
		currentOffhandWeapon = nullptr;
	}


}

// ─────────────────────────────────────────────────────────────────────────────
// EnterLadder
//
// Called by StartedTouchLadder when the touch count goes from 0 → 1.
// Guards against interrupting mantling or other high-priority states.
// ─────────────────────────────────────────────────────────────────────────────
// ─────────────────────────────────────────────────────────────────────────────
// EnterLadder
//
// Called by StartedTouchLadder (touch count 0→1) AND each frame by
// TryGrabLadderDeferred while the player is non-grounded inside a trigger.
// Guards against interrupting mantling or other high-priority states.
// ─────────────────────────────────────────────────────────────────────────────
void Player::EnterLadder(float inputY)
{
	if (IsMantling()) return;
	if (IsOnLadder()) return;

	float pitch = cameraRotation.x;
	float climbVel = 0.0f;

	if (pitch < -LadderLookDeadZone)
		climbVel = inputY * LadderClimbSpeed;        // looking up:   W=up,   S=down
	else if (pitch > LadderLookDeadZone)
		climbVel = -inputY * LadderClimbSpeed;       // looking down: W=down, S=up

	// FIX 1: Only reject 0 velocity if the player is grounded.
	// If they are airborne and holding W towards the ladder, let them grab it 
	// even if they are looking horizontally! They will just hang in place.
	if (climbVel == 0.0f && controller.onGround)
		return;

	// Backing into the ladder (inputY < 0) only makes sense when already falling.
	if (inputY < 0.0f && velocity.y > -0.6f)
		return;

	// Grounded top-descent guard
	if (pitch > LadderLookDeadZone && inputY > 0.0f && controller.onGround)
	{
		// FIX 2: If your physics engine has grounded delays, you might need 
		// to ensure they aren't actually falling before returning here.
		// If controller.GetVelocity().y is negative, they've stepped off.
		if (controller.GetVelocity().y >= -0.1f)
			return;
	}

	StopSlide();
	controller.UnCrouch();

	// Only here, once the ladder is really grabbed: this function also runs every frame the player hangs in a
	// ladder trigger without grabbing, and that must not end a launch or a kick.
	kick.Cancel();
	launch.Clear(controller);

	controller.SetVelocity(vec3(0));
	velocity = vec3(0);

	moveState = MoveState::OnLadder;
	controller.SetLadderMode(true);
}

// ─────────────────────────────────────────────────────────────────────────────
// TryGrabLadderDeferred
//
// Call this every frame from your movement-update dispatcher whenever:
//   moveState != OnLadder  &&  numTouchingLadders > 0
//
// EnterLadder blocks grabs while the player is grounded so they can stand
// at a ladder's base or walk away from the trigger freely.  Once the player
// steps off a ledge — becoming non-grounded while still inside the trigger —
// that guard no longer applies and EnterLadder will succeed, giving the
// natural "lean off the edge → catch the ladder" feel for top descents.
//
// The velocity.y <= 0 check prevents accidental grabs mid-jump (the player
// must be falling, not ascending).
// ─────────────────────────────────────────────────────────────────────────────
void Player::TryGrabLadderDeferred(float inputY)
{
	if (IsOnLadder()) return;
	if (numTouchingLadders <= 0) return;
	if (jumpDelay.Wait()) return;
	if (controller.onGround) return;          // still grounded — too early
	if (controller.GetVelocity().y > 0.0f) return; // rising (jump) — don't grab

	EnterLadder(inputY);
}

// ─────────────────────────────────────────────────────────────────────────────
// ExitLadder
//
// Called when the player is no longer touching any ladder.
// Also called from UpdateStateLadder on jump-dismount.
// ─────────────────────────────────────────────────────────────────────────────
void Player::ExitLadder()
{
	if (!IsOnLadder()) return;
	moveState = MoveState::Default;

	// Restore the pre-ladder physics body (stepHeight = 0.4) and re-enable
	// gravity integration in CharacterController::Update().
	controller.SetLadderMode(false);
}

// ─────────────────────────────────────────────────────────────────────────────
// UpdateStateLadder  (called from UpdateWalkMovement dispatcher)
//
// Runs every frame while the player is on a ladder.
// ─────────────────────────────────────────────────────────────────────────────
void Player::UpdateStateLadder(vec2 input)
{
	// Safety: if somehow all triggers fired without matching enter, bail.
	if (numTouchingLadders <= 0)
	{
		ExitLadder();
		return;
	}

	// ── Jump: dismount the ladder ─────────────────────────────────────────────
	if (Input::GetAction("jump")->PressedBuffered())
	{
		ExitLadder();  // also calls SetLadderMode(false) and restores gravity

		// Push the player away from the ladder so they don't immediately re-grab.
		// "Away" = backwards relative to camera yaw (opposite of where they face).
		vec3 away = -MathHelper::GetForwardVector(vec3(0, cameraRotation.y, 0));
		controller.SetVelocity(away * 3.5f + vec3(0, 5.0f, 0));
		jumpDelay.AddDelay(0.35f);
		return;
	}

	// ── Vertical speed from input + camera pitch ──────────────────────────────
	//
	// Camera pitch convention: negative = looking up, positive = looking down.
	//
	// When looking up   (pitch < -deadZone): W (input.y > 0) → climb up   (+y)
	// When looking down (pitch > +deadZone): W (input.y > 0) → climb down (-y)
	// Within the dead zone (roughly horizontal): no vertical effect from W/S.
	//
	float pitch = cameraRotation.x;
	float climbVel = 0.0f;

	if (pitch < -LadderLookDeadZone)
	{
		// Looking up — forward = climb up.
		climbVel = input.y * LadderClimbSpeed;
	}
	else if (pitch > LadderLookDeadZone)
	{
		// Looking down — forward = climb down (mirrored).
		climbVel = -input.y * LadderClimbSpeed;
	}
	// else: looking horizontally — no vertical movement from W/S.

	// ── Lock horizontal, apply vertical ──────────────────────────────────────
	// Zero XZ velocity every frame — the player is glued to the ladder.
	// Gravity is suppressed by controller.suppressGravity so this Y value
	// is exactly what gets integrated — no fighting against manual gravity.
	controller.SetVelocity(vec3(0.0f, climbVel, 0.0f));

	// ── Bottom-of-ladder exit ─────────────────────────────────────────────────
	// Exit whenever the player is grounded and not actively climbing upward.
	// This covers:
	//   climbVel == 0  — idle at ground (bottom or any mid-ladder floor)
	//   climbVel <  0  — descending, reached the ground (the reported fix)
	//
	// Using <= 0 was previously unsafe because a player could enter OnLadder
	// while grounded at the top of a platform, making climbVel < 0 + onGround
	// fire immediately.  That path is now closed: TryGrabLadderDeferred only
	// runs when !onGround, so by the time the player is in OnLadder state the
	// only way onGround can be true again while descending is at the real bottom.
	if (climbVel <= 0.0f && controller.onGround)
	{
		ExitLadder();
		return;
	}

	// Update position tracking so the inter-frame safety check in Update()
	// doesn't flag the sudden velocity change as a teleport.
	oldPos = controller.GetPosition();
}

// ─────────────────────────────────────────────────────────────────────────────
// StartedTouchLadder / StoppedTouchLadder  (called by ladder trigger volumes)
// ─────────────────────────────────────────────────────────────────────────────

void Player::StartedTouchLadder()
{
	numTouchingLadders++;

}

void Player::StoppedTouchLadder()
{
	numTouchingLadders = std::max(0, numTouchingLadders - 1);
	if (numTouchingLadders == 0 && IsOnLadder())
		ExitLadder();
}

CONSOLE_FUNC("kit.weapons", "kit.weapons gives all weapons")
{

	Player::Instance->AddWeaponByName("weapon_cane");
	Player::Instance->AddWeaponByName("weapon_crucifix");

	Player::Instance->AddWeaponByName("weapon_twinsword");


	Player::Instance->AddWeaponByName("weapon_pistol");
	Player::Instance->AddWeaponByName("weapon_pistol");
	Player::Instance->AddWeaponByName("weapon_pistol");
	Player::Instance->AddWeaponByName("weapon_revolver");

	Player::Instance->AddWeaponByName("weapon_shotgun");
	Player::Instance->AddWeaponByName("weapon_shotgun");
	Player::Instance->AddWeaponByName("weapon_shotgun");
	Player::Instance->AddWeaponByName("weapon_sawed");

	Player::Instance->AddWeaponByName("weapon_mpsd");
	Player::Instance->AddWeaponByName("weapon_mpsd");
	Player::Instance->AddWeaponByName("weapon_mpsd");

	Player::Instance->AddWeaponByName("weapon_cannon");
	Player::Instance->AddWeaponByName("weapon_cannon");
	Player::Instance->AddWeaponByName("weapon_cannon");
	Player::Instance->AddWeaponByName("weapon_cannon");

	Player::Instance->AddWeaponByName("weapon_dynamite");
	Player::Instance->AddWeaponByName("weapon_dynamite");
	Player::Instance->AddWeaponByName("weapon_dynamite");
	Player::Instance->AddWeaponByName("weapon_molotov");
	Player::Instance->AddWeaponByName("weapon_molotov");
	Player::Instance->AddWeaponByName("weapon_molotov");
}

CONSOLE_FUNC("kit.hunter", "kit.weapons gives all weapons")
{

	Player::Instance->AddWeaponByName("weapon_crucifix");

	Player::Instance->AddWeaponByName("weapon_twinsword");


	Player::Instance->AddWeaponByName("weapon_pistol");
	Player::Instance->AddWeaponByName("weapon_pistol");
	Player::Instance->AddWeaponByName("weapon_pistol");

	Player::Instance->AddWeaponByName("weapon_shotgun");
	Player::Instance->AddWeaponByName("weapon_shotgun");
	Player::Instance->AddWeaponByName("weapon_shotgun");


	Player::Instance->AddWeaponByName("weapon_mpsd");
	Player::Instance->AddWeaponByName("weapon_mpsd");
	Player::Instance->AddWeaponByName("weapon_mpsd");

	Player::Instance->AddWeaponByName("weapon_cannon");
	Player::Instance->AddWeaponByName("weapon_cannon");
	Player::Instance->AddWeaponByName("weapon_cannon");
	Player::Instance->AddWeaponByName("weapon_cannon");
}

CONSOLE_FUNC("weapon.give", "weapon.give <weapon_name>")
{
	std::string levelName = Console::ArgString(args, 0, "");
	if (levelName != "")
	{

		Player::Instance->AddWeaponByName(levelName);

		Console::Get().AddLog("Giving weapon: %s", levelName.c_str());
	}
	else
	{
		Console::Get().AddLog("Usage: weapon.give <weapon_name>");
	}
}

CONSOLE_FUNC("player.character", "player.character <id> switches the playable character (weapon grid perks, HUD figure)")
{
	std::string id = Console::ArgString(args, 0, "");
	if (id.empty() || Player::Instance == nullptr)
	{
		Console::Get().AddLog("Usage: player.character <id> (ids are in GameData/tables/characters/)");
		return;
	}

	Player::Instance->ApplyCharacter(id);
	Console::Get().AddLog("Character: %s, akimbo perk %s", Player::Instance->characterId.c_str(), Player::Instance->AkimboPerk ? "on" : "off");
}

CONSOLE_FUNC("player.health", "player.health <percent> sets the player's health (HUD testing)")
{
	if (Player::Instance == nullptr)
		return;
	const float percent = std::clamp(Console::ArgFloat(args, 0, 100.0f), 1.0f, 100.0f);
	Player::Instance->Health = Player::Instance->MaxHealth * percent / 100.0f;
	Console::Get().AddLog("Health: %.0f%%", percent);
}

// ── Launched testing (COMBAT_REDESIGN_PLAN.md) ──────────────────────────────

CONSOLE_FUNC("combat.debug", "combat.debug <0|1> draws a red ring over everyone who is launched")
{
	LaunchState::debugEnabled = Console::ArgFloat(args, 0, 1.0f) > 0.5f;
	Console::Get().AddLog("Launch debug: %s", LaunchState::debugEnabled ? "on" : "off");
}

CONSOLE_FUNC("combat.launch_self", "combat.launch_self throws the player along the look direction (10% up)")
{
	if (Player::Instance == nullptr)
		return;

	// Mostly along the flat look direction, a little up (LaunchTuning::UpShare).
	Player::Instance->Launch(LaunchState::MakeVelocity(Camera::Forward(), LaunchTuning::TestLaunchSpeed));
}

CONSOLE_FUNC("combat.launch_target", "combat.launch_target launches the enemy under the crosshair along the look direction (10% up)")
{
	if (Player::Instance == nullptr)
		return;

	const vec3 end = Camera::position + Camera::Forward() * 60.0f;
	auto hit = Physics::LineTrace(Camera::position, end, BodyType::GroupHitTest, {}, { Player::Instance });

	NpcHumanBase* npc = hit.hasHit ? dynamic_cast<NpcHumanBase*>(hit.entity) : nullptr;
	if (npc == nullptr)
	{
		Console::Get().AddLog("No enemy under the crosshair");
		return;
	}

	// Mostly along the flat look direction (away from the player), a little up (LaunchTuning::UpShare).
	npc->Launch(LaunchState::MakeVelocity(Camera::Forward(), LaunchTuning::TestLaunchSpeed));
	Console::Get().AddLog("Launched: %s", npc->IsLaunched() ? "yes" : "no (dead, in a ragdoll, or a heavy without poise break)");
}