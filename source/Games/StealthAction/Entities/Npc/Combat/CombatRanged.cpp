#include "CombatRanged.h"
#include "../NpcBase.h"

#include "../../Player/Player.hpp"
#include "../../Player/Weapons/Projectiles/Bullet.h"

#include <Physics.h>
#include <RandomHelper.h>

void CombatRanged::Fight(float deltaTime)
{
	if (attackPositionUpdateDelay.Wait() == false)
	{
		attackPosition = FindAttackLocation();
		attackPositionUpdateDelay.AddDelay(1.5f + RandomHelper::RandomFloat() * 2);
	}

	WalkToAttackPosition();
	UpdateShooting();
}

void CombatRanged::StopFight()
{
	attackDelay.AddDelay(0.8f); // before the first shot
}

void CombatRanged::UpdateShooting()
{
	Entity* target = owner->GetTarget();

	if (target == nullptr || IsTargetInAttackRange() == false)
	{
		attackDelay.AddDelay(0.8f);
		return;
	}

	if (attackDelay.Wait()) return;

	if (length(owner->controller->GetVelocity()) > 2.2f)
	{
		attackDelay.AddDelay(0.25f + RandomHelper::RandomFloat() * 0.1f);
		return;
	}

	if (CheckAttackLOS(owner->Position, target->Position) == false)
	{
		attackDelay.AddDelay(0.15f + RandomHelper::RandomFloat() * 0.1f);
		return;
	}

	Shoot(target);
	attackDelay.AddDelay(0.5f + RandomHelper::RandomFloat() * 0.1f);
}

// One bullet to where the target will be when it arrives.
void CombatRanged::Shoot(Entity* target)
{
	const float bulletSpeed = 50;
	const float flightTime = distance(owner->Position, target->Position) / bulletSpeed;

	vec3 predictedTargetPosition = target->Position;

	if (Player* player = dynamic_cast<Player*>(target))
	{
		predictedTargetPosition = player->controller.GetSmoothPosition() - (vec3(0, 1.0f, 0) * player->controller.height * 0.5f) + vec3(0, 1.0f, 0) * player->controller.GetCameraHeight() - vec3(0, 0.6f, 0);
		predictedTargetPosition += player->controller.GetVelocity() * flightTime;
	}
	else if (target->LeadBody)
	{
		predictedTargetPosition += FromPhysics(target->LeadBody->GetLinearVelocity()) * flightTime;
	}

	owner->animator->weapon_pendingAttack = true;

	Bullet* bullet = (Bullet*)Entity::Spawn("bullet");
	bullet->LoadAssets();
	bullet->Position = owner->weaponMesh->Position;
	bullet->Rotation = MathHelper::FindLookAtRotation(vec3(), predictedTargetPosition - owner->Position);
	bullet->Speed = bulletSpeed;
	bullet->OwnerTag = owner->GetFractionTag();
	bullet->Damage = 5;
	bullet->owner = owner;
	bullet->Start();
}

bool CombatRanged::CheckAttackLOS(vec3 location, vec3 targetLocation)
{
	if (distance(location, targetLocation) < 1.5f) return true;

	vec3 attackDir = normalize(targetLocation - location) * 1.0f;

	vec3 attackPos = location + vec3(0, 0.6f, 0) + attackDir;

	auto hit = Physics::SphereTrace(attackPos, targetLocation + vec3(0, 0.65, 0), 0.1f, BodyType::GroupHitTest, {}, { owner });

	if (hit.hasHit && hit.entity->Id != owner->currentTarget.id)
	{
		return false;
	}

	return true;
}

// Both without the offset of the fire point.
bool CombatRanged::CheckAttackLocation(vec3 location, vec3 targetLocation)
{
	if (distance(location, targetLocation) > attackDesiredRange)
	{
		return false;
	}

	if (CheckAttackLOS(location, targetLocation))
		return true;

	return true;
}

