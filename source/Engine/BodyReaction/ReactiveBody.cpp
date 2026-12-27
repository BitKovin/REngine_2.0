#include "ReactiveBody.h"

#include <algorithm>
#include <cmath>

#include "../Character/CharacterController.h"
#include "../DebugDraw.hpp"
#include "../EngineMain.h"
#include "../Entity.h"
#include "../MathHelper.hpp"
#include "../Physics.h"

namespace
{
	const glm::quat Identity = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

	glm::vec3 PositionOf(const std::unordered_map<hashed_string, glm::mat4>& model, const hashed_string& bone)
	{
		auto it = model.find(bone);
		return it != model.end() ? glm::vec3(it->second[3]) : glm::vec3(0.0f);
	}

	glm::vec3 FlatDirection(const glm::vec3& value, const glm::vec3& fallback)
	{
		const glm::vec3 flat = MathHelper::XZ(value);
		return glm::length(flat) > 0.001f ? glm::normalize(flat) : fallback;
	}
}

ReactiveBody::ReactiveBody(Entity* owner, SkeletalMesh* mesh, CharacterController* controller,
	const BodyReactionRig& rig, const BodyReactionTuning& tuning)
	: owner(owner), mesh(mesh), controller(controller), rig(rig), tuning(tuning), balance(this->rig, this->tuning), active(mesh, this->rig, this->tuning),
	shot(mesh, this->rig, this->tuning), brace(mesh, this->rig, this->tuning), topple(mesh, this->rig, this->tuning), getUp(mesh, this->rig, this->tuning)
{
}

ReactiveBody::~ReactiveBody()
{
}

void ReactiveBody::LoadAssets()
{
	// The powered bodies: one part per hitbox of the mesh.
	parts.clear();
	for (const HitboxData& data : mesh->metaData.hitboxes)
	{
		ReactionPart part;
		part.bone = data.boneName;
		part.leg = part.bone == rig.thighL || part.bone == rig.calfL || part.bone == rig.footL
			|| part.bone == rig.thighR || part.bone == rig.calfR || part.bone == rig.footR;

		const hashed_string& bone = part.bone;
		if (bone == rig.spineLower || bone == rig.spineUpper) part.softness = 14.0f;
		else if (bone == rig.upperArmL || bone == rig.upperArmR || bone == rig.lowerArmL || bone == rig.lowerArmR) part.softness = 7.0f;
		if (bone == rig.spineUpper) part.torque = tuning.torqueSpineUpper;
		else if (bone == rig.neck) part.torque = tuning.torqueNeck;
		else if (bone == rig.head) part.torque = tuning.torqueHead;
		else if (bone == rig.upperArmL || bone == rig.upperArmR) part.torque = tuning.torqueUpperArm;
		else if (bone == rig.lowerArmL || bone == rig.lowerArmR) part.torque = tuning.torqueLowerArm;
		else if (bone == rig.handL || bone == rig.handR) part.torque = tuning.torqueHand;
		else if (bone == rig.thighL || bone == rig.thighR) part.torque = tuning.torqueThigh;
		else if (bone == rig.calfL || bone == rig.calfR) part.torque = tuning.torqueCalf;
		else if (bone == rig.footL || bone == rig.footR) part.torque = tuning.torqueFoot;
		else part.torque = tuning.torqueSpineLower;

		parts.push_back(part);
	}

	for (size_t i = 0; i < parts.size(); ++i)
		parts[i].parent = PartIndex(mesh->metaData.hitboxes[i].parentBone);

	// Heights and leg lengths of the rest pose: an empty pose pasted is the rest pose.
	const AnimationPose current = mesh->GetAnimationPose();
	mesh->PasteAnimationPose(AnimationPose());
	const AnimationPose rest = mesh->GetAnimationPose();
	mesh->PasteAnimationPose(current);

	std::unordered_map<hashed_string, glm::mat4> model;
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), rest, model);

	balance.SetComHeight(PositionOf(model, rig.pelvis).y);
	tripHeight = tuning.tripMaxHeight >= 0.0f ? tuning.tripMaxHeight : PositionOf(model, rig.calfL).y;
	overHeight = tuning.overMaxHeight >= 0.0f ? tuning.overMaxHeight : PositionOf(model, rig.spineUpper).y;
	active.LoadAssets(model);
	shot.LoadAssets(model);
	brace.LoadAssets(model);
}

