#include "ShotReaction.h"

#include <algorithm>
#include <cmath>

#include "../MathHelper.hpp"
#include "../Physics.h"
#include "../RandomHelper.h"

namespace
{
	const glm::quat Identity = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	const glm::vec3 ModelUp = glm::vec3(0.0f, 1.0f, 0.0f);
	const glm::vec3 ModelForward = glm::vec3(0.0f, 0.0f, 1.0f);
	const glm::vec3 ModelRight = glm::vec3(-1.0f, 0.0f, 0.0f);

	const float TrunkDepth = 0.12f;   // m, from the spine to the skin in front of it

	glm::quat RotationOf(const std::unordered_map<hashed_string, glm::mat4>& model, const hashed_string& bone)
	{
		auto it = model.find(bone);
		return it != model.end() ? AnimationPose::DecomposeBone(it->second).rotation : Identity;
	}

	glm::vec3 PositionOf(const std::unordered_map<hashed_string, glm::mat4>& model, const hashed_string& bone)
	{
		auto it = model.find(bone);
		return it != model.end() ? glm::vec3(it->second[3]) : glm::vec3(0.0f);
	}

	// Rises in `rise` seconds from `start`, stays for `hold`, and is gone `fall` later.
	float Window(float time, float start, float rise, float hold, float fall)
	{
		return glm::smoothstep(0.0f, rise, time - start) * (1.0f - glm::smoothstep(0.0f, fall, time - start - rise - hold));
	}

	void Follow(float& value, float target, float rate, float dt)
	{
		value += (target - value) * (1.0f - std::exp(-rate * dt));
	}

	// Back to zero as fast as it can without swinging over to the other side.
	template <typename Value>
	void Settle(Value& value, Value& speed, float rate, float dt)
	{
		const Value push = (speed + value * rate) * dt;
		const float left = std::exp(-rate * dt);
		speed = (speed - push * rate) * left;
		value = (value + push) * left;
	}

	float Random(float least, float most)
	{
		return glm::mix(least, most, RandomHelper::RandomFloat());
	}

	glm::vec3 Normalized(const glm::vec3& value, const glm::vec3& fallback)
	{
		const float length = glm::length(value);
		return length > 0.0001f ? value / length : fallback;
	}
}

void ShotReaction::LoadAssets(const std::unordered_map<hashed_string, glm::mat4>& restModel)
{
	rest = restModel;
}

glm::quat ShotReaction::Rest(const hashed_string& name) const
{
	return RotationOf(rest, name);
}

void ShotReaction::Take(const ReactionHit& hit, bool simulated)
{
	const Body* body = mesh->FindHitboxByName(hit.bone);
	if (body == nullptr || glm::length(hit.impulse) < 0.001f)
		return;

	const glm::quat turn = glm::inverse(FromPhysics(body->GetRotation()));
	const glm::vec3 way = glm::normalize(hit.impulse);
	const glm::quat toModel = glm::inverse(MathHelper::DecomposeMatrix(mesh->GetWorldMatrix()).RotationQuaternion);
	const glm::vec3 flat = Normalized(MathHelper::XZ(toModel * way), -ModelForward);

	if (!simulated)
		Jolt(hit, toModel * way);

	// A lighter hit does not take the hand and the eyes off a worse one that is still fresh.
	const float worth = glm::clamp(glm::length(hit.impulse) / tuning.painReferenceImpulse, tuning.painLeast, 1.0f);
	if (active && time < 0.15f && worth <= severity)
		return;

	bone = hashed_string(hit.bone);
	region = RegionOf(rig, bone);
	belly = region == BodyRegion::Pelvis || bone == rig.spineLower;
	point = turn * (hit.point - FromPhysics(body->GetPosition()));
	inward = turn * way;
	front = -flat.z;
	severity = (active ? std::max(worth, severity * 0.8f) : worth) * Random(0.85f, 1.15f);
	held = tuning.painReachTime * glm::mix(0.6f, 1.0f, std::min(severity, 1.0f)) * Random(0.8f, 1.25f);
	time = 0.0f;
	painTime = active ? std::min(painTime, 0.6f) : 0.0f;
	if (!active)
	{
		hands[0].delay = hands[1].delay = -1.0f;
		atWound = false;
		lookTime = Random(0.12f, 0.25f);
	}
	active = true;

	const Body* chest = mesh->FindHitboxByName(rig.spineUpper.str());
	const glm::vec3 across = toModel * (hit.point - FromPhysics((chest != nullptr ? chest : body)->GetPosition()));
	side = glm::clamp(glm::dot(across, ModelRight) / 0.14f, -1.0f, 1.0f);

	// Shot from behind, no hand gets to where the bullet went in: it hurts, and is held, where it would come out.
	if (front < -0.3f && (region == BodyRegion::Spine || region == BodyRegion::Pelvis))
	{
		const glm::vec3 in = toModel * (hit.point - FromPhysics(body->GetPosition()));
		const glm::vec3 through = toModel * way;
		glm::vec3 out = in + through * std::max(0.0f, (TrunkDepth - in.z) / std::max(0.3f, through.z));
		out.x = glm::clamp(out.x, -0.12f, 0.12f);
		point = turn * glm::inverse(toModel) * out;
		inward = -inward;
	}

	ChooseHands();
}

