#include "WeaponBase.h"
#include "../Player.hpp"
#include "../Combat/LaunchState.h"
#include "../Combat/LaunchTuning.h"
#include "../Combat/PlayerKick.h"
#include "../../Enemy/Enemies/NpcHumanBase.h"
#include "WeaponFireFlash.h"

#include <Animation.h>
#include <Camera.h>
#include <Input.h>
#include <Physics.h>
#include <RandomHelper.h>
#include <SoundSystem/FmodEventInstance.h>

#include <algorithm>
#include <cmath>
#include <vector>

// The main sawed-off's mirror image in the left hand (COMBAT_REDESIGN_PLAN.md section 5): RMB fires one barrel, and
// the shot is for the launch. One pushes the other, in every direction:
//  - enemies in the blast cone fly along the aim, unless the push is blocked (a heavy, or a wall, the floor or a
//    ceiling right behind it: the kick's rule), then the PLAYER is thrown the other way;
//  - a shot into a surface with no enemy throws the player off it, but only while airborne.
// It is drawn only while it is in use (Player::UpdateWeapon, via UsesLeftHand).
class weapon_sawed_offhand : public WeaponOffhand
{
public:

	SkeletalMesh* viewmodel = nullptr;
	SkeletalMesh* arms = nullptr;

	Delay attackDelay;

	vec3 weaponOffset = vec3(0, -0.011f, 0.018f);   // the main sawed-off's, mirrored on x by the scale

	SoundPlayer* fireSoundPlayer = nullptr;

	weapon_sawed_offhand()
	{
		LateUpdateWhenPaused = true;
		thirdPersonModelPath = "GameData/models/player/weapons/shotgun/shotgun_tp.glb";
	}

	void Start()
	{
		fireSoundPlayer = SoundPlayer::Create("GameData/sounds/weapons/shotgun/shotgun_fire2.wav");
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

		viewmodel = new SkeletalMesh(owner);
		arms = new SkeletalMesh(owner);

		viewmodel->GravityAlignedRotation = true;
		arms->GravityAlignedRotation = true;

		viewmodel->LoadFromFile("GameData/models/player/weapons/shotgun/sawed.glb");
		viewmodel->TexturesLocation = "GameData/models/player/weapons/shotgun/sawed.glb/";
		viewmodel->PlayAnimation("draw", false);
		viewmodel->PreloadAssets();
		viewmodel->IsViewmodel = true;
		Drawables.push_back(viewmodel);

		arms->LoadFromFile(ArmsModelPath);
		arms->IsViewmodel = true;
		Drawables.push_back(arms);

		// The mirror: a negative scale flips the triangle winding, so both meshes draw two-sided (the akimbo left gun of
		// WeaponFirearm does the same). The perspective squash is the main sawed-off's.
		const vec3 mirrored = vec3(-1.0f, 1.0f, 0.82f);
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
			if (!attackDelay.Wait() && Player::Instance->GetAmmo(WeaponAmmoType::ShotgunShells) > 0)
				Fire();
		}
	}

	void AsyncUpdate()
	{
		viewmodel->Update();

		// The mirrored arms show the sawed-off's (right) arm on the left side. The other arm (its clavicle_l, drawn on the
		// right) is dropped out of view, the way the akimbo left gun of WeaponFirearm does it, or it would overlap the
		// main weapon's arms.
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

		data.className = "weapon_sawed_offhand";
		data.offhand = true;
		data.AmmoType = WeaponAmmoType::ShotgunShells;
		data.startAmmo = 4;

		return data;
	}

