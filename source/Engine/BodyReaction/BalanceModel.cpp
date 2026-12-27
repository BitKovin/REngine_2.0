#include "BalanceModel.h"

#include <algorithm>
#include <cmath>

#include "../MathHelper.hpp"

void BalanceModel::AddHit(BodyRegion region, const glm::vec3& impulse)
{
	// The push of the bullet itself is simulated (ReactiveBody::Strike). Here it only adds to a push that comes with it.
	const float before = Capture();
	disturbance += MathHelper::XZ(impulse) / rig.bodyMass * tuning.hitDisturbanceScale;
	const float most = std::max(before, tuning.hitMostCapture);
	if (!stumbling && Capture() > most)
		disturbance *= most / Capture();

	float cost = tuning.hitStabilityCostSpine;
	switch (region)
	{
	case BodyRegion::LegL:
	case BodyRegion::LegR: cost = tuning.hitStabilityCostLegs; break;
	case BodyRegion::Pelvis: cost = tuning.hitStabilityCostPelvis; break;
	case BodyRegion::Head: cost = tuning.hitStabilityCostHead; break;
	case BodyRegion::ArmL:
	case BodyRegion::ArmR: cost = tuning.hitStabilityCostArms; break;
	case BodyRegion::Spine: break;
	}

	cost *= std::min(1.0f, glm::length(impulse) / tuning.hitStabilityReferenceImpulse);
	const bool legs = region == BodyRegion::LegL || region == BodyRegion::LegR;
	stability = legs ? stability - cost : std::max(stability - cost, std::min(stability, tuning.hitLeastStability));
	shotLoad += glm::length(impulse);
	sinceShot = 0.0f;
	regenDelayLeft = tuning.stabilityRegenDelay;
}

void BalanceModel::AddPush(const glm::vec3& velocity)
{
	disturbance += MathHelper::XZ(velocity);
	pushed = true;
	regenDelayLeft = tuning.stabilityRegenDelay;
}

void BalanceModel::AddWallImpact(const glm::vec3& normal)
{
	const float into = glm::dot(disturbance, normal);
	if (into >= 0.0f)
		return;

	// The part going into the wall comes back off it, weakened.
	disturbance -= (1.0f + tuning.wallBounce) * into * normal;
	disturbance.y = 0.0f;
	stability -= tuning.wallStabilityCost;
}

float BalanceModel::Capture() const
{
	return glm::length(disturbance) * std::sqrt(comHeight / 9.81f);
}

BalanceModel::Result BalanceModel::Update(float dt)
{
	if (regenDelayLeft > 0.0f)
		regenDelayLeft -= dt;
	else if (!stumbling)
		stability = std::min(1.0f, stability + tuning.stabilityRegenRate * dt);

	// Thrown further than it could ever step: down at once, also in the middle of a stumble.
	const float thrown = glm::length(stumbling ? disturbance - walk : disturbance);
	if (thrown * std::sqrt(comHeight / 9.81f) > tuning.maxCapture)
		return Result::Fall;

	sinceShot += dt;
	shotLoad *= std::exp(-dt / tuning.shotLoadTime);
	if (!stumbling && Capture() < 0.02f)
		pushed = false;

	if (stumbling)
		return Result::None;   // the simulated body takes it from here

	if (Capture() > tuning.swayThreshold)
	{
		BeginStumble(disturbance);
		return Result::StartStumble;
	}

	disturbance *= std::exp(-tuning.swayDamping * dt);
	return Result::None;
}

void BalanceModel::BeginStumble(const glm::vec3& velocity)
{
	disturbance = velocity;
	stumbling = true;
	stepsTaken = 0;
}

bool BalanceModel::TakeStep()
{
	// What a few bullets make it step does not tire it.
	if (!pushed && shotLoad < tuning.shotLoadFrom)
		return true;

	stability -= tuning.perStepStabilityCost;
	++stepsTaken;

	return stability > tuning.minStabilityToStand && stepsTaken < tuning.maxSteps;
}

bool BalanceModel::LegsGiveOut() const
{
	return stability <= tuning.minStabilityToStand;
}

float BalanceModel::StandsUpTo() const
{
	return pushed ? 0.0f : 1.0f - glm::smoothstep(tuning.shotLoadFrom, tuning.shotLoadMost, shotLoad);
}

void BalanceModel::EndStumble()
{
	stumbling = false;
	stepsTaken = 0;
}

void BalanceModel::Reset()
{
	disturbance = glm::vec3(0.0f);
	stability = 1.0f;
	regenDelayLeft = 0.0f;
	shotLoad = 0.0f;
	sinceShot = 1000.0f;
	pushed = false;
	EndStumble();
}