void ReactiveBody::Hit(const ReactionHit& hit)
{
	std::lock_guard<std::mutex> lock(queueMutex);
	queuedHits.push_back(hit);
}

void ReactiveBody::Push(const glm::vec3& velocity)
{
	std::lock_guard<std::mutex> lock(queueMutex);
	queuedPushes.push_back(velocity);
}

void ReactiveBody::ForceFall(const glm::vec3& direction, float speed)
{
	std::lock_guard<std::mutex> lock(queueMutex);
	queuedFall = true;
	queuedFallDirection = direction;
	queuedFallSpeed = speed;
}

bool ReactiveBody::Update(const AnimationPose& animatedPose, float dt, AnimationPose& outPose)
{
	// Fast-forwarded ticks are far too coarse for powered bodies.
	if (EngineMain::MainInstance->SimulatingGameTicks)
	{
		if (state != BodyReactionState::Fallen)
		{
			Reset();
			return false;
		}

		// The owner is a ragdoll: it stays fallen, and nothing is kept for later.
		std::lock_guard<std::mutex> lock(queueMutex);
		queuedHits.clear();
		queuedPushes.clear();
		queuedFall = false;
		topple.End();
		getUp.End(parts);
		return false;
	}

	bool forced = false;
	glm::vec3 forcedDirection = glm::vec3(0.0f);
	float forcedSpeed = 0.0f;
	{
		std::lock_guard<std::mutex> lock(queueMutex);
		hits.clear();
		pushes.clear();
		hits.swap(queuedHits);
		pushes.swap(queuedPushes);
		forced = queuedFall;
		queuedFall = false;
		forcedDirection = queuedFallDirection;
		forcedSpeed = queuedFallSpeed;
	}

	if (state == BodyReactionState::Fallen || state == BodyReactionState::FallPending)
	{
		if (state == BodyReactionState::Fallen)
		{
			topple.Update(dt);
			brace.Update(dt, parts);
			if (getUp.Active())
				TakeWhileGettingUp(forced ? &forcedDirection : nullptr, forcedSpeed);
		}
		return false;
	}

	wallEventCooldown = std::max(0.0f, wallEventCooldown - dt);

	active.crouched = crouched;
	shot.moving = glm::length(walk) > 0.3f;
	for (const ReactionHit& hit : hits)
		balance.AddHit(RegionOf(rig, hit.bone), hit.impulse);   // all of a blast first: what they do together decides
	for (const ReactionHit& hit : hits)
		TakeHit(hit, animatedPose);
	for (const glm::vec3& push : pushes)
	{
		balance.AddPush(push);
		if (active.Active())
			active.Throw(parts, MathHelper::XZ(push));
	}

	if (forced)
	{
		RequestFall(FallKind::Forced, forcedDirection, forcedSpeed);
		return false;
	}

	// One shot in the legs after the other, and they do not carry it any more.
	if (!hits.empty() && balance.LegsGiveOut())
	{
		whyItFell = "shot in the legs too often";
		FallRequest request;
		request.alreadyFalling = active.Active();
		RequestFall(FallKind::BalanceLost, Backward(), 0.5f, request);
		return false;
	}

	balance.walk = active.Active() ? active.Pace() : walk;   // a body that runs does not turn round at once
	switch (balance.Update(dt))
	{
	case BalanceModel::Result::Fall:
		whyItFell = "thrown too hard";
		RequestFall(FallKind::BalanceLost, balance.disturbance, glm::length(balance.disturbance));
		return false;
	case BalanceModel::Result::StartStumble:
		BeginStumble();
		break;
	case BalanceModel::Result::None:
		break;
	}

	// Crouched, there is no catching itself with a step.
	const bool balancing = IsBalancing();
	if (crouched && tuning.crouchedFallsWhenBalancing && balancing && !wasBalancing)
	{
		RequestFall(FallKind::BalanceLost, balance.disturbance, glm::length(balance.disturbance));
		return false;
	}
	wasBalancing = balancing;

	if (BodyReaction::DebugDraw && glm::length(balance.disturbance) > 0.01f)
	{
		::DebugDraw::Line(mesh->Position, mesh->Position + glm::normalize(balance.disturbance) * balance.Capture(), 0.05f, 0.02f,
			DebugColor::Yellow);
	}

	if (!active.Active() && !shot.Active())
	{
		aim = Identity;
		state = BodyReactionState::Upright;
		return false;
	}

	// The pain is part of the posture: a body that staggers holds on to it.
	outPose = animatedPose;
	shot.Pose(dt, outPose);
	aim = shot.AimOff();

	if (active.Active())
	{
		if (!UpdateSimulated(dt, outPose))
			return false;
		// Whatever the body does, the gun is kept on what it aims at, unless that arm itself is hit.
		float arm = 1.0f;
		for (const ReactionPart& part : parts)
		{
			if (RegionOf(rig, part.bone) == RegionOf(rig, rig.weaponHand))
				arm = std::min(arm, part.Strength(tuning));
		}
		const float steadiness = tuning.aimSteadiness * arm;
		shot.SteadyGun(animatedPose, outPose, steadiness);
		if (shot.aiming)
			aim = glm::slerp(aim, Identity, steadiness);
	}

	state = balance.stumbling ? BodyReactionState::Stumbling : active.Active() || shot.Active() ? BodyReactionState::Reacting : BodyReactionState::Upright;
	return true;
}