private:

	void Fire()
	{
		Player* player = Player::Instance;

		attackDelay.AddDelay(LaunchTuning::SawedCooldown);
		SwitchDelay.AddDelay(0.2f);

		player->ConsumeAmmo(WeaponAmmoType::ShotgunShells, 1);

		// Sound, noise, flash, recoil: the main sawed-off's.
		fireSoundPlayer->Play();
		NotifyNpcs(20.0f);

		viewmodel->PlayAnimation("attack", false, 0.15f);

		Camera::AddCameraShake(CameraShake(
			0.13f,                             // interpIn
			1.2f,                              // duration
			vec3(0.0f, 0.0f, -0.2f),           // positionAmplitude
			vec3(0.0f, 0.0f, 6.4f),            // positionFrequency
			vec3(-8, 0.15f, 0.0f),             // rotationAmplitude
			vec3(-5.0f, 28.8f, 0.0f),          // rotationFrequency
			1.2f,                              // falloff
			CameraShake::ShakeType::SingleWave // shakeType
		));

		const vec3 aim = MathHelper::GetForwardVector(player->cameraRotation);   // not Camera::rotation: no shake in the aim

		MuzzleFlash();
		Push(aim);
	}

	// The muzzle flash. There are no pellets: a bullet hit would stagger the enemy (the poise debuff) and cut it (gore),
	// and the shot is only for the launch.
	void MuzzleFlash()
	{
		mat4 boneMat = viewmodel->GetBoneMatrixWorld("weapon_fire_point");
		vec3 startLoc = MathHelper::DecomposeMatrix(boneMat).Position;
		startLoc = mix(startLoc, Camera::position, 0.6f) - MathHelper::GetForwardVector(Camera::finalizedRotation) * 0.1f;

		WeaponFireFlash::CreateAt(startLoc);
	}

	// One pushes the other.
	void Push(const vec3& aim)
	{
		Player* player = Player::Instance;

		const std::vector<NpcHumanBase*> targets = FindTargets(aim);

		bool playerPushedOff = false;

		for (NpcHumanBase* npc : targets)
		{
			// Plain damage: no hit reaction, no debuff and no gore (OnPointDamage and bullets would stagger and cut it).
			static_cast<Entity*>(npc)->OnDamage(LaunchTuning::SawedDamage, player, this);

			if (PlayerKick::IsPushBlocked(npc, aim, player))
			{
				// The enemy stays (the shot still hurts it); the player is thrown the other way, once however many are blocked.
				playerPushedOff = true;
				continue;
			}

			// A standing enemy is not driven into the floor: a shot angled down sends it level. A flying one can be spiked.
			vec3 direction = aim;
			if (!npc->IsLaunched() && direction.y < 0.0f)
			{
				const vec3 flat = vec3(aim.x, 0.0f, aim.z);
				direction = length(flat) > 0.001f ? normalize(flat) : vec3(0.0f);
			}

			// A real launch with lowered gravity (no scripted path): it flies the arc and lands where it ends.
			vec3 velocity = direction * LaunchTuning::SawedEnemySpeed;
			// One that is already flying is bumped higher (the set-up for a grenade's direct hit).
			velocity.y = std::max(velocity.y, npc->IsLaunched() ? LaunchTuning::SawedAirborneUpSpeed : LaunchTuning::SawedEnemyMinUpSpeed);
			npc->LaunchBallistic(velocity, LaunchTuning::SawedEnemyGravityScale);
			npc->ArmBowling();   // the next enemy in its way is knocked away with it
		}

		if (!playerPushedOff && targets.empty() && !player->OnGround())
		{
			// A surface with no enemy: push off it (airborne only).
			const Physics::HitResult hit = Physics::SphereTrace(Camera::position, Camera::position + aim * LaunchTuning::SawedSurfaceRange, 0.2f,
				BodyType::World | BodyType::WorldSkybox, {}, { static_cast<Entity*>(player) });
			playerPushedOff = hit.hasHit;
		}

		if (playerPushedOff)
		{
			vec3 self = -aim * LaunchTuning::SawedSelfSpeed;
			self.y = std::max(self.y, LaunchTuning::SawedSelfMinUpSpeed);
			player->Launch(self, true);
		}
	}

	// The enemies in the blast: inside the cone, within range, no wall between. Nearest the crosshair first.
	std::vector<NpcHumanBase*> FindTargets(const vec3& aim) const
	{
		const vec3 eye = Camera::position;
		const float cosCone = std::cos(radians(LaunchTuning::SawedConeDegrees));
		const float npcHalfHeight = 1.0f;

		const std::vector<Physics::HitResult> hits = Physics::MultiSphereOverlap(eye, LaunchTuning::SawedRange + npcHalfHeight,
			BodyType::CharacterCapsule | BodyType::HitBox, {}, { static_cast<Entity*>(Player::Instance) });

		std::vector<std::pair<float, NpcHumanBase*>> found;

		for (const Physics::HitResult& hit : hits)
		{
			NpcHumanBase* npc = dynamic_cast<NpcHumanBase*>(hit.entity);
			if (npc == nullptr || npc->Destroyed) continue;

			bool seen = false;
			for (const auto& f : found)
				seen = seen || f.second == npc;
			if (seen) continue;

			// The body point nearest the crosshair ray (knees to head), like the kick.
			const vec3 flatAim = vec3(aim.x, 0.0f, aim.z);
			float rayHeight = npc->Position.y;
			if (length(flatAim) > 0.05f)
				rayHeight = eye.y + aim.y * (length(MathHelper::XZ(npc->Position - eye)) / length(flatAim));
			const vec3 point(npc->Position.x, std::clamp(rayHeight, npc->Position.y - 0.8f, npc->Position.y + 0.8f), npc->Position.z);

			const vec3 toPoint = point - eye;
			const float distance = length(toPoint);
			if (distance > LaunchTuning::SawedRange || distance < 0.01f) continue;

			const float cosAngle = dot(toPoint / distance, aim);
			if (cosAngle < cosCone) continue;

			if (Physics::LineTrace(eye, point, BodyType::World, {}, { static_cast<Entity*>(Player::Instance), static_cast<Entity*>(npc) }).hasHit)
				continue;

			found.push_back({ 1.0f - cosAngle, npc });
		}

		std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

		std::vector<NpcHumanBase*> result;
		for (const auto& f : found)
		{
			if (static_cast<int>(result.size()) >= LaunchTuning::SawedMaxTargets) break;
			result.push_back(f.second);
		}
		return result;
	}
};

REGISTER_ENTITY(weapon_sawed_offhand, "weapon_sawed_offhand")
