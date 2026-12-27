#pragma once

#include "AttackCombatBase.h"

class Entity;

// Fights with a gun, from the place he got from the coordinator:
//
//   - runs there when it is far, walks and shoots when it is near
//   - shoots in short bursts. Behind a low cover he ducks between them
//   - reloads after 8 shots, that is the chance to attack him
//   - somebody who comes too close is kicked away, or he steps back
//   - when the target hides he goes on shooting at that place for a moment
class CombatRanged : public AttackCombatBase
{
public:
	CombatRanged(NpcBase* owner) : AttackCombatBase(owner) { attackRange = 18.0f; }

	void Enter() override;
	void LateUpdate() override;

	void Fight(float deltaTime) override;
	void StopFight() override;

	bool FacesTarget() override { return facesTarget; }
	bool AimsAtTarget() override { return aimsAtTarget; }
	bool IsDucking() override { return duckDelay.Wait(); }

	void OnAnimationEvent(const AnimationEvent& event) override;
	void OnHurt() override;

	std::string GetFightText() const override;

	nlohmann::json Serialize() override;
	void Deserialize(nlohmann::json& data) override;

protected:
	bool UsesSword() const override { return false; }
	bool IsBusy() override { return duckDelay.Wait() || reloadDelay.Wait(); }
	void OnTargetFound() override;

private:
	// ── The target is too close ──
	bool KeepDistance(); // true while he does something about it
	void Kick();
	void LandKick();

	// ── His place ──
	bool IsInHurry() const { return order.role == CombatRole::Flank || order.role == CombatRole::WalkUp; } // runs, also past the target
	void GoToPlace();
	void GoTo(const vec3& place);
	bool CanDuck();
	void Duck();
	void StopDucking();

	// ── Shooting ──
	void ShootAtTarget(Entity* target, float deltaTime);
	void Suppress();
	bool IsReadyToShoot(const vec3& point);
	bool IsLineBlocked(const vec3& point) const;
	void Shoot(const vec3& point);
	void SpawnBullet(const vec3& point);

	vec3 GetAimPoint(Entity* target) const;
	float GetHitChance(Entity* target);
	vec3 GetMissOffset(const vec3& point) const;

	bool facesTarget = false;
	bool aimsAtTarget = false;
	bool isAtPlace = false;

	Delay aimDelay; // until the gun is up
	Delay duckDelay; // until he comes up again
	Delay reloadDelay;
	Delay hitDelay; // until he can hit the player again
	Delay kickTime; // until the kick is over
	Delay kickDelay; // until he can kick again

	bool kickLands = false;

	int shotsInMagazine = 8;
	int shotsInBurst = 3; // still to shoot
	bool isFirstShot = true; // since he saw the target

	float blockedTime = 0.0f; // how long something has been in front of the gun
};