bool ReactiveBody::IsBalancing() const
{
	return balance.stumbling || balance.Capture() >= tuning.balancingCapture;
}

std::vector<BodyReactionEvent> ReactiveBody::TakeEvents()
{
	std::vector<BodyReactionEvent> taken;
	taken.swap(events);
	return taken;
}

int ReactiveBody::PartIndex(const hashed_string& bone) const
{
	for (size_t i = 0; i < parts.size(); ++i)
	{
		if (parts[i].bone == bone)
			return static_cast<int>(i);
	}
	return -1;
}

// In the trunk, an arm or the head a bullet hurts and jolts, and the legs walk on as they did. In a leg, or many of them at once, the
// whole body is simulated, on its feet, and is hit where it is hit.
void ReactiveBody::TakeHit(const ReactionHit& hit, const AnimationPose& pose)
{
	const int hitPart = PartIndex(hashed_string(hit.bone));
	// Down on one knee it is only jolted: the folded legs would push the body about.
	const BodyRegion region = RegionOf(rig, hit.bone);
	const bool legs = region == BodyRegion::LegL || region == BodyRegion::LegR || region == BodyRegion::Pelvis;
	const bool shaken = legs || balance.shotLoad > tuning.shotLoadFrom || balance.stumbling;
	if (hitPart >= 0 && shaken && !active.Active() && !crouched && active.CanStand(pose) && active.Begin(parts, glm::vec3(0.0f)))
		walkShare = 1.0f;

	const bool simulated = hitPart >= 0 && active.Active() && parts[hitPart].powered;
	shot.Take(hit, simulated);
	if (simulated)
		Strike(hit, hitPart);
}

void ReactiveBody::Strike(const ReactionHit& hit, int hitPart)
{
	// A light part can only be thrown so fast. The rest of the push goes through the joint into what it hangs on, so that a bullet
	// moves the body as much through a hand as through the chest.
	const float whole = glm::length(hit.impulse);
	const float stoodUpTo = getUp.Active() ? 0.0f : tuning.shotAbsorbed * balance.StandsUpTo();   // of what gets to the trunk
	float left = whole;
	glm::vec3 point = hit.point;
	for (int i = hitPart; i >= 0 && left > 0.01f; i = parts[i].parent)
	{
		const Body* body = mesh->FindHitboxByName(parts[i].bone.str());
		const bool last = parts[i].parent < 0 || !parts[parts[i].parent].powered;
		const float already = std::max(0.0f, glm::dot(FromPhysics(body->GetLinearVelocity()), hit.impulse / whole));
		const float taken = last ? left : std::min(left, Physics::BodyMass(body) * std::max(0.0f, tuning.hitPartSpeed - already));
		const BodyRegion part = RegionOf(rig, parts[i].bone);
		const bool trunk = part == BodyRegion::Spine || part == BodyRegion::Pelvis;
		Physics::AddImpulseAtLocation(body, hit.impulse * (BodyReaction::Strength * taken / whole * (trunk ? 1.0f - stoodUpTo : 1.0f)), point);
		left -= taken;
		point = FromPhysics(body->GetPosition());
	}

	// A leg gives way under the hit, and is limped on after that.
	const BodyRegion region = RegionOf(rig, parts[hitPart].bone);
	const float hurt = tuning.legHurtPerHit * glm::clamp(whole / tuning.painReferenceImpulse, tuning.painLeast, 1.0f);
	if (!getUp.Active() && (region == BodyRegion::LegL || region == BodyRegion::LegR))
	{
		const int leg = region == BodyRegion::LegL ? 0 : 1;
		const bool thigh = parts[hitPart].bone == rig.thighL || parts[hitPart].bone == rig.thighR;
		const bool foot = parts[hitPart].bone == rig.footL || parts[hitPart].bone == rig.footR;
		active.HurtLeg(leg, hurt * (thigh ? tuning.legHurtThigh : 1.0f), thigh ? tuning.legLimpThigh : foot ? tuning.legLimpFoot : tuning.legLimpCalf);
		active.KickFoot(leg, hit.impulse * BodyReaction::Strength);
	}
	else if (!getUp.Active() && region == BodyRegion::Pelvis)
	{
		const glm::vec3 across = hit.point - FromPhysics(mesh->FindHitboxByName(rig.pelvis.str())->GetPosition());
		active.HurtLeg(glm::dot(across, MathHelper::GetRightVector(mesh->Rotation)) < 0.0f ? 0 : 1, hurt * tuning.legHurtHip, tuning.legLimpThigh);
	}
	const bool behind = region == BodyRegion::Spine && glm::dot(MathHelper::XZ(hit.impulse), Backward()) < -0.3f * whole;
	for (int i = hitPart, depth = 0; i >= 0 && depth <= tuning.poweredAncestorDepth; i = parts[i].parent, ++depth)
	{
		parts[i].lowStrength = std::min(parts[i].Strength(tuning), behind ? tuning.hitStrengthArch : depth == 0 ? tuning.hitStrengthMin : tuning.hitStrengthNear);
		parts[i].sinceHit = 0.0f;
	}
}