// The hands without a gun, unless their own arm is the wounded one: that is held against the body. A wound in the middle gets
// both, one after the other; one at the side gets the hand of that side below the ribs, and the other one above.
void ShotReaction::ChooseHands()
{
	const float start = std::max(painTime,
		tuning.painReachDelay * Random(0.8f, 1.5f) + (front < -0.3f && region == BodyRegion::Spine ? 0.45f : 0.0f));
	chosenWithGun = gunInHand;
	const bool low = belly || region == BodyRegion::LegL || region == BodyRegion::LegR;
	const int first = (low ? side > 0.0f : side <= 0.0f) ? 1 : 0;

	for (int i = 0; i < 2; ++i)
	{
		const float before = hands[i].delay;
		hands[i].delay = -1.0f;
		if (HoldsGun(i))
			continue;

		const bool otherFree = !HoldsGun(1 - i) && region != (i == 0 ? BodyRegion::ArmR : BodyRegion::ArmL);
		const bool own = region == (i == 0 ? BodyRegion::ArmL : BodyRegion::ArmR);
		if (own || i == first || !otherFree || region == BodyRegion::ArmL || region == BodyRegion::ArmR)
			hands[i].delay = start;
		else if (std::abs(side) < 0.5f)
			hands[i].delay = start + Random(0.12f, 0.3f);
		if (before >= 0.0f && hands[i].delay >= 0.0f)
			hands[i].delay = before;   // on its way already
	}
}

// Between the wound and whoever it was busy with, for as long as it hurts.
void ShotReaction::GlanceAround(float dt, float pain)
{
	lookTime -= dt;
	if (lookTime <= 0.0f)
	{
		atWound = !atWound && pain > 0.1f;
		const bool low = belly || region == BodyRegion::LegL || region == BodyRegion::LegR;
		lookTime = atWound ? Random(0.4f, 0.8f) + (low ? 0.3f : 0.0f) : Random(0.7f, 1.4f);
	}
}

// For a body that is not simulated: the bullet pushes the trunk, and only that. Hands, feet and head keep their places.
void ShotReaction::Jolt(const ReactionHit& hit, const glm::vec3& way)
{
	const Body* hips = mesh->FindHitboxByName(rig.pelvis.str());
	if (hips == nullptr)
		return;

	const glm::quat toModel = glm::inverse(MathHelper::DecomposeMatrix(mesh->GetWorldMatrix()).RotationQuaternion);
	const glm::vec3 arm = toModel * (hit.point - FromPhysics(hips->GetPosition()));
	const glm::vec3 impulse = way * glm::length(hit.impulse) * BodyReaction::Strength;
	const glm::vec3 turning = glm::cross(arm, impulse) / glm::vec3(tuning.joltInertia, tuning.joltInertiaTwist, tuning.joltInertia);

	joltTurning += turning;
	joltTurning *= std::min(1.0f, tuning.joltMostTurning / std::max(0.01f, glm::length(joltTurning)));
	joltShifting += glm::vec3(impulse.x, 0.0f, impulse.z) / rig.bodyMass;
	joltShifting *= std::min(1.0f, tuning.joltMostShifting / std::max(0.01f, glm::length(joltShifting)));

	const BodyRegion where = RegionOf(rig, hashed_string(hit.bone));
	if (where == BodyRegion::ArmL || where == BodyRegion::ArmR)
		sagging[where == BodyRegion::ArmL ? 0 : 1] = tuning.joltArmTurning * std::min(1.0f, BodyReaction::Strength);
}

