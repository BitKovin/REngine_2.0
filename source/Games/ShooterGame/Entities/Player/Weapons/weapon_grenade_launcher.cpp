#include "WeaponBase.h"
#include "../Player.hpp"
#include "../Combat/LaunchTuning.h"
#include "Projectiles/ThrownProjectileBase.h"
#include "WeaponFireFlash.h"

#include <Animation.h>
#include <Camera.h>
#include <Input.h>
#include <Physics.h>
#include <SoundSystem/FmodEventInstance.h>

// The concussion grenade launcher in the left hand (COMBAT_REDESIGN_PLAN.md section 6): RMB fires one grenade
// (ConcussionGrenade.cpp, which does everything after the shot). Drawn only while it is in use, like the off-hand sawed-off.
//
// Placeholder: the main cannon's viewmodel, mirrored, with its only clip ("fire").
class weapon_grenade_launcher : public WeaponOffhand
{
public:

	SkeletalMesh* viewmodel = nullptr;
	SkeletalMesh* arms = nullptr;

	Delay attackDelay;

	vec3 weaponOffset = vec3(0.008f, -0.020f, -0.122f);   // the main cannon's, mirrored on x

	SoundPlayer* fireSoundPlayer = nullptr;

	weapon_grenade_launcher()
	{
		LateUpdateWhenPaused = true;
		thirdPersonModelPath = "GameData/models/player/weapons/cannon/cannon_tp.glb";
	}

	void Start()
	{
		fireSoundPlayer = SoundPlayer::Create("event:/Weapons/cannon/cannon_fire");
		fireSoundPlayer->Volume = 0.5f;
		fireSoundPlayer->Is2D = true;

		SwitchDelay.AddDelay(0.35);
	}

	// In use while a shot is recovering: the left hand is busy then, and it is what keeps the weapon drawn.
	bool UsesLeftHand() override
	{
		return attackDelay.Wait();
	}

	void LoadAssets()
	{
		Weapon::LoadAssets();

		SoundManager::LoadBankFromPath("GameData/sounds/banks/Desktop/Weapons.bank");
		SoundManager::LoadBankFromPath("GameData/sounds/banks/Desktop/SFX.bank");

		PreloadEntityType("concussionGrenade");

		viewmodel = new SkeletalMesh(owner);
		arms = new SkeletalMesh(owner);

		viewmodel->GravityAlignedRotation = true;
		arms->GravityAlignedRotation = true;

		viewmodel->LoadFromFile("GameData/models/player/weapons/cannon/cannon.glb");
		viewmodel->TexturesLocation = "GameData/models/player/weapons/cannon/cannon.glb/";
		viewmodel->PlayAnimation("fire", false);
		viewmodel->PreloadAssets();
		viewmodel->IsViewmodel = true;
		Drawables.push_back(viewmodel);

		arms->LoadFromFile(ArmsModelPath);
		arms->IsViewmodel = true;
		Drawables.push_back(arms);

		// Mirrored: a negative scale flips the triangle winding, so both meshes draw two-sided (see weapon_sawed_offhand).
		const vec3 mirrored = vec3(-1.0f, 1.0f, 1.0f);
		viewmodel->Scale = mirrored;
		arms->Scale = mirrored;
		viewmodel->TwoSided = true;
		arms->TwoSided = true;
	}

	bool CanChangeSlot() override
	{
		return !attackDelay.Wait();
	}

	void Update()
	{
		if (Input::GetAction("attack2")->Pressed() && CanAttack() && !IsSuppressedByMainWeapon())
		{
			if (!attackDelay.Wait() && Player::Instance->GetAmmo(WeaponAmmoType::CannonBullets) > 0)
				Fire();
		}
	}

	void AsyncUpdate()
	{
		viewmodel->Update();

		// Only the arm that holds it: the other one is dropped out of view (see weapon_sawed_offhand).
		auto pose = viewmodel->GetAnimationPose();
		auto otherArm = pose.GetBoneTransform("clavicle_l");
		otherArm.Rotation += vec3(35, 0, 0);
		pose.SetBoneTransformEuler("clavicle_l", otherArm);
		arms->PasteAnimationPose(pose);
	}