// Half up it can give way, but it cannot catch itself with a step: too much, and it is down again.
void ReactiveBody::TakeWhileGettingUp(const glm::vec3* fall, float fallSpeed)
{
	for (const ReactionHit& hit : hits)
	{
		const BodyRegion region = RegionOf(rig, hit.bone);
		const bool legs = region == BodyRegion::LegL || region == BodyRegion::LegR || region == BodyRegion::Pelvis;
		getUp.Shake(glm::length(hit.impulse) * (legs ? tuning.getUpShockLegs : 1.0f));

		const int part = PartIndex(hashed_string(hit.bone));
		if (part >= 0 && parts[part].powered && glm::length(hit.impulse) > 0.01f)
			Strike(hit, part);
	}
	for (const glm::vec3& push : pushes)
	{
		getUp.Shake(glm::length(MathHelper::XZ(push)) * rig.bodyMass * tuning.getUpPushCounts);
		for (const ReactionPart& part : parts)
		{
			if (!part.powered) continue;
			Body* body = mesh->FindHitboxByName(part.bone.str());
			Physics::SetLinearVelocity(body, FromPhysics(body->GetLinearVelocity()) + MathHelper::XZ(push));
		}
	}

	if (fall == nullptr && !getUp.GivesOut())
		return;

	whyItFell = fall != nullptr ? "thrown down while it got up" : "shot down while it got up";
	const glm::vec3 going = fall != nullptr ? *fall * fallSpeed : MathHelper::XZ(getUp.Velocity());
	lastFall = FallRequest();
	lastFall.kind = fall != nullptr ? FallKind::Forced : FallKind::BalanceLost;
	lastFall.direction = FlatDirection(going, Backward());
	lastFall.speed = glm::length(going);
	lastFall.alreadyFalling = fall == nullptr;
	state = BodyReactionState::FallPending;

	BodyReactionEvent event;
	event.type = BodyReactionEventType::FallRequested;
	event.fall = lastFall;
	events.push_back(event);
}

void ReactiveBody::GetUpWith(AnimationPose& pose, float timeLeft, float dt)
{
	// Fast-forwarded ticks are too coarse for simulated bodies, and a body that has asked for a fall is on its way down.
	if (state == BodyReactionState::Fallen && !EngineMain::MainInstance->SimulatingGameTicks)
		getUp.Update(dt, timeLeft, parts, pose);
}

void ReactiveBody::BeginStumble()
{
	// A body that is simulated already was thrown when the push came.
	if (!active.Active() && !active.Begin(parts, balance.disturbance))
	{
		RequestFall(FallKind::BalanceLost, balance.disturbance, glm::length(balance.disturbance));   // a leg is missing
		return;
	}
	arrival = balance.disturbance;

	BodyReactionEvent event;
	event.type = BodyReactionEventType::StumbleStarted;
	events.push_back(event);
}