glm::quat ShotReaction::AimOff() const
{
	const glm::quat toWorld = MathHelper::DecomposeMatrix(mesh->GetWorldMatrix()).RotationQuaternion;
	return toWorld * glm::angleAxis(sag[rig.weaponHand == rig.handL ? 0 : 1], -ModelRight) * glm::inverse(toWorld);
}

void ShotReaction::Reset()
{
	active = false;
	joltTurn = joltTurning = joltShift = joltShifting = glm::vec3(0.0f);
	sag[0] = sag[1] = sagging[0] = sagging[1] = 0.0f;
	pitch = yaw = roll = look = spread = dip = 0.0f;
	hands[0] = hands[1] = Hand();
	severity = 0.0f;
}

void ShotReaction::Pose(float dt, AnimationPose& pose)
{
	if (!active)
		return;

	time += dt;
	painTime += dt;
	if (gunInHand != chosenWithGun && painTime < held)
		ChooseHands();   // it drew the gun, or put it away

	const bool leg = region == BodyRegion::LegL || region == BodyRegion::LegR;
	const bool arm = region == BodyRegion::ArmL || region == BodyRegion::ArmR;
	const float ahead = std::max(0.0f, front), behind = std::max(0.0f, -front);

	// What the hit part asks for: the shock of the first moment, the pain after it, and what is left of that while the hand
	// is on the wound.
	// Shot from behind it arches back against the push, as soon as that lets it.
	const float shock = Window(time, 0.1f * behind, 0.12f, glm::mix(0.35f, 0.6f, behind), 0.6f);
	const float pain = std::max(Window(painTime, 0.12f, 0.25f, belly || leg ? 1.1f : 0.6f, 1.0f), (leg ? 0.8f : 0.5f) * Window(painTime, 0.3f, 0.3f, held, 0.9f));
	float wantPitch = 0.0f, wantYaw = 0.0f, wantRoll = 0.0f, wantSpread = 0.0f, wantDip = 0.0f;
	if (leg)
	{
		// Down to where the hand gets to it: the thigh, or the knee when it is hit below that.
		wantPitch = 0.36f * pain;
		wantYaw = 0.12f * side * pain;
		wantRoll = 0.15f * side * pain;
		wantDip = 0.03f * pain;
	}
	else if (arm)
	{
		wantPitch = 0.13f * pain;
		wantYaw = 0.12f * side * (1.0f + front) * pain;
		wantRoll = 0.1f * side * pain;
		wantDip = 0.03f * pain;
	}
	else if (region == BodyRegion::Head)
	{
		wantPitch = 0.18f * pain;
		wantRoll = 0.12f * side * pain;
		wantDip = 0.04f * pain;
	}
	else
	{
		// In the belly it doubles over; in the chest the hand goes there and little else changes.
		wantPitch = (belly ? 0.4f : 0.13f) * ahead * pain - (belly ? 0.32f : 0.42f) * behind * shock + 0.12f * behind * pain;
		wantYaw = 0.12f * side * front * pain;
		wantRoll = (0.09f + 0.11f * (1.0f - std::abs(front))) * side * pain;
		wantDip = (belly ? 0.06f : 0.015f) * ahead * pain + 0.03f * behind * shock;
		wantSpread = 0.5f * behind * shock;
	}
	if (aiming)
		wantPitch *= 0.75f;
	if (moving)
		wantPitch *= 0.65f;
	GlanceAround(dt, pain);
	const float wantLook = atWound && region != BodyRegion::Head ? 1.0f - behind * shock : 0.0f;

	Settle(joltTurn, joltTurning, tuning.joltSettle, dt);
	Settle(joltShift, joltShifting, tuning.joltSettle, dt);
	for (int i = 0; i < 2; ++i)
		Settle(sag[i], sagging[i], tuning.joltSettle, dt);

	const float quick = 8.0f, much = severity * BodyReaction::Strength;
	Follow(pitch, wantPitch * much, quick, dt);
	Follow(yaw, wantYaw * much, quick, dt);
	Follow(roll, wantRoll * much, quick, dt);
	Follow(look, wantLook, 9.0f, dt);
	Follow(spread, wantSpread * std::min(much, 1.0f), quick, dt);
	Follow(dip, wantDip * much, quick, dt);
	for (int i = 0; i < 2; ++i)   // a gun drawn in the meantime takes its hand off
		Follow(hands[i].weight, hands[i].delay >= 0.0f && !HoldsGun(i) ? Window(painTime, hands[i].delay, 0.25f, held, 0.6f) : 0.0f, quick, dt);

	if (time > 1.0f && std::abs(pitch) + std::abs(yaw) + std::abs(roll) + look + spread + dip * 5.0f + hands[0].weight + hands[1].weight < 0.02f)
	{
		active = false;
		hands[0].weight = hands[1].weight = 0.0f;
		return;
	}

	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), pose, model);

	// The trunk bends and is jolted; the head looks where it looked, and the arms hang or point as they did.
	const float jolted = glm::length(joltTurn);
	const glm::quat jolt = jolted > 0.0001f ? glm::angleAxis(jolted, joltTurn / jolted) : Identity;
	const glm::quat bend = jolt * glm::angleAxis(-yaw, ModelUp) * glm::angleAxis(pitch, -ModelRight) * glm::angleAxis(roll, ModelForward);
	const glm::quat glance = glm::angleAxis(-0.35f * look * side, ModelUp) * glm::angleAxis(0.55f * look - 0.5f * spread, -ModelRight);
	const auto turned = [&](const hashed_string& name, const glm::quat& turn) { rotations[name] = turn * RotationOf(model, name); };

	rotations.clear();
	turned(rig.spineLower, glm::slerp(Identity, bend, 0.5f));
	turned(rig.spineUpper, bend);
	turned(rig.neck, glm::slerp(Identity, bend, 0.5f) * glm::slerp(Identity, glance, 0.45f));
	turned(rig.head, glm::slerp(Identity, bend, 0.15f) * glance);
	for (int i = 0; i < 2; ++i)
	{
		const bool weapon = HoldsGun(i);
		const hashed_string& upper = i == 0 ? rig.upperArmL : rig.upperArmR;
		const hashed_string& lower = i == 0 ? rig.lowerArmL : rig.lowerArmR;
		const hashed_string& hand = i == 0 ? rig.handL : rig.handR;
		turned(upper, Identity);
		turned(lower, Identity);
		turned(hand, Identity);

		// Shot in the back, the arms fly out.
		const float out = i == 0 ? -1.0f : 1.0f;
		const float share = spread * (weapon ? 0.35f : 0.9f);
		if (share > 0.01f)
		{
			const auto swing = [&](const hashed_string& from, const hashed_string& to, const glm::vec3& direction)
			{
				const glm::vec3 now = Normalized(rotations[from] * glm::inverse(RotationOf(model, from)) * (PositionOf(model, to) - PositionOf(model, from)), -ModelUp);
				const glm::quat turn = glm::slerp(Identity, glm::rotation(now, glm::normalize(direction)), share);
				rotations[from] = turn * rotations[from];
				return turn;
			};
			swing(upper, lower, ModelRight * out - ModelForward * 0.45f + ModelUp * 0.05f);
			const glm::quat turn = swing(lower, hand, ModelRight * out * 0.7f + ModelForward * 0.1f + ModelUp * 0.75f);
			rotations[hand] = turn * rotations[hand];
		}
	}
	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), pose, rotations, {}, hashed_string(), glm::mat4(1.0f));

	MoveHips(model, joltShift - ModelUp * dip, pose);
	for (int i = 0; i < 2; ++i)
		HoldArm(i, model, (1.0f - hands[i].weight) * (1.0f - glm::clamp(spread * (HoldsGun(i) ? 0.35f : 1.0f), 0.0f, 1.0f)),
			aiming ? 0.35f : 0.6f, pose);

	const bool both = hands[0].delay >= 0.0f && hands[1].delay >= 0.0f && !arm;
	for (int i = 0; i < 2; ++i)
	{
		Hand& hand = hands[i];
		if (hand.weight < 0.01f || hand.delay < 0.0f && hand.weight < 0.05f)
			continue;

		AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), pose, bent);

		// Its own wounded arm is held against the body; every other wound is where the bullet went in.
		glm::vec3 target, into;
		if (region == (i == 0 ? BodyRegion::ArmL : BodyRegion::ArmR))
		{
			target = PositionOf(bent, rig.spineLower) + RotationOf(bent, rig.spineLower) * glm::inverse(Rest(rig.spineLower))
				* (ModelForward * 0.17f + ModelUp * 0.12f + ModelRight * (i == 0 ? -0.04f : 0.04f));
			into = -ModelForward;
		}
		else
		{
			target = PositionOf(bent, bone) + RotationOf(bent, bone) * point;
			into = RotationOf(bent, bone) * inward;
			if (bone == rig.calfL || bone == rig.footL || bone == rig.calfR || bone == rig.footR)
			{
				const bool left = region == BodyRegion::LegL;   // on the leg above the knee
				target = glm::mix(PositionOf(bent, left ? rig.calfL : rig.calfR), PositionOf(bent, left ? rig.thighL : rig.thighR), 0.3f) + ModelForward * 0.08f;
				into = -ModelForward;
			}
			if (bone == rig.neck)
				target += into * 0.05f - ModelUp * 0.06f;   // on the throat, not in front of the mouth
			if (both)
				target += ModelRight * (i == 0 ? -0.03f : 0.03f) + ModelUp * (i == 0 ? 0.03f : -0.02f);
		}

		const float follow = hand.weight < 0.05f ? 1.0f : 1.0f - std::exp(-14.0f * dt);
		hand.point += (target - hand.point) * follow;
		hand.inward = Normalized(hand.inward + (into - hand.inward) * follow, into);
		Reach(i, pose);
	}
}