// Where he goes next in the fight: mostly to the side of the target, at the distance he likes.
vec3 CombatRanged::FindAttackLocation()
{
	// Detection parameters
	const float tooCloseThreshold = 2.0f;

	// Candidate generation parameters
	const int maxIterations = 100;
	const int normalTargetCandidates = 20;
	const int tooCloseTargetCandidates = 30;
	const float preferredMaxMove = 5.0f;
	const float absoluteMaxMove = 8.0f;

	// Ring multipliers
	struct Ring {
		float minMult;
		float maxMult;
	};
	const std::vector<Ring> rings = {
		{0.85f, 1.15f}, // Primary: optimal range
		{0.65f, 0.85f}, // Secondary: closer
		{0.40f, 0.65f}  // Tertiary: evasive close
	};

	// Normal mode angle biases (probabilities cumulative)
	const float normalLeftFlankProb = 0.35f;
	const float normalRightFlankProb = 0.35f;
	const float normalBackProb = 0.20f;
	const float normalFrontProb = 0.10f; // Remaining
	const float normalLeftFlankAngleBase = -90.0f;
	const float normalLeftFlankAngleVar = 80.0f;
	const float normalRightFlankAngleBase = 90.0f;
	const float normalRightFlankAngleVar = 80.0f;
	const float normalBackAngleBase = 180.0f;
	const float normalBackAngleVar = 120.0f;
	const float normalFrontAngleBase = 0.0f;
	const float normalFrontAngleVar = 40.0f;

	// Too close mode angle biases (probabilities cumulative)
	const float tooCloseDirectAwayProb = 0.60f;
	const float tooCloseLeftFlankProb = 0.20f;
	const float tooCloseRightFlankProb = 0.20f; // Remaining
	const float tooCloseDirectAwayAngleBase = 0.0f;
	const float tooCloseDirectAwayAngleVar = 20.0f;
	const float tooCloseLeftFlankAngleBase = 60.0f;
	const float tooCloseLeftFlankAngleVar = 60.0f;
	const float tooCloseRightFlankAngleBase = -60.0f;
	const float tooCloseRightFlankAngleVar = 60.0f;

	// Path checking parameters
	const float segmentDivisor = 2.5f;
	const int maxSegments = 10;

	// Fallback parameters
	const float fallbackDist = 4.0f;
	const float fallbackDistMult = 0.8f;

	// Scoring parameters - common
	const float distSigma = 0.15f;
	const float randomScoreMult = 0.25f;
	const float moveScoreWeight = 1.8f;
	const float circleScoreWeight = 1.1f;

	// Scoring parameters - normal
	const float normalMovePeak = 0.3f;
	const float normalMoveSigma = 0.25f;
	const float normalFlankWeight = 3.2f;
	const float normalDistWeight = 2.1f;

	// Scoring parameters - too close
	const float tooCloseMovePeak = 0.7f;
	const float tooCloseMoveSigma = 0.35f;
	const float tooCloseFlankWeight = 1.8f;
	const float tooCloseDistWeight = 3.2f;

	// Clustering penalty parameters
	const float clusterSigma = 2.0f;
	const float clusterWeight = 2.5f;

	// Scatter parameters to break perfect circle
	const float scatterRadiusMult = 0.15f;

	const vec3& currentPos = owner->Position;
	auto targetEntity = owner->GetTarget();
	if (targetEntity == nullptr) return owner->Position;

	const vec3& targetPos = targetEntity->Position;
	const vec3& targetRot = targetEntity->Rotation;
	vec3 targetForward = MathHelper::GetForwardVector(targetRot);
	targetForward.y = 0.0f;
	targetForward = MathHelper::Normalized(targetForward);
	vec3 targetRight = MathHelper::Normalized(glm::cross(targetForward, vec3(0.0f, 1.0f, 0.0f)));

	float currentDistXZ = glm::length(MathHelper::XZ(currentPos - targetPos));
	bool isTooClose = currentDistXZ < tooCloseThreshold;

	vec3 referenceForward = targetForward;
	vec3 referenceRight = targetRight;

	int targetCandidatesLocal = normalTargetCandidates;
	if (isTooClose) {
		referenceForward = MathHelper::Normalized(MathHelper::XZ(currentPos - targetPos));
		referenceRight = MathHelper::Normalized(glm::cross(referenceForward, vec3(0.0f, 1.0f, 0.0f)));
		targetCandidatesLocal = tooCloseTargetCandidates;
	}

	// Collect positions of other NPCs targeting the same target
	std::vector<vec3> otherNpcPositions;

	for (auto ob : AiPerceptionSystem::GetObserversInRadius(owner->Position, 30))
	{
		otherNpcPositions.push_back(ob->position - vec3(0, 1.3f, 0));

	}

	std::vector<vec3> candidates;

	int iter = 0;
	const float desired = attackDesiredRange;

	bool relaxedMoveConstraint = false;
	for (const auto& ring : rings) {
		while (candidates.size() < static_cast<size_t>(targetCandidatesLocal) && iter < maxIterations) {
			++iter;

			// Biased relative angle generation (target-relative flanking or evade)
			float r = RandomHelper::RandomFloat();
			float relAngleDeg;
			if (isTooClose) {
				// Evade: 60% direct away, 20% left flank away, 20% right flank away
				if (r < tooCloseDirectAwayProb) {
					relAngleDeg = tooCloseDirectAwayAngleBase + (RandomHelper::RandomFloat() - 0.5f) * tooCloseDirectAwayAngleVar;
				}
				else if (r < tooCloseDirectAwayProb + tooCloseLeftFlankProb) {
					relAngleDeg = tooCloseLeftFlankAngleBase + (RandomHelper::RandomFloat() - 0.5f) * tooCloseLeftFlankAngleVar;
				}
				else {
					relAngleDeg = tooCloseRightFlankAngleBase + (RandomHelper::RandomFloat() - 0.5f) * tooCloseRightFlankAngleVar;
				}
			}
			else {
				if (r < normalLeftFlankProb) { // 35% left flank
					relAngleDeg = normalLeftFlankAngleBase + (RandomHelper::RandomFloat() - 0.5f) * normalLeftFlankAngleVar;
				}
				else if (r < normalLeftFlankProb + normalRightFlankProb) { // 35% right flank
					relAngleDeg = normalRightFlankAngleBase + (RandomHelper::RandomFloat() - 0.5f) * normalRightFlankAngleVar;
				}
				else if (r < normalLeftFlankProb + normalRightFlankProb + normalBackProb) { // 20% back
					relAngleDeg = normalBackAngleBase + (RandomHelper::RandomFloat() - 0.5f) * normalBackAngleVar;
				}
				else { // 10% front
					relAngleDeg = normalFrontAngleBase + (RandomHelper::RandomFloat() - 0.5f) * normalFrontAngleVar;
				}
			}

			float relAngleRad = MathHelper::ToRadians(relAngleDeg);
			vec3 dirToPos = MathHelper::Normalized(
				std::cos(relAngleRad) * referenceForward +
				std::sin(relAngleRad) * referenceRight
			);

			float distMult = ring.minMult + RandomHelper::RandomFloat() * (ring.maxMult - ring.minMult);
			float dist = desired * distMult;
			dist = std::min(dist, desired); // Ensure <= desiredRange for CheckAttackLocation
			vec3 newPos = targetPos + dirToPos * dist;

			// Add scatter to break perfect circle
			float scatterRadius = desired * scatterRadiusMult;
			vec3 scatter = RandomHelper::RandomPosition(scatterRadius);
			scatter.y = 0.0f;
			newPos += scatter;
			if (glm::length(MathHelper::XZ(newPos - targetPos)) > desired) continue;

			// Check movement distance constraint (prefer close, relax if needed)
			float moveDist = glm::distance(newPos, currentPos);
			float maxMove = relaxedMoveConstraint ? absoluteMaxMove : preferredMaxMove;
			if (moveDist > maxMove) continue;

			// Direct path check
			auto pathHit = Physics::CylinderTrace(currentPos, newPos, 0.5f, 0.8f, BodyType::World | BodyType::MainBody);
			if (pathHit.hasHit) continue;

			// Intermediate LOS checks on subdivided path
			bool pathLOSClear = true;
			vec3 diff = newPos - currentPos;
			float pathLen = glm::length(diff);
			int segments = 1 + static_cast<int>(pathLen / segmentDivisor);
			segments = std::min(maxSegments, segments);
			for (int s = 1; s < segments; ++s) {
				float t = static_cast<float>(s) / static_cast<float>(segments);
				vec3 midPos = currentPos + diff * t;
				if (!CheckAttackLocation(midPos, targetPos)) {
					pathLOSClear = false;
					break;
				}
			}
			if (!pathLOSClear) continue;

			// Final LOS check
			if (!CheckAttackLocation(newPos, targetPos)) continue;

			candidates.push_back(newPos);
		}

		// If not enough candidates after a ring, relax move constraint for subsequent rings
		if (candidates.size() < static_cast<size_t>(targetCandidatesLocal / 2)) {
			relaxedMoveConstraint = true;
		}
		if (candidates.size() >= static_cast<size_t>(targetCandidatesLocal / 2)) break;
	}

	// Ultimate fallback
	if (candidates.empty()) {
		if (isTooClose) {
			// Perpendicular escape when too close
			vec3 radialDir = MathHelper::Normalized(MathHelper::XZ(currentPos - targetPos));
			vec3 perpRight = MathHelper::Normalized(glm::cross(radialDir, vec3(0.0f, 1.0f, 0.0f)));
			vec3 fallbackDirs[2] = { perpRight, -perpRight };
			float fallbackDistLocal = std::min(fallbackDist, desired * fallbackDistMult);
			for (int i = 0; i < 2; ++i) {
				vec3 fallbackPos = currentPos + fallbackDirs[i] * fallbackDistLocal;
				auto h = Physics::CylinderTrace(currentPos, fallbackPos, 0.5f, 0.8f, BodyType::World | BodyType::MainBody);
				if (!h.hasHit && CheckAttackLocation(fallbackPos, targetPos)) {
					return fallbackPos;
				}
			}
			return currentPos; // Stay if no escape
		}
		else {
			return targetPos;
		}
	}

	// Advanced scoring system
	vec3 bestPos = candidates[0];
	float bestScore = -std::numeric_limits<float>::max();

	vec3 currRelDir = MathHelper::Normalized(MathHelper::XZ(currentPos - targetPos));

	float movePeak = isTooClose ? tooCloseMovePeak : normalMovePeak;
	float moveSigma = isTooClose ? tooCloseMoveSigma : normalMoveSigma;
	float flankWeight = isTooClose ? tooCloseFlankWeight : normalFlankWeight;
	float distWeight = isTooClose ? tooCloseDistWeight : normalDistWeight;

	for (const vec3& cand : candidates) {
		vec3 toTarget = MathHelper::XZ(cand - targetPos);
		float cDist = glm::length(toTarget);
		vec3 attackDir = (cDist > 0.001f) ? toTarget / cDist : vec3(0.0f, 0.0f, 1.0f);

		// Tactical alignment score: flank vs target or away alignment (higher when aligned/opposite)
		float tacticalScore = -glm::dot(attackDir, referenceForward);

		// Distance score: Gaussian peak at desired range
		float distDiff = (cDist - desired) / desired;
		float distScore = std::exp(-distDiff * distDiff / (2.0f * distSigma * distSigma));

		// Movement score: Gaussian favoring appropriate movement distance
		float moveDistScore = glm::distance(cand, currentPos);
		float moveNorm = moveDistScore / desired;
		float moveScore = std::exp(-(moveNorm - movePeak) * (moveNorm - movePeak) / (2.0f * moveSigma * moveSigma));

		// Circling score: prefer tangential movement
		vec3 moveDir = MathHelper::Normalized(MathHelper::XZ(cand - currentPos));
		float circleScore = 1.0f - std::abs(glm::dot(moveDir, currRelDir));

		// Randomness for unpredictability
		float randScore = RandomHelper::RandomFloat() * randomScoreMult;

		// Clustering penalty: penalize proximity to other NPCs' current positions
		float clusterPenalty = 0.0f;
		for (const vec3& otherPos : otherNpcPositions) {
			float d = glm::distance(cand, otherPos);
			if (d < 0.001f) continue;
			clusterPenalty += std::exp(-(d * d) / (2.0f * clusterSigma * clusterSigma));
		}

		// Weighted total score
		float score = tacticalScore * flankWeight +
			distScore * distWeight +
			moveScore * moveScoreWeight +
			circleScore * circleScoreWeight +
			randScore -
			clusterPenalty * clusterWeight;

		if (score > bestScore) {
			bestScore = score;
			bestPos = cand;
		}
	}

	return bestPos;
}