bool ReactiveBody::UpdateSimulated(float dt, AnimationPose& pose)
{
	if (balance.stumbling && !RunProbes(dt))
		return false;

	const float share = (balance.stumbling ? tuning.keepMoveFraction : tuning.hitMoveFraction) * glm::mix(1.0f, tuning.legHurtWalk, active.Limps());
	walkShare += (share - walkShare) * (1.0f - std::exp(-tuning.walkShareRate * dt));

	active.pushed = balance.pushed;
	active.holdsOut = !balance.LegsGiveOut() && balance.StandsUpTo() > 0.3f;
	const ActiveBalance::Result result = active.Update(dt, parts, pose, walk * walkShare, glm::clamp(balance.stability, 0.0f, 1.0f), shot);
	aim = active.WeaponDisturbance();

	// Shot off its feet: from here on it is a stumble like any other.
	const bool lately = balance.pushed || balance.sinceShot < tuning.shotStaggerMost;
	if (!balance.stumbling && lately && active.Staggers() && result == ActiveBalance::Result::Balancing)
	{
		if (crouched && tuning.crouchedFallsWhenBalancing)
		{
			whyItFell = "shot off balance while it crouches";
			FallRequest request;
			request.alreadyFalling = true;
			RequestFall(FallKind::BalanceLost, active.Velocity(), glm::length(active.Velocity()), request);
			return false;
		}
		balance.BeginStumble(active.Velocity());
		BeginStumble();
	}

	bool legsHold = true;
	const int steps = active.TakeSteps();
	if (balance.stumbling)
	{
		balance.disturbance = active.Velocity();
		for (int i = 0; i < steps; ++i)
			legsHold = balance.TakeStep() && legsHold;
	}

	// It has caught itself, and only limps on.
	if (balance.stumbling && (active.Steady() || !balance.pushed && active.Caught() || !lately) && result == ActiveBalance::Result::Balancing)
		EndStumble();

	if (result == ActiveBalance::Result::Falling || !legsHold)
	{
		whyItFell = legsHold ? active.GaveUp() : "the legs give way";
		FallRequest request;
		request.alreadyFalling = true;
		RequestFall(FallKind::BalanceLost, balance.disturbance, glm::length(balance.disturbance), request);
		return false;
	}

	if (result == ActiveBalance::Result::Recovered)
		FinishSimulated();
	return true;
}

void ReactiveBody::FinishSimulated()
{
	active.End(parts);
	for (ReactionPart& part : parts)
	{
		if (!part.powered)
			continue;
		part.powered = false;
		mesh->SetHitboxMode(part.bone, HitboxMode::Kinematic);
	}
	aim = Identity;
	balance.disturbance = glm::vec3(0.0f);
	EndStumble();
}

void ReactiveBody::EndStumble()
{
	if (!balance.stumbling)
		return;
	balance.disturbance = glm::vec3(0.0f);
	balance.EndStumble();

	BodyReactionEvent event;
	event.type = BodyReactionEventType::StumbleEnded;
	events.push_back(event);
}