void ShotReaction::MoveHips(const std::unordered_map<hashed_string, glm::mat4>& before, const glm::vec3& by, AnimationPose& pose)
{
	if (glm::length(by) < 0.001f)
		return;

	const glm::vec3 feet[2] = { PositionOf(before, rig.footL), PositionOf(before, rig.footR) };

	AnimationPose::BoneTRS hips = AnimationPose::DecomposeBone(before.at(rig.pelvis));
	hips.translation += by;
	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), pose, {}, {}, rig.pelvis, AnimationPose::ComposeBone(hips));
	for (int i = 0; i < 2; ++i)
	{
		const glm::quat turn = RotationOf(before, i == 0 ? rig.footL : rig.footR);
		AnimationPose::ApplyTwoBoneIKInPlace(mesh->GetRootNode(), pose, i == 0 ? rig.thighL : rig.thighR, i == 0 ? rig.calfL : rig.calfR,
			i == 0 ? rig.footL : rig.footR, feet[i], 1.0f, &turn);
	}
}

void ShotReaction::HoldArm(int arm, const std::unordered_map<hashed_string, glm::mat4>& before, float weight, float along, AnimationPose& pose)
{
	const hashed_string& upper = arm == 0 ? rig.upperArmL : rig.upperArmR;
	const hashed_string& lower = arm == 0 ? rig.lowerArmL : rig.lowerArmR;
	const hashed_string& hand = arm == 0 ? rig.handL : rig.handR;
	if (weight < 0.01f || !mesh->IsHitboxActive(hand))
		return;

	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), pose, bent);
	const glm::vec3 shoulder = PositionOf(bent, upper), shoulderBefore = PositionOf(before, upper), handBefore = PositionOf(before, hand);
	const float length = glm::distance(shoulderBefore, PositionOf(before, lower)) + glm::distance(PositionOf(before, lower), handBefore);
	const glm::vec3 reach = handBefore + (shoulder - shoulderBefore) * along - shoulder;

	// Neither pulled straight nor folded up.
	const float far = glm::length(reach), farBefore = glm::distance(shoulderBefore, handBefore);
	const glm::vec3 target = shoulder + Normalized(reach, -ModelUp) * glm::clamp(far, std::min(farBefore, length * 0.6f), length * 0.985f);

	const glm::quat sagged = glm::angleAxis(sag[arm], -ModelRight);
	const glm::quat turn = sagged * RotationOf(before, hand);
	AnimationPose::ApplyTwoBoneIKInPlace(mesh->GetRootNode(), pose, upper, lower, hand, shoulder + sagged * (target - shoulder), weight, &turn);
}