	void LateUpdate()
	{
		viewmodel->Position = Position + (mat3)Camera::GetRotationMatrix() * weaponOffset;
		viewmodel->Rotation = Rotation;

		viewmodel->Rotation.x += (1.0f - LeftHandBlend) * 20.0f;

		arms->Position = viewmodel->Position;
		arms->Rotation = viewmodel->Rotation;

		const bool show = LeftHandBlend > 0.001f && owner != nullptr && !owner->InThirdPerson();
		viewmodel->Visible = show;
		arms->Visible = show;
	}

	void Serialize(json& target)
	{
		SERIALIZE_FIELD(target, attackDelay);
		SERIALIZE_FIELD(target, SwitchDelay);
	}

	void Deserialize(json& source)
	{
		DESERIALIZE_FIELD(source, attackDelay);
		DESERIALIZE_FIELD(source, SwitchDelay);
	}

	WeaponSlotData GetDefaultData() override
	{
		WeaponSlotData data;

		data.className = "weapon_grenade_launcher";
		data.offhand = true;
		data.AmmoType = WeaponAmmoType::CannonBullets;
		data.startAmmo = 4;

		return data;
	}

private:

	void Fire()
	{
		Player* player = Player::Instance;

		attackDelay.AddDelay(LaunchTuning::GrenadeCooldown);
		SwitchDelay.AddDelay(0.2f);

		player->ConsumeAmmo(WeaponAmmoType::CannonBullets, 1);

		fireSoundPlayer->Play();
		NotifyNpcs(20.0f);

		viewmodel->PlayAnimation("fire", false, 0.08f);

		Camera::AddCameraShake(CameraShake(
			0.13f,                             // interpIn
			1.0f,                              // duration
			vec3(0.0f, 0.0f, -0.1f),           // positionAmplitude
			vec3(0.0f, 0.0f, 3.4f),            // positionFrequency
			vec3(-6, 0.15f, 0.0f),             // rotationAmplitude
			vec3(-1.5f, 18.8f, 0.0f),          // rotationFrequency
			0.8f,                              // falloff
			CameraShake::ShakeType::SingleWave // shakeType
		));

		SpawnGrenade();
	}

	void SpawnGrenade()
	{
		Player* player = Player::Instance;

		// Not Camera::rotation: no shake in the aim.
		const vec3 rotation = player->cameraRotation;
		const vec3 forward = MathHelper::GetForwardVector(rotation);
		const vec3 right = MathHelper::GetRightVector(rotation);
		const vec3 up = MathHelper::GetUpVector(rotation);

		// From the left hand, but never inside a wall the player is standing against.
		vec3 start = Camera::position - right * 0.15f - up * 0.12f + forward * 0.4f;
		const auto wall = Physics::SphereTrace(Camera::position, start, 0.12f, BodyType::GroupHitTest, { player->LeadBody }, { player });
		if (wall.hasHit)
			start = wall.shapePosition;

		// At whatever is under the crosshair. Close targets would bend the direction too much: the look direction then.
		vec3 aimPoint = Camera::position + forward * 60.0f;
		const auto aim = Physics::LineTrace(Camera::position, aimPoint, BodyType::GroupHitTest, { player->LeadBody }, { player });
		if (aim.hasHit && glm::length(aim.position - Camera::position) > 2.0f)
			aimPoint = aim.position;

		ThrownProjectileBase* grenade = dynamic_cast<ThrownProjectileBase*>(Spawn("concussionGrenade"));
		if (grenade == nullptr)
			return;

		grenade->Throw(start, glm::normalize(aimPoint - start) * LaunchTuning::GrenadeSpeed, -1.0f, player);
		grenade->LoadAssetsIfNeeded();
		grenade->Start();

		WeaponFireFlash::CreateAt(start);
	}
};

REGISTER_ENTITY(weapon_grenade_launcher, "weapon_grenade_launcher")