ReactiveBody::Obstacle ReactiveBody::FindObstacle(const glm::vec3& direction, float reach, FallRequest& request, Physics::HitResult& hit) const
{
	const Body* pelvis = mesh->FindHitboxByName(rig.pelvis.str());
	if (controller == nullptr || pelvis == nullptr)
		return Obstacle::None;

	const glm::vec3 hips = FromPhysics(pelvis->GetPosition());
	// Under its feet: the capsule may have climbed what the body is about to fall over.
	const float feetY = active.Active() ? active.GroundHeight() : owner->Position.y - controller->height * 0.5f;

	for (float height : tuning.probeHeights)
	{
		const glm::vec3 start = glm::vec3(hips.x, feetY + height, hips.z);
		const auto ahead = Physics::SphereTrace(start, start + direction * reach, tuning.probeRadius, BodyType::World);

		if (BodyReaction::DebugDraw)
			::DebugDraw::Line(start, start + direction * reach, 0.05f, 0.01f, ahead.hasHit ? DebugColor::Red : DebugColor::Green);
		if (!ahead.hasHit)
			continue;

		// How high the obstacle is, measured just behind the face that was hit.
		glm::vec3 above = ahead.position + direction * 0.05f;
		above.y = feetY + overHeight + 0.1f;
		const auto top = Physics::LineTrace(above, glm::vec3(above.x, feetY, above.z), BodyType::World);
		const float topHeight = top.hasHit ? top.position.y - feetY : 0.0f;
		if (top.hasHit && topHeight <= tuning.stepHeight)
			continue;   // the capsule climbs it

		hit = ahead;
		if (!top.hasHit || topHeight > overHeight)
			return Obstacle::Wall;

		if (BodyReaction::DebugDraw)
			::DebugDraw::Point(top.position, 0.05f, 0.05f, DebugColor::Cyan);

		// It goes over the edge as the edge lies, not as it was pushed.
		request.direction = FlatDirection(-ahead.normal, direction);
		if (glm::dot(request.direction, direction) < 0.5f)
			request.direction = direction;
		request.obstaclePoint = ahead.position;
		request.obstacleTopY = feetY + topHeight;

		// How far the top reaches, and what is behind it.
		const float onTop = request.obstacleTopY;
		const auto groundAt = [&](float across)
		{
			const glm::vec3 from = glm::vec3(ahead.position.x, onTop + 0.25f, ahead.position.z) + request.direction * across;
			return Physics::LineTrace(from, glm::vec3(from.x, feetY - 3.0f, from.z), BodyType::World);
		};
		request.obstacleDepth = 0.05f;
		while (request.obstacleDepth < tuning.toppleMaxDepth + 0.1f)
		{
			const auto ground = groundAt(request.obstacleDepth + 0.1f);
			if (!ground.hasHit || ground.position.y < onTop - 0.2f)
				break;
			request.obstacleDepth += 0.1f;
		}
		const auto floor = groundAt(request.obstacleDepth + tuning.dropProbeDistance);
		request.hasDrop = !floor.hasHit || floor.position.y < feetY - tuning.dropMinDepth;

		return topHeight <= tripHeight ? Obstacle::Trip : Obstacle::Over;
	}
	return Obstacle::None;
}

bool ReactiveBody::RunProbes(float dt)
{
	arrival *= std::exp(-tuning.arrivalFade * dt);
	if (glm::length(balance.disturbance) > glm::length(arrival))
		arrival = balance.disturbance;

	const float speed = glm::length(arrival);
	if (speed < 0.01f)
		return true;

	const glm::vec3 direction = arrival / speed;
	const Body* pelvis = mesh->FindHitboxByName(rig.pelvis.str());
	if (pelvis == nullptr)
		return true;

	// The front of the body, ahead of the hips: a chest that leans, a knee, a foot.
	const glm::vec3 hips = FromPhysics(pelvis->GetPosition());
	const auto front = [&](std::initializer_list<const hashed_string*> bones, float belowY)
	{
		float furthest = 0.0f;
		for (const hashed_string* bone : bones)
		{
			const Body* body = mesh->IsHitboxActive(*bone) ? mesh->FindHitboxByName(bone->str()) : nullptr;
			const glm::vec3 position = body != nullptr ? FromPhysics(body->GetCenterOfMassPosition()) : hips;
			if (position.y < belowY)
				furthest = std::max(furthest, glm::dot(position - hips, direction));
		}
		return furthest;
	};

	FallRequest request;
	Physics::HitResult hit;
	const Obstacle obstacle = FindObstacle(direction, 0.8f, request, hit);
	if (obstacle == Obstacle::None)
		return true;

	const float distance = glm::dot(hit.position - hips, direction);
	if (obstacle != Obstacle::Wall)
	{
		// Its own steps bring it there; it goes over what it runs into.
		const bool trip = obstacle == Obstacle::Trip;
		const float chest = front({ &rig.spineLower, &rig.spineUpper }, 1e9f);   // also when it leans out over the top
		const float legs = front({ &rig.thighL, &rig.thighR, &rig.calfL, &rig.calfR, &rig.footL, &rig.footR }, request.obstacleTopY + 0.1f);
		const float ahead = std::min(0.4f, std::max(chest, legs));
		if (distance - ahead > tuning.contactDistance)
			return true;

		if (speed >= (trip ? tuning.tripMinSpeed : tuning.overMinSpeed))
		{
			request.alreadyFalling = true;
			RequestFall(trip ? FallKind::Trip : FallKind::Over, request.direction, speed, request);
			return false;
		}
	}

	// A wall (or too slow to fall over what is there): the simulated body runs into it by itself, and it costs balance.
	const glm::vec3 normal = FlatDirection(hit.normal, -direction);
	const bool touches = distance < controller->radius + 0.1f;
	if (touches && glm::dot(balance.disturbance, normal) < 0.0f)
	{
		if (wallEventCooldown <= 0.0f)
		{
			wallEventCooldown = 0.3f;
			balance.AddWallImpact(normal);

			BodyReactionEvent event;
			event.type = BodyReactionEventType::WallImpact;
			events.push_back(event);
		}
	}
	return true;
}