void ShotReaction::SteadyGun(const AnimationPose& animated, AnimationPose& pose, float share)
{
	if (!aiming || !gunInHand)
		return;
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), animated, model);
	HoldArm(rig.weaponHand == rig.handL ? 0 : 1, model, share, 0.35f, pose);
}

// The middle of the hand goes on the wound, palm to the body, and the forearm comes to it from an elbow held out to the side.
void ShotReaction::Reach(int arm, AnimationPose& pose)
{
	const hashed_string& upper = arm == 0 ? rig.upperArmL : rig.upperArmR;
	const hashed_string& lower = arm == 0 ? rig.lowerArmL : rig.lowerArmR;
	const hashed_string& hand = arm == 0 ? rig.handL : rig.handR;
	if (!mesh->IsHitboxActive(hand))
		return;

	const glm::vec3 shoulder = PositionOf(bent, upper);
	const glm::vec3 elbowBefore = PositionOf(bent, lower), wristBefore = PositionOf(bent, hand);
	const float upperLength = glm::distance(shoulder, elbowBefore), lowerLength = glm::distance(elbowBefore, wristBefore);
	const float length = upperLength + lowerLength;
	const glm::vec3 skin = hands[arm].point - hands[arm].inward * 0.035f;

	const float weight = hands[arm].weight * (1.0f - glm::smoothstep(1.25f, 1.6f, glm::distance(shoulder, skin) / length));
	if (weight < 0.01f)
		return;

	// The higher the wound, the further the elbow hangs below the hand; low down it goes back instead.
	const glm::quat trunk = RotationOf(bent, rig.spineUpper) * glm::inverse(Rest(rig.spineUpper));
	const float low = PositionOf(bent, rig.pelvis).y, high = PositionOf(bent, rig.spineUpper).y;
	const float height = glm::clamp((skin.y - low) / std::max(0.05f, high - low), 0.0f, 1.0f);
	const float out = arm == 0 ? -1.0f : 1.0f;
	const glm::vec3 outside = ModelRight * out - ModelUp * glm::mix(0.2f, 0.6f, height) - ModelForward * glm::mix(0.7f, 0.0f, height);

	// Over to the other side of the body the elbow goes in front of it, or the arm would lie inside.
	const float past = -out * glm::dot(glm::inverse(trunk) * (skin - PositionOf(bent, rig.spineUpper)), ModelRight);
	const glm::vec3 pole = trunk * glm::mix(outside, ModelForward - ModelUp * 0.45f + ModelRight * out * 0.3f, glm::smoothstep(0.02f, 0.16f, past));

	// Where the wrist has to be depends on how the forearm lies, and that on the wrist.
	glm::vec3 elbow = elbowBefore, wrist = wristBefore, axis = Normalized(wrist - elbow, ModelForward);
	for (int i = 0; i < 4; ++i)
	{
		const glm::vec3 to = skin - axis * 0.08f - shoulder;
		const glm::vec3 along = Normalized(to, -ModelUp);
		const float far = glm::clamp(glm::length(to), std::abs(upperLength - lowerLength) + 0.02f, length * 0.985f);
		const float share = (upperLength * upperLength - lowerLength * lowerLength + far * far) / (2.0f * far);
		const float bow = std::sqrt(std::max(0.0f, upperLength * upperLength - share * share));
		elbow = shoulder + along * share + Normalized(pole - along * glm::dot(pole, along), -ModelForward) * bow;
		wrist = shoulder + along * far;
		axis = Normalized(wrist - elbow, axis);
	}

	const glm::quat swing = glm::rotation(Normalized(elbowBefore - shoulder, -ModelUp), Normalized(elbow - shoulder, -ModelUp));
	const glm::quat bend = glm::rotation(Normalized(swing * (wristBefore - elbowBefore), axis), axis) * swing;
	const glm::quat carried = bend * RotationOf(bent, hand);

	// The forearm and the hand roll until the palm lies on the body.
	const glm::vec3 fingers = Normalized(PositionOf(rest, hand) - PositionOf(rest, lower), ModelRight);
	const glm::vec3 restPalm = Normalized(-ModelUp + fingers * glm::dot(ModelUp, fingers), -ModelUp);
	glm::vec3 palm = carried * glm::inverse(Rest(hand)) * restPalm;
	glm::vec3 onto = hands[arm].inward;
	palm = Normalized(palm - axis * glm::dot(palm, axis), ModelUp);
	onto = Normalized(onto - axis * glm::dot(onto, axis), palm);
	const float roll = glm::clamp(std::atan2(glm::dot(glm::cross(palm, onto), axis), glm::dot(palm, onto)), -2.0f, 2.0f);

	rotations.clear();
	rotations[upper] = swing * RotationOf(bent, upper);
	rotations[lower] = glm::angleAxis(roll * 0.6f, axis) * bend * RotationOf(bent, lower);
	rotations[hand] = glm::angleAxis(roll, axis) * carried;
	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), pose, rotations,
		{ { upper, weight }, { lower, weight }, { hand, weight } }, hashed_string(), glm::mat4(1.0f));
}