void ReactiveBody::RequestFall(FallKind kind, const glm::vec3& direction, float speed, FallRequest request)
{
	request.kind = kind;
	request.direction = FlatDirection(direction, Backward());
	request.speed = speed;

	// Falling with something close in the way: it goes over that when it gets there.
	if (kind == FallKind::BalanceLost || kind == FallKind::Forced)
	{
		FallRequest over = request;
		Physics::HitResult hit;
		const Obstacle obstacle = FindObstacle(request.direction, tuning.obstacleAhead, over, hit);
		if ((obstacle == Obstacle::Trip && (request.alreadyFalling || speed >= tuning.tripMinSpeed))
			|| (obstacle == Obstacle::Over && speed >= tuning.overMinSpeed))
		{
			request = over;
			request.kind = obstacle == Obstacle::Trip ? FallKind::Trip : FallKind::Over;
		}
	}
	lastFall = request;

	state = BodyReactionState::FallPending;
	active.End(parts);
	balance.EndStumble();
	aim = Identity;

	BodyReactionEvent event;
	event.type = BodyReactionEventType::FallRequested;
	event.fall = request;
	events.push_back(event);
}

void ReactiveBody::StopReacting()
{
	for (ReactionPart& part : parts)
		part.powered = false;

	active.End(parts);
	balance.EndStumble();
	aim = Identity;
	wasBalancing = false;
}

void ReactiveBody::EnterFallen()
{
	getUp.Leave(parts);
	if (state == BodyReactionState::Fallen)
		return;

	shot.Reset();
	StopReacting();   // the ragdoll takes the powered bodies as they are
	state = BodyReactionState::Fallen;
}

void ReactiveBody::Brace()
{
	brace.Begin(parts);
}

void ReactiveBody::GoLimp()
{
	brace.End(parts);
}

void ReactiveBody::ApplyFallKick(const FallRequest& request)
{
	EnterFallen();

	const bool obstacle = request.kind == FallKind::Trip || request.kind == FallKind::Over;
	if (obstacle)
		topple.Begin(request);
	if (request.alreadyFalling)
		return;

	// Speeds are only ever raised here, never capped.
	const glm::vec3 up = glm::vec3(0.0f, 1.0f, 0.0f);
	for (Body* body : mesh->hitboxBodies)
	{
		const hashed_string bone(Physics::GetBodyData(body)->hitboxName);
		if (!mesh->IsHitboxActive(bone))
			continue;

		const glm::vec3 velocity = FromPhysics(body->GetLinearVelocity());
		const float along = glm::dot(velocity, request.direction);
		if (along < request.speed)
			Physics::SetLinearVelocity(body, velocity + request.direction * (request.speed - along));

		if (!obstacle && (bone == rig.pelvis || bone == rig.spineLower || bone == rig.spineUpper))
			Physics::SetAngularVelocity(body, FromPhysics(body->GetAngularVelocity()) + glm::cross(up, request.direction) * tuning.fallSpin);
	}
}

void ReactiveBody::OnStoodUp()
{
	topple.End();
	GoLimp();
	getUp.End(parts);
	getUp.Leave(parts);
	StopReacting();
	shot.Reset();
	balance.Reset();
	state = BodyReactionState::Upright;
}

void ReactiveBody::Reset()
{
	for (const ReactionPart& part : parts)
	{
		if (part.powered)
			mesh->SetHitboxMode(part.bone, HitboxMode::Kinematic);
	}

	{
		std::lock_guard<std::mutex> lock(queueMutex);
		queuedHits.clear();
		queuedPushes.clear();
		queuedFall = false;
	}

	OnStoodUp();
	events.clear();
}

glm::vec3 ReactiveBody::Backward() const
{
	return FlatDirection(-MathHelper::GetForwardVector(mesh->Rotation), glm::vec3(0.0f, 0.0f, -1.0f));
}
