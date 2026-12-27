#include "ActiveBalance.h"

#include <algorithm>
#include <cmath>

#include "../Logger.hpp"
#include "../DebugDraw.hpp"
#include "../MathHelper.hpp"
#include "../Physics.h"

namespace
{
	constexpr float Gravity = 9.81f;
	const glm::quat Identity = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	const glm::vec3 Up = glm::vec3(0.0f, 1.0f, 0.0f);

	glm::vec2 Flat(const glm::vec3& value) { return glm::vec2(value.x, value.z); }

	float Smooth(float value)
	{
		value = glm::clamp(value, 0.0f, 1.0f);
		return value * value * (3.0f - 2.0f * value);
	}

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

	// The short way from one rotation to the other: axis times angle, world space.
	glm::vec3 TurnBetween(const glm::quat& from, const glm::quat& to)
	{
		glm::quat delta = glm::normalize(to * glm::inverse(from));
		if (delta.w < 0.0f)
			delta = -delta;
		const glm::vec3 axis(delta.x, delta.y, delta.z);
		const float sine = glm::length(axis);
		return sine > 1e-5f ? axis / sine * (2.0f * std::atan2(sine, delta.w)) : glm::vec3(0.0f);
	}

	// The speed after `dt` of a critically damped spring `offset` away from rest. Stable for any frame time.
	template <typename T>
	T SpringSpeed(const T& speed, const T& offset, float stiffness, float dt)
	{
		return (speed + offset * (stiffness * stiffness * dt)) / (1.0f + 2.0f * stiffness * dt + stiffness * stiffness * dt * dt);
	}

	glm::vec3 Limited(const glm::vec3& value, float length)
	{
		const float is = glm::length(value);
		return is > length ? value * (length / is) : value;
	}

	float Cross(const glm::vec2& a, const glm::vec2& b) { return a.x * b.y - a.y * b.x; }

	// The point of the convex hull of `points` closest to `point`. Reorders `points`.
	glm::vec2 ClosestInHull(std::vector<glm::vec2>& points, const glm::vec2& point)
	{
		if (points.empty())
			return point;

		std::sort(points.begin(), points.end(), [](const glm::vec2& a, const glm::vec2& b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
		thread_local std::vector<glm::vec2> hull;
		hull.clear();
		for (int side = 0; side < 2; ++side)
		{
			const size_t start = hull.size();
			for (size_t n = 0; n < points.size(); ++n)
			{
				const glm::vec2& next = side == 0 ? points[n] : points[points.size() - 1 - n];
				while (hull.size() >= start + 2 && Cross(hull.back() - hull[hull.size() - 2], next - hull.back()) <= 0.0f)
					hull.pop_back();
				hull.push_back(next);
			}
			hull.pop_back();
		}
		if (hull.size() < 3)
			return hull.empty() ? points[0] : hull[0];

		bool inside = true;
		glm::vec2 closest = hull[0];
		float best = 1e9f;
		for (size_t i = 0; i < hull.size(); ++i)
		{
			const glm::vec2& a = hull[i];
			const glm::vec2 edge = hull[(i + 1) % hull.size()] - a;
			inside = inside && Cross(edge, point - a) >= 0.0f;
			const glm::vec2 on = a + edge * glm::clamp(glm::dot(point - a, edge) / std::max(1e-6f, glm::dot(edge, edge)), 0.0f, 1.0f);
			const float distance = glm::distance(on, point);
			if (distance < best)
			{
				best = distance;
				closest = on;
			}
		}
		return inside ? point : closest;
	}

	void ChangeVelocity(Body* body, const glm::vec3& change)
	{
		Physics::SetLinearVelocity(body, FromPhysics(body->GetLinearVelocity()) + change);
	}
}

void ActiveBalance::LoadAssets(const std::unordered_map<hashed_string, glm::mat4>& restModel)
{
	restPelvisHeight = PositionOf(restModel, rig.pelvis).y;
	legLength = glm::distance(PositionOf(restModel, rig.thighL), PositionOf(restModel, rig.calfL))
		+ glm::distance(PositionOf(restModel, rig.calfL), PositionOf(restModel, rig.footL));
	footHeight = PositionOf(restModel, rig.footL).y;
	restFoot[0] = RotationOf(restModel, rig.footL);
	restFoot[1] = RotationOf(restModel, rig.footR);
	pendulum = std::sqrt(Gravity / restPelvisHeight);
}

ActiveBalance::Ground ActiveBalance::GroundUnder(const glm::vec3& position) const
{
	const auto hit = Physics::LineTrace(position + Up * 0.5f, position - Up * 0.7f, BodyType::World);
	return { hit.hasHit, hit.hasHit ? hit.position.y : position.y };
}

glm::vec3 ActiveBalance::StanceSpot(int foot) const
{
	const glm::vec3 offset = PositionOf(model, foot == 0 ? rig.footL : rig.footR) - PositionOf(model, rig.pelvis);
	const glm::vec3 hips = FromPhysics(pelvis->GetPosition());
	// With a leg hurt the good foot goes under the body, and the other one out to the side.
	const glm::vec3 turned = meshRotation * offset + right * (0.4f * tuning.feetApart * (LegHurt(1) - LegHurt(0)))
		- forward * (0.1f * LegHurt(foot));
	return glm::vec3(hips.x + turned.x, groundY + footHeight + clearance, hips.z + turned.z);
}

glm::quat ActiveBalance::FlatFoot(int foot) const
{
	// Flat on the ground, pointing the way the animation points it.
	const glm::quat animated = meshRotation * RotationOf(model, foot == 0 ? rig.footL : rig.footR);
	const glm::quat flat = meshRotation * restFoot[foot];
	const glm::vec3 turn = TurnBetween(flat, animated);
	return glm::angleAxis(glm::clamp(turn.y, -0.8f, 0.8f), Up) * flat;
}

float ActiveBalance::StepLimit() const
{
	return tuning.strideMax * legLength;
}

bool ActiveBalance::CanStand(const AnimationPose& pose)
{
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), pose, model);
	return crouched || PositionOf(model, rig.pelvis).y > restPelvisHeight * tuning.lowestHips;
}

float ActiveBalance::Tension(const std::vector<ReactionPart>& parts, const hashed_string& bone) const
{
	for (const ReactionPart& part : parts)
	{
		if (part.bone == bone)
			return part.Strength(tuning);
	}
	return 1.0f;
}

void ActiveBalance::End(const std::vector<ReactionPart>& parts)
{
	// A ragdoll has its own damping.
	if (active && !mesh->InRagdoll)
	{
		for (const ReactionPart& part : parts)
		{
			if (Body* body = mesh->FindHitboxByName(part.bone.str()))
				Physics::SetAngularDamping(body, Physics::HitBoxAngularDamping);
		}
	}
	active = false;
	staggers = false;
}

bool ActiveBalance::Begin(std::vector<ReactionPart>& parts, const glm::vec3& push)
{
	for (const hashed_string* bone : { &rig.pelvis, &rig.spineUpper, &rig.thighL, &rig.calfL, &rig.footL, &rig.thighR, &rig.calfR, &rig.footR })
	{
		if (!mesh->IsHitboxActive(*bone) || mesh->FindHitboxByName(bone->str()) == nullptr)
			return false;
	}

	for (ReactionPart& part : parts)
	{
		if (!mesh->IsHitboxActive(part.bone))
			continue;

		mesh->SetHitboxMode(part.bone, HitboxMode::Powered);
		part.powered = true;

		// The feet are put down by the steps, on ground they have looked for; the floor under them would only shake them.
		Body* body = mesh->FindHitboxByName(part.bone.str());
		if (part.bone == rig.footL || part.bone == rig.footR)
			Physics::SetCollisionMask(body, BodyType::None);
		Physics::SetGravityFactor(body, part.leg ? 0.0f : 1.0f);
	}

	active = true;
	begun = true;
	alarm = 0.0f;
	calmTime = 0.0f;
	blendingOut = false;
	blend = 1.0f;
	landed = 0;
	lastStep = -1;
	sinceLanding = 1.0f;
	noGround = false;
	staggers = false;
	gaveUp = "";
	pelvis = mesh->FindHitboxByName(rig.pelvis.str());
	chest = mesh->FindHitboxByName(rig.spineUpper.str());

	const Ground under = GroundUnder(mesh->Position);
	clearance = under.found ? glm::clamp(mesh->Position.y - under.y, 0.0f, 0.06f) : 0.0f;
	groundY = mesh->Position.y - clearance;

	for (int i = 0; i < 2; ++i)
	{
		const Body* body = mesh->FindHitboxByName((i == 0 ? rig.footL : rig.footR).str());
		Foot foot;
		foot.position = FromPhysics(body->GetPosition());
		foot.rotation = FromPhysics(body->GetRotation());
		foot.velocity = FromPhysics(body->GetLinearVelocity());
		foot.standing = 1.0f;
		// Crouched, it kneels on the ball of one foot.
		foot.planted = foot.position.y < groundY + clearance + footHeight + (crouched ? 0.25f : 0.05f);
		if (!foot.planted)
		{
			// Caught in the middle of a stride: that step is finished first.
			foot.from = foot.to = foot.position;
			foot.to.y = groundY + footHeight + clearance;
			foot.fromRotation = foot.rotation;
			foot.duration = tuning.stepTimeMin;
		}
		foot.rolled = foot.position;
		foot.rolledRotation = foot.rotation;
		feet[i] = foot;
	}
	if (!feet[0].planted && !feet[1].planted)
		feet[feet[0].position.y < feet[1].position.y ? 0 : 1].planted = true;

	Throw(parts, push);
	return true;
}

void ActiveBalance::Throw(const std::vector<ReactionPart>& parts, const glm::vec3& push)
{
	// A push lands on the chest: the hips and the head follow through the joints.
	float mass = 0.0f, thrown = 0.0f;
	const auto share = [&](const ReactionPart& part)
	{
		if (part.bone == rig.pelvis) return tuning.pushOnHips;
		if (part.bone == rig.neck || part.bone == rig.head) return 0.8f;
		return 1.25f;
	};

	for (const ReactionPart& part : parts)
	{
		if (part.leg || !part.powered) continue;
		const float own = Physics::BodyMass(mesh->FindHitboxByName(part.bone.str()));
		mass += own;
		thrown += own * share(part);
	}
	if (thrown <= 0.0f)
		return;

	for (const ReactionPart& part : parts)
	{
		if (!part.leg && part.powered)
			ChangeVelocity(mesh->FindHitboxByName(part.bone.str()), push * (share(part) * mass / thrown));
	}

	blendingOut = false;
	calmTime = 0.0f;
}

void ActiveBalance::KickFoot(int index, const glm::vec3& impulse)
{
	if (!active)
		return;

	Foot& foot = feet[index];
	const glm::vec3 slip = Limited(MathHelper::XZ(impulse) * 0.008f, 0.3f);
	if (foot.planted && feet[1 - index].planted)
		StartStep(index, foot.position + slip, tuning.legGiveTime, true);
	else if (foot.planted)
		foot.position += slip * 0.3f;   // the only one on the ground: it slips and holds
	else
		foot.to += slip;
}

void ActiveBalance::HurtLeg(int index, float amount, float limp)
{
	Foot& foot = feet[index];
	foot.hurt = std::min(1.0f, LegHurt(index) + amount);
	foot.limp = std::max(limp, foot.limp - foot.sinceHurt);
	foot.sinceHurt = 0.0f;
	calmTime = 0.0f;
	blendingOut = false;
}

float ActiveBalance::LegHurt(int index) const
{
	const Foot& foot = feet[index];
	return foot.hurt * (1.0f - glm::smoothstep(0.0f, tuning.legHurtFade, foot.sinceHurt - foot.limp));
}

float ActiveBalance::LegWeak(int index) const
{
	const Foot& foot = feet[index];
	return foot.hurt * (1.0f - glm::smoothstep(0.0f, tuning.legWeakTime, foot.sinceHurt - tuning.legGiveTime));
}

// 0..1 of the weight. Nothing at first, then what the pain lets it.
float ActiveBalance::Carries(int index) const
{
	const float least = glm::mix(1.0f, tuning.legHurtCarry, LegWeak(index));
	return least * glm::mix(1.0f, glm::smoothstep(0.0f, 0.2f, feet[index].sinceHurt - tuning.legGiveTime), std::min(1.0f, feet[index].hurt * 1.5f));
}

int ActiveBalance::TakeSteps()
{
	const int steps = landed;
	landed = 0;
	return steps;
}

void ActiveBalance::SupportPoints(std::vector<glm::vec2>& points, int only, bool leaning) const
{
	points.clear();
	const bool both = only < 0 && (feet[0].planted || feet[0].light) && (feet[1].planted || feet[1].light);
	for (int i = 0; i < 2; ++i)
	{
		const Foot& foot = feet[i];
		if ((only < 0 && !foot.planted && !foot.light) || (only >= 0 && only != i))
			continue;
		if (both && Carries(i) < 0.05f && Carries(1 - i) >= 0.05f)
			continue;

		// The sole: from the heel behind the ankle to the ball of the foot.
		const glm::quat turn = foot.rotation * glm::inverse(restFoot[i]);
		const glm::vec3 ahead = MathHelper::XZ(turn * glm::vec3(0.0f, 0.0f, 1.0f));
		const glm::vec2 along = glm::length(ahead) > 0.01f ? glm::normalize(Flat(ahead)) : Flat(forward);
		const glm::vec2 across(-along.y, along.x);
		// With the other leg to stand on, a hurt one is leaned on only so far.
		// (as long as it limps, also when it is strong enough again)
		const float spared = LegHurt(i) - LegHurt(1 - i);
		const glm::vec2 ankle = leaning && both && spared > 0.0f
			? glm::mix(Flat(foot.position), Flat(feet[1 - i].position), std::min(1.0f, spared * 1.8f)) : Flat(foot.position);
		for (const float length : { -0.05f, 0.14f })
			for (const float width : { -0.04f, 0.04f })
				points.push_back(ankle + along * length + across * width);
	}
}

glm::vec3 ActiveBalance::LandingSpot(int foot, float timeLeft) const
{
	const Foot& stance = feet[1 - foot];
	const glm::vec3 hips = FromPhysics(pelvis->GetPosition());

	// Where the body will be when the foot comes down, tipping over the foot it stands on meanwhile.
	thread_local std::vector<glm::vec2> sole;
	SupportPoints(sole, 1 - foot);
	const glm::vec2 pivot = ClosestInHull(sole, Flat(capture));
	const glm::vec2 caught = pivot + (Flat(capture) - pivot) * std::exp(pendulum * timeLeft);
	const glm::vec2 arriving = Flat(centre) + Flat(velocity) * timeLeft;

	// Stepping all the way out to the capture point would stop the body dead in one stride; a staggering body puts its
	// feet a bit short of it and needs the next one. Not when it is slow already, and not sideways: the legs do not cross,
	// so only every other step helps there.
	const float speed = glm::length(velocity);
	const float whole = std::max(1.0f - speed / 1.5f, speed > 0.1f ? std::abs(glm::dot(velocity, right)) / speed : 0.0f);
	glm::vec2 spot = glm::mix(arriving, caught, glm::mix(tuning.stepCatch, 1.15f, glm::clamp(whole, 0.0f, 1.0f)));

	const float side = foot == 0 ? -1.0f : 1.0f;
	const glm::vec2 out = Flat(right) * side;
	spot += out * tuning.feetApart * 0.5f;
	// A walk goes on over the foot. The leg that is hurt is not trusted with a long way.
	spot += Flat(pace) * (going * 0.12f * (1.0f - 0.5f * LegHurt(foot)));

	// As far as the leg reaches from where the hips will be.
	const glm::vec2 hipsThen = Flat(hips) + Flat(velocity) * timeLeft;
	glm::vec2 reach = spot - hipsThen;
	const float far = glm::length(reach);
	if (far > StepLimit())
		spot = hipsThen + reach * (StepLimit() / far);

	// The legs do not cross.
	const float past = glm::dot(spot - Flat(stance.position), out);
	if (past < tuning.feetApart * 0.7f)
		spot += out * (tuning.feetApart * 0.7f - past);

	return glm::vec3(spot.x, groundY + footHeight + clearance, spot.y);
}

void ActiveBalance::StartStep(int index, const glm::vec3& to, float duration, bool light)
{
	Foot& foot = feet[index];
	foot.planted = false;
	foot.position = foot.rolled;   // it leaves the ground from the edge it has rolled onto
	foot.rotation = foot.rolledRotation;
	foot.from = foot.position;
	foot.fromRotation = foot.rotation;
	foot.to = to;
	foot.time = 0.0f;
	foot.duration = duration;
	foot.light = light;
	foot.lift = (tuning.stepLift + 0.08f * glm::distance(Flat(to), Flat(foot.position))) * (1.0f - 0.6f * LegHurt(index));
	lastStep = index;
}

void ActiveBalance::ChooseStep(float strength)
{
	// At a run the foot behind leaves the ground before the other one has come down.
	const float fast = glm::length(pace);
	if (feet[0].planted != feet[1].planted && going > 0.5f && fast > tuning.runFrom)
	{
		const int behind = feet[0].planted ? 0 : 1;
		const Foot& swinging = feet[1 - behind];
		const glm::vec3 hips = FromPhysics(pelvis->GetPosition());
		if (glm::dot(hips - feet[behind].position, pace) > 0.35f * legLength * fast && swinging.time > 0.3f * swinging.duration)
			StartStep(behind, LandingSpot(behind, tuning.stepTimeMax), tuning.stepTimeMax);
		return;
	}
	if (!feet[0].planted || !feet[1].planted || sinceLanding < (going > 0.5f && fast > tuning.runFrom ? 0.0f : 0.02f))
		return;

	const float slower = 1.0f / glm::mix(0.6f, 1.0f, strength);

	// A foot the body has moved away from, further than the leg reaches, comes along, however safe the balance is.
	int left = -1;
	const float backwards = glm::clamp(-glm::dot(velocity, forward) / std::max(0.3f, glm::length(velocity)), 0.0f, 1.0f);
	float most = 0.0f;
	for (int i = 0; i < 2; ++i)
	{
		const Body* thigh = mesh->FindHitboxByName((i == 0 ? rig.thighL : rig.thighR).str());
		const glm::vec3 away = FromPhysics(thigh->GetPosition()) - feet[i].position;
		const float over = glm::length(away) - legLength * (glm::mix(tuning.stepStretch, tuning.stepStretchBack, backwards)
			+ 0.1f * LegHurt(1 - i));   // that leaves the hurt one alone under the body
		if (over > most && glm::dot(MathHelper::XZ(away), velocity) > 0.0f && glm::length(velocity) > 0.3f)
		{
			most = over;
			left = i;
		}
	}
	if (left >= 0)
	{
		const float duration = glm::mix(tuning.stepTimeMin, tuning.stepTimeMax, 0.5f) * slower;
		StartStep(left, LandingSpot(left, duration), duration);
		return;
	}

	if (outside > tuning.stepMargin)
	{
		// The foot that catches the body best. After that they take turns: the one that has just come down carries the body
		// over, the other one follows.
		int best = 0;
		float bestCost = 1e9f;
		for (int i = 0; i < 2; ++i)
		{
			if (i == lastStep && sinceLanding < 0.5f)
				continue;

			// Lifting the good foot means standing on the hurt one.
			const float trust = 0.3f * LegHurt(1 - i);
			const float duration = tuning.stepTimeMin * slower;
			const glm::vec3 spot = LandingSpot(i, duration);
			thread_local std::vector<glm::vec2> points;
			SupportPoints(points, 1 - i);
			const glm::vec2 ahead = Flat(centre) + Flat(velocity) * (duration + 1.0f / pendulum);
			points.push_back(Flat(spot) + glm::vec2(0.05f, 0.05f));
			points.push_back(Flat(spot) - glm::vec2(0.05f, 0.05f));
			const float missed = glm::distance(ClosestInHull(points, ahead), ahead);
			const float cost = trust + missed + 0.1f * glm::distance(Flat(spot), Flat(feet[i].position));
			if (cost < bestCost)
			{
				bestCost = cost;
				best = i;
			}
		}

		const float length = glm::distance(Flat(LandingSpot(best, tuning.stepTimeMin)), Flat(feet[best].position));
		// Sideways the foot that only closes up is drawn in at once, the other one has to go out again.
		const float outward = glm::dot(velocity, right) * (best == 0 ? -1.0f : 1.0f);
		const float closing = glm::clamp(-outward / std::max(0.5f, glm::length(velocity)), 0.0f, 1.0f);
		const float duration = glm::mix(tuning.stepTimeMin, glm::mix(tuning.stepTimeMax, tuning.stepTimeMin, closing),
			glm::clamp(length / StepLimit(), 0.0f, 1.0f)) * slower
			* (1.0f - 0.3f * LegHurt(1 - best)) * (1.0f + 0.25f * LegHurt(best));   // the good foot hurries, the hurt one drags
		StartStep(best, LandingSpot(best, duration), duration);
		return;
	}

	// Safe: the feet are brought back under the body one after the other.
	if (glm::length(velocity) > 0.5f)
		return;

	int farthest = -1;
	most = tuning.stanceError;
	for (int i = 0; i < 2; ++i)
	{
		const float off = glm::distance(Flat(StanceSpot(i)), Flat(feet[i].position))
			+ 0.15f * glm::length(TurnBetween(feet[i].rotation, FlatFoot(i)));
		if (off > most)
		{
			most = off;
			farthest = i;
		}
	}
	if (farthest >= 0 && sinceLanding > 0.08f)
		StartStep(farthest, StanceSpot(farthest), tuning.stepTimeMax, true);
}

void ActiveBalance::MoveFeet(float dt)
{
	for (int i = 0; i < 2; ++i)
	{
		Foot& foot = feet[i];
		const glm::vec3 before = foot.position;

		if (foot.planted)
		{
			foot.standing += dt;
			// Settles flat after it came down.
			foot.rotation = glm::slerp(foot.rotation, glm::angleAxis(TurnBetween(restFoot[i], foot.rotation).y, Up) * restFoot[i], 1.0f - std::exp(-15.0f * dt));
			foot.velocity = glm::vec3(0.0f);
			continue;
		}

		foot.time += dt;
		const float t = glm::clamp(foot.time / foot.duration, 0.0f, 1.0f);

		// Until it is most of the way there it still follows the body.
		if (t < 0.7f)
		{
			foot.light = foot.light && outside <= tuning.stepMargin;
			const glm::vec3 wanted = !foot.light && (outside > tuning.stepMargin || glm::length(velocity) > 0.5f)
				? LandingSpot(i, foot.duration - foot.time) : StanceSpot(i);
			foot.to += (wanted - foot.to) * (1.0f - std::exp(-12.0f * dt));

			// Something in the way stops the foot in front of it.
			const glm::vec3 low = foot.position + Up * 0.05f;
			const glm::vec3 ahead = foot.to - foot.position;
			const float distance = glm::length(MathHelper::XZ(ahead));
			if (distance > 0.02f)
			{
				const glm::vec3 way = MathHelper::XZ(ahead) / distance;
				const auto block = Physics::LineTrace(low, low + way * (distance + 0.12f), BodyType::World);
				if (block.hasHit && std::abs(block.normal.y) < 0.5f)
				{
					const Ground step = GroundUnder(block.position + way * 0.1f);
					if (!step.found || step.y > groundY + tuning.stepHeight)
						foot.to = foot.position + way * std::max(0.0f, glm::distance(low, block.position) - 0.14f);
				}
			}
		}

		const Ground ground = GroundUnder(foot.to);
		if (ground.found)
			foot.to.y = ground.y + footHeight + clearance;

		const float gone = Smooth(t);
		foot.position = glm::mix(foot.from, foot.to, gone);
		foot.position.y += std::sin(t * glm::pi<float>()) * foot.lift;

		// The heel leaves the ground first and lands first when it steps ahead.
		const glm::vec3 stride = MathHelper::XZ(foot.to - foot.from);
		const float ahead = glm::clamp(glm::dot(stride, forward) / 0.5f, -1.0f, 1.0f);
		const float pitch = std::sin(t * 2.0f * glm::pi<float>()) * 0.35f * ahead;
		foot.rotation = glm::angleAxis(pitch, right * -1.0f) * glm::slerp(foot.fromRotation, FlatFoot(i), gone);
		foot.velocity = dt > 0.0f ? (foot.position - before) / dt : glm::vec3(0.0f);

		if (t >= 1.0f)
		{
			foot.planted = true;
			foot.standing = 0.0f;
			foot.velocity = glm::vec3(0.0f);
			noGround = !ground.found;
			sinceLanding = 0.0f;
			landed += foot.light || walksOn ? 0 : 1;
			foot.light = false;
		}
	}
	sinceLanding += dt;
}

void ActiveBalance::HoldUp(float dt, const std::vector<ReactionPart>& parts, const glm::vec3& walk, float strength)
{
	const bool standing = (feet[0].planted || feet[1].planted) && !noGround;
	const glm::vec3 hips = FromPhysics(pelvis->GetPosition());

	if (standing)
	{
		// Across the ground: pushed away from the spot the feet press on. That spot can be anywhere under them, and is put
		// beyond the capture point to bring it back.
		thread_local std::vector<glm::vec2> points;
		SupportPoints(points, -1, true);
		glm::vec2 middle(0.0f);   // where it wants to stand: over the good leg, when one is hurt
		for (const glm::vec2& point : points)
			middle += point / static_cast<float>(points.size());
		SupportPoints(points);    // to get there it has to press on the other one
		for (glm::vec2& point : points)
			point = middle + (point - middle) * glm::mix(0.4f, 1.0f, strength);

		const glm::vec2 wanted = Flat(capture) + (Flat(capture) - middle) * tuning.steer;
		const glm::vec2 pressed = ClosestInHull(points, wanted);
		glm::vec2 change = (Flat(centre) - pressed) * (pendulum * pendulum * dt);
		// The strides of a walk speed it up and slow it down alike.
		if (going > 0.0f)
			change -= Flat(walk) * (glm::dot(change, Flat(walk)) / glm::dot(walk, walk) * going);
		change -= Flat(velocity - walk) * (1.0f - std::exp(-(tuning.stayUpright * strength + tuning.keepPace * going) * dt));

		// Hit on the move the feet may be late: the body waits for them.
		if (holdsOut)
		{
			const int near = glm::distance(Flat(feet[0].position), Flat(hips)) < glm::distance(Flat(feet[1].position), Flat(hips)) ? 0 : 1;
			const glm::vec2 away = Flat(hips) - Flat(feet[near].position);
			const float far = glm::length(away) / restPelvisHeight;
			const float leaving = far > 0.01f ? glm::dot(Flat(velocity) + change, glm::normalize(away)) : 0.0f;
			if (leaving > 0.0f)
				change -= glm::normalize(away) * (leaving * glm::smoothstep(0.45f, 0.7f, far) * (1.0f - std::exp(-25.0f * dt)));
		}

		// Up: the legs carry the weight as far as they reach and as well as they still can.
		float lowest = restPelvisHeight;
		for (const Foot& foot : feet)
		{
			// The hips go down for a wide step already while the foot is on its way.
			const float away = glm::distance(Flat(hips), Flat(foot.planted ? foot.position : foot.to)) - 0.08f;
			const float reach = legLength * (foot.planted ? 1.04f : 0.985f);
			lowest = std::min(lowest, std::sqrt(std::max(0.05f, reach * reach - away * away)) + footHeight + (restPelvisHeight - legLength - footHeight));
		}
		// What the legs on the ground can carry together; two that are hurt do not keep it up.
		float carried = 0.0f, onHurt = 0.0f;
		for (int i = 0; i < 2; ++i)
		{
			if (feet[i].planted)
				carried += Carries(i);
			if (feet[i].planted && !feet[1 - i].planted)
				onHurt = LegHurt(i);
		}
		carried = glm::clamp(carried * 1.5f, holdsOut ? tuning.legHoldOut : 0.0f, 1.0f);

		const float animated = PositionOf(model, rig.pelvis).y;
		const float least = crouched ? std::min(animated, restPelvisHeight * tuning.lowestHips) : restPelvisHeight * tuning.lowestHips;
		const float give = 1.0f - std::min({ Tension(parts, rig.thighL), Tension(parts, rig.calfL), Tension(parts, rig.thighR), Tension(parts, rig.calfR) });
		const float height = groundY + clearance + std::max(std::min(lowest, animated), least)
			* (1.0f - tuning.kneeBend * alarm - tuning.weakKneeBend * (1.0f - strength) - tuning.hitKneeGive * give - tuning.legHurtSink * onHurt);

		float vertical = 0.0f;
		for (const ReactionPart& part : parts)
		{
			if (!part.leg && part.powered)
			{
				const Body* body = mesh->FindHitboxByName(part.bone.str());
				vertical += Physics::BodyMass(body) * body->GetLinearVelocity().GetY();
			}
		}
		vertical /= upperMass;
		const float lifted = SpringSpeed(vertical, height - hips.y, tuning.legStiffness, dt) - vertical + Gravity * dt;
		const float up = glm::clamp(lifted, 0.0f, tuning.legForce * glm::mix(0.5f, 1.0f, strength) * carried * Gravity * dt);

		// Partly on the whole body at once, partly on the hips alone: what sits on them lags behind and swings.
		for (const ReactionPart& part : parts)
		{
			if (part.leg || !part.powered) continue;
			Body* body = mesh->FindHitboxByName(part.bone.str());
			glm::vec2 share = change * (1.0f - tuning.hipShare);
			if (body == pelvis)
				share += change * (tuning.hipShare * upperMass / Physics::BodyMass(body));
			ChangeVelocity(body, glm::vec3(share.x, up, share.y));
		}
	}

	// Upright: the hips turn back to the animation's posture, bent forward at speed, as hard as the footing allows.
	const glm::vec3 thrown = velocity - pace * going;
	const float ahead = glm::dot(thrown, forward), sideways = glm::dot(thrown, right);
	const float bend = glm::clamp(std::abs(ahead) * tuning.bendPerSpeed, 0.0f, 0.35f);
	// Over the good leg, and off the hurt one.
	const float lean = glm::clamp(sideways * tuning.bendPerSpeed * 0.7f, -0.25f, 0.25f) + 0.12f * (LegHurt(0) - LegHurt(1));
	const glm::quat tilt = glm::angleAxis(bend, right * -1.0f) * glm::angleAxis(lean, forward);

	const float grip = (standing ? 1.0f : 0.15f) * glm::mix(tuning.weakUpright, 1.0f, strength);
	const auto turn = [&](Body* body, const hashed_string& bone, float stiffness, float limit)
	{
		const glm::vec3 speed = FromPhysics(body->GetAngularVelocity());
		const glm::vec3 off = TurnBetween(FromPhysics(body->GetRotation()), tilt * meshRotation * RotationOf(model, bone));
		const glm::vec3 change = SpringSpeed(speed, off, stiffness, dt) - speed;
		Physics::SetAngularVelocity(body, speed + Limited(change, limit * grip * dt));
	};
	// What was hit is not held: it turns with the bullet until its strength is back.
	const float hipTension = Tension(parts, rig.pelvis), chestTension = Tension(parts, rig.spineUpper);
	turn(pelvis, rig.pelvis, tuning.uprightStiffness * glm::mix(0.4f, 1.0f, hipTension), tuning.uprightTurn * hipTension);
	turn(chest, rig.spineUpper, tuning.uprightStiffness * 0.6f * glm::mix(0.4f, 1.0f, chestTension), tuning.uprightTurn * 0.4f * chestTension * chestTension);
}

void ActiveBalance::RollFeet()
{
	for (int i = 0; i < 2; ++i)
	{
		Foot& foot = feet[i];
		foot.rolled = foot.position;
		foot.rolledRotation = foot.rotation;
		if (!foot.planted)
			continue;

		if (LegHurt(i) > 0.05f)
		{
			const glm::vec3 ahead = MathHelper::XZ(foot.rotation * glm::inverse(restFoot[i]) * glm::vec3(0.0f, 0.0f, 1.0f));
			if (glm::length(ahead) > 0.01f)
			{
				const glm::vec3 toe = glm::normalize(ahead);
				const glm::vec3 ball = foot.position + toe * 0.14f - Up * footHeight;
				const float up = tuning.legHurtHeel * LegHurt(i) * glm::smoothstep(0.0f, 0.15f, foot.standing);
				const glm::quat raised = glm::angleAxis(up, glm::cross(Up, toe));
				foot.rolled = ball + raised * (foot.position - ball);
				foot.rolledRotation = raised * foot.rotation;
			}
		}

		const Body* thigh = mesh->FindHitboxByName((i == 0 ? rig.thighL : rig.thighR).str());
		const glm::vec3 hip = FromPhysics(thigh->GetPosition());
		const float reach = legLength * 0.985f;
		const glm::vec3 away = MathHelper::XZ(hip - foot.position);
		if (glm::distance(hip, foot.position) <= reach || glm::length(away) < 0.05f)
			continue;

		// Over the part of the sole that lies toward the hip: the ball going forward, the heel back, an edge sideways.
		const glm::vec3 way = glm::normalize(away);
		thread_local std::vector<glm::vec2> sole;
		SupportPoints(sole, i);
		glm::vec2 furthest(-1e9f, 1e9f);
		for (const glm::vec2& point : sole)
			furthest = glm::vec2(std::max(furthest.x, glm::dot(point - Flat(foot.position), Flat(way))), 0.0f);
		const glm::vec3 edge = foot.position + way * furthest.x - Up * footHeight;
		const glm::vec3 axis = glm::cross(Up, way);

		// The smallest angle at which the leg reaches; as far as it goes when none does.
		float low = 0.0f, high = glm::radians(60.0f);
		for (int i = 0; i < 8; ++i)
		{
			const float angle = 0.5f * (low + high);
			const glm::vec3 ankle = edge + glm::angleAxis(angle, axis) * (foot.position - edge);
			(glm::distance(hip, ankle) <= reach ? high : low) = angle;
		}
		const glm::quat roll = glm::angleAxis(high, axis);
		foot.rolled = edge + roll * (foot.position - edge);
		foot.rolledRotation = roll * foot.rotation;
	}
}

void ActiveBalance::HoldFeet(float dt)
{
	for (int i = 0; i < 2; ++i)
	{
		Body* body = mesh->FindHitboxByName((i == 0 ? rig.footL : rig.footR).str());
		const float rate = std::min(0.8f / std::max(dt, 0.001f), 40.0f);
		Physics::SetLinearVelocity(body, feet[i].velocity + Limited((feet[i].rolled - FromPhysics(body->GetPosition())) * rate, 6.0f));
		Physics::SetAngularVelocity(body, Limited(TurnBetween(FromPhysics(body->GetRotation()), feet[i].rolledRotation) * rate, 15.0f));
	}
}

void ActiveBalance::ReachOut(float dt, AnimationPose& pose, const ShotReaction& shot)
{
	const glm::vec3 thrown = velocity - pace * going;
	const float speed = glm::length(thrown);
	const float wanted = blendingOut ? 0.0f : glm::clamp(std::max(trouble / 0.3f, (speed - 0.4f) / 1.8f), 0.0f, 1.0f);
	alarm += (wanted - alarm) * (1.0f - std::exp(-(wanted > alarm ? 9.0f : 2.5f) * dt));
	if (alarm < 0.01f)
		return;

	const glm::vec3 way = speed > 0.1f ? thrown / speed : glm::vec3(0.0f);
	const float ahead = glm::dot(way, forward), sideways = glm::dot(way, right);
	windmill += dt * 7.5f * alarm * (ahead > 0.3f ? -1.0f : 1.0f);

	// The arms hang on the chest as it is, not as the animation has it: bent over, they still reach where the body goes.
	rotations.clear();
	const glm::quat toModel = RotationOf(model, rig.spineUpper) * glm::inverse(FromPhysics(chest->GetRotation()));
	for (int i = 0; i < 2; ++i)
	{
		const float side = i == 0 ? -1.0f : 1.0f;
		const hashed_string& upper = i == 0 ? rig.upperArmL : rig.upperArmR;
		const hashed_string& lower = i == 0 ? rig.lowerArmL : rig.lowerArmR;
		const hashed_string& hand = i == 0 ? rig.handL : rig.handR;

		// Out to the sides; ahead when it goes forward (the ground is coming) and when it goes back (against the fall). Going
		// sideways the arm on the far side goes up, the near one reaches down.
		const float phase = windmill + (i == 0 ? 0.0f : 2.2f);
		float out = 0.9f;
		float front = 0.25f + 0.5f * std::abs(ahead) + 0.35f * std::cos(phase);
		float height = -0.15f + 0.3f * std::max(0.0f, -ahead) - 0.45f * sideways * side + 0.35f * std::sin(phase);
		const glm::vec3 reach = glm::normalize(right * (side * out) + forward * front + Up * height);
		const glm::vec3 bent = glm::normalize(reach + forward * 0.45f + Up * 0.15f);

		const float weight = alarm * (1.0f - 0.85f * shot.ArmBusy(i)) * ((i == 0 ? rig.handL : rig.handR) == rig.weaponHand ? tuning.weaponArmReach : tuning.armReach);
		const auto swing = [&](const hashed_string& from, const hashed_string& to, const glm::vec3& direction)
		{
			const glm::vec3 bone = PositionOf(model, to) - PositionOf(model, from);
			if (glm::length(bone) < 0.001f) return;
			const glm::quat turn = glm::rotation(glm::normalize(bone), glm::normalize(toModel * direction));
			rotations[from] = glm::slerp(Identity, turn, weight) * RotationOf(model, from);
		};
		swing(upper, lower, reach);
		swing(lower, hand, bent);
	}

	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), pose, rotations, {}, hashed_string(), glm::mat4(1.0f));
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), pose, model);
}

// A trunk that is thrown about does not take the hands and the head with it: the arms reach, from the shoulders as they are,
// for where the hands should be, and the neck turns the head back. A hand on a wound goes with the body.
void ActiveBalance::HoldInPlace(const std::vector<ReactionPart>& parts, const AnimationPose& pose, ShotReaction& shot)
{
	const glm::mat4 toModel = glm::inverse(mesh->GetWorldMatrix());
	const glm::quat toModelTurn = glm::inverse(meshRotation);

	AnimationPose::BoneTRS hips = AnimationPose::DecomposeBone(model[rig.pelvis]);
	hips.translation = glm::vec3(toModel * glm::vec4(FromPhysics(pelvis->GetPosition()), 1.0f));
	hips.rotation = toModelTurn * FromPhysics(pelvis->GetRotation());

	rotations.clear();
	for (const hashed_string* bone : { &rig.spineLower, &rig.spineUpper })
	{
		if (const Body* body = mesh->IsHitboxActive(*bone) ? mesh->FindHitboxByName(bone->str()) : nullptr)
			rotations[*bone] = toModelTurn * FromPhysics(body->GetRotation());
	}

	const glm::quat trunk = rotations[rig.spineUpper] * glm::inverse(RotationOf(model, rig.spineUpper));
	const float headHeld = tuning.headHold * Tension(parts, rig.neck) * Tension(parts, rig.head);
	const glm::quat neckNow = RotationOf(model, rig.neck), headNow = RotationOf(model, rig.head);
	rotations[rig.neck] = glm::slerp(trunk * neckNow, neckNow, headHeld * 0.5f);
	rotations[rig.head] = glm::slerp(trunk * headNow, headNow, headHeld);

	heldPose = pose;
	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), heldPose, rotations, {}, rig.pelvis, AnimationPose::ComposeBone(hips));
	for (int i = 0; i < 2; ++i)
	{
		const float arm = Tension(parts, i == 0 ? rig.upperArmL : rig.upperArmR) * Tension(parts, i == 0 ? rig.lowerArmL : rig.lowerArmR);
		const bool aims = shot.aiming && (i == 0 ? rig.handL : rig.handR) == rig.weaponHand;
		// Arms that fight for balance swing with the body.
		const float weight = arm * (aims ? 1.0f : tuning.handsHold * (1.0f - shot.ArmBusy(i))) * (1.0f - (aims ? tuning.weaponArmReach : 1.0f) * alarm);
		shot.HoldArm(i, model, weight, aims ? 0.2f : 0.45f, heldPose);
	}
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), heldPose, heldModel);
}

void ActiveBalance::DriveMuscles(const std::vector<ReactionPart>& parts, const AnimationPose& pose, float strength)
{
	// The legs: from the hips as they are to the feet as they are put.
	const glm::mat4 toModel = glm::inverse(mesh->GetWorldMatrix());
	const glm::quat toModelTurn = glm::inverse(meshRotation);
	legPose = pose;
	AnimationPose::BoneTRS hips = AnimationPose::DecomposeBone(model[rig.pelvis]);
	hips.translation = glm::vec3(toModel * glm::vec4(FromPhysics(pelvis->GetPosition()), 1.0f));
	hips.rotation = toModelTurn * FromPhysics(pelvis->GetRotation());
	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), legPose, {}, {}, rig.pelvis, AnimationPose::ComposeBone(hips));
	for (int i = 0; i < 2; ++i)
	{
		const glm::quat turn = toModelTurn * feet[i].rolledRotation;
		AnimationPose::ApplyTwoBoneIKInPlace(mesh->GetRootNode(), legPose, i == 0 ? rig.thighL : rig.thighR, i == 0 ? rig.calfL : rig.calfR,
			i == 0 ? rig.footL : rig.footR, glm::vec3(toModel * glm::vec4(feet[i].rolled, 1.0f)), 1.0f, &turn);
	}
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), legPose, legModel);

	for (const ReactionPart& part : parts)
	{
		if (!part.powered || part.parent < 0) continue;

		// The trunk goes back to the posture itself; what hangs on it to where it belongs from the trunk as it is.
		const bool trunk = part.bone == rig.spineLower || part.bone == rig.spineUpper;
		const auto& from = part.leg ? legModel : trunk ? model : heldModel;
		const glm::quat target = glm::inverse(RotationOf(from, parts[part.parent].bone)) * RotationOf(from, part.bone);
		const float tension = part.Strength(tuning);
		if (!part.leg)
			Physics::SetAngularDamping(mesh->FindHitboxByName(part.bone.str()), glm::mix(tuning.hitLooseDamping, Physics::HitBoxAngularDamping, tension));
		if (part.leg)
			mesh->SetHitboxMotor(part.bone, target, part.torque, 20.0f);
		else
			mesh->SetHitboxMotor(part.bone, target, part.torque * tuning.muscleTension * tension * glm::mix(0.6f, 1.0f, strength),
				part.softness * glm::mix(0.35f, 1.0f, tension));
	}
}

void ActiveBalance::ReadPose(const std::vector<ReactionPart>& parts, AnimationPose& pose)
{
	const glm::mat4 toModel = glm::inverse(mesh->GetWorldMatrix());
	const glm::quat toModelTurn = glm::inverse(meshRotation);

	rotations.clear();
	glm::mat4 hips(1.0f);
	for (const ReactionPart& part : parts)
	{
		if (!part.powered) continue;
		const Body* body = mesh->FindHitboxByName(part.bone.str());
		const glm::quat turn = toModelTurn * FromPhysics(body->GetRotation());
		if (body == pelvis)
		{
			AnimationPose::BoneTRS transform = AnimationPose::DecomposeBone(model[rig.pelvis]);
			transform.translation = glm::vec3(toModel * glm::vec4(FromPhysics(body->GetPosition()), 1.0f));
			transform.rotation = turn;
			hips = AnimationPose::ComposeBone(transform);
		}
		else
			rotations[part.bone] = turn;
	}

	weaponDisturbance = Identity;
	if (auto hand = rotations.find(rig.weaponHand); hand != rotations.end())
		weaponDisturbance = glm::slerp(Identity, meshRotation * hand->second * glm::inverse(meshRotation * RotationOf(model, rig.weaponHand)),
			tuning.aimDisturbanceScale * blend);

	AnimationPose simulated = pose;
	AnimationPose::SetModelRotationsInPlace(mesh->GetRootNode(), simulated, rotations, {}, rig.pelvis, hips);

	// What the joints give is taken up by the knees: the feet are drawn exactly where they are held.
	for (int i = 0; i < 2; ++i)
	{
		const glm::quat turn = toModelTurn * feet[i].rolledRotation;
		AnimationPose::ApplyTwoBoneIKInPlace(mesh->GetRootNode(), simulated, i == 0 ? rig.thighL : rig.thighR, i == 0 ? rig.calfL : rig.calfR,
			i == 0 ? rig.footL : rig.footR, glm::vec3(toModel * glm::vec4(feet[i].rolled, 1.0f)), 1.0f, &turn);
	}

	if (blend >= 1.0f)
		pose = simulated;
	else
		AnimationPose::LerpInPlace(pose, simulated, Smooth(blend));
}

ActiveBalance::Result ActiveBalance::Update(float dt, std::vector<ReactionPart>& parts, AnimationPose& pose,
	const glm::vec3& wantedWalk, float strength, ShotReaction& shot)
{
	AnimationPose::GetModelSpaceTransforms(mesh->GetRootNode(), pose, model);
	const AnimationPose animated = pose;
	const std::unordered_map<hashed_string, glm::mat4> animatedModel = model;
	meshRotation = MathHelper::DecomposeMatrix(mesh->GetWorldMatrix()).RotationQuaternion;
	forward = glm::normalize(MathHelper::XZ(MathHelper::GetForwardVector(mesh->Rotation)));
	right = glm::normalize(MathHelper::XZ(MathHelper::GetRightVector(mesh->Rotation)));

	// Nobody stops or turns round at once with that weight.
	if (begun)
		pace = wantedWalk;
	begun = false;
	pace += Limited(wantedWalk - pace, tuning.paceChange * dt);
	const glm::vec3 walk = pace;

	upperMass = 0.0f;
	centre = velocity = glm::vec3(0.0f);
	for (ReactionPart& part : parts)
	{
		if (!part.powered) continue;
		const Body* body = mesh->IsHitboxActive(part.bone) ? mesh->FindHitboxByName(part.bone.str()) : nullptr;
		if (body == nullptr)
		{
			part.powered = false;   // gone, a severed part
			if (part.leg || part.bone == rig.pelvis || part.bone == rig.spineUpper)
				return Result::Falling;
			continue;
		}
		part.sinceHit += dt;
		if (part.leg) continue;

		const float mass = Physics::BodyMass(body);
		upperMass += mass;
		centre += mass * FromPhysics(body->GetCenterOfMassPosition());
		velocity += mass * FromPhysics(body->GetLinearVelocity());
	}
	centre /= upperMass;
	velocity = MathHelper::XZ(velocity / upperMass);
	pendulum = std::sqrt(Gravity / (crouched ? glm::clamp(PositionOf(model, rig.pelvis).y, 0.4f * restPelvisHeight, restPelvisHeight) : restPelvisHeight));
	capture = centre + (velocity - walk) / pendulum;

	float under = 0.0f, count = 0.0f;
	for (const Foot& foot : feet)
	{
		if (foot.planted)
		{
			under += foot.position.y - footHeight - clearance;
			count += 1.0f;
		}
	}
	for (Foot& foot : feet)
		foot.sinceHurt += dt;
	if (count > 0.0f)
		groundY += (under / count - groundY) * (1.0f - std::exp(-12.0f * dt));

	thread_local std::vector<glm::vec2> support;
	SupportPoints(support);
	outside = support.empty() ? 0.0f : glm::distance(ClosestInHull(support, Flat(capture)), Flat(capture));

	// Somebody who walks is always on the way to the next foot: only what differs from the walk is trouble.
	const bool walks = glm::length(walk) > 0.3f;
	const float beside = glm::length(velocity - walk);
	going = glm::smoothstep(0.2f, 0.7f, glm::length(walk)) * (1.0f - glm::smoothstep(1.2f, 2.2f, beside));
	trouble = glm::mix(outside, std::max(0.0f, beside / pendulum - 0.12f), going);
	walksOn = walks && beside < std::max(0.4f, 0.35f * glm::length(walk)) && trouble < 0.25f;

	if (dt > 0.0f)
	{
		ChooseStep(strength);
		MoveFeet(dt);
		RollFeet();
		ReachOut(dt, pose, shot);
		HoldInPlace(parts, pose, shot);
		DriveMuscles(parts, pose, strength);
		HoldUp(dt, parts, walk, strength);
		HoldFeet(dt);
	}

	const glm::vec3 hips = FromPhysics(pelvis->GetPosition());

	// Down: no ground, the hips too low, the trunk tipped over, or the body too far from any foot to be caught.
	const glm::vec3 trunk = FromPhysics(chest->GetPosition()) - hips;
	const glm::vec3 posture = PositionOf(model, rig.spineUpper) - PositionOf(model, rig.pelvis);
	const float meant = std::acos(glm::clamp(posture.y / std::max(0.01f, glm::length(posture)), -1.0f, 1.0f));
	const float tipped = std::acos(glm::clamp(trunk.y / std::max(0.01f, glm::length(trunk)), -1.0f, 1.0f));
	float nearest = 1e9f;
	for (const Foot& foot : feet)
	{
		// A foot on its way counts from where the hips are when it comes down.
		const float left = foot.planted ? 0.0f : std::max(0.0f, foot.duration - foot.time);
		nearest = std::min(nearest, glm::distance(Flat(foot.planted ? foot.position : foot.to), Flat(hips) + Flat(velocity) * left));
	}
	const float lowest = restPelvisHeight * tuning.giveUpHeight;
	const float tooLow = crouched ? std::min(lowest, PositionOf(animatedModel, rig.pelvis).y * tuning.giveUpCrouched) : lowest;
	gaveUp = noGround ? "no ground under the foot" : hips.y - groundY < tooLow ? "the hips are too low"
		: tipped - 0.6f * meant > glm::radians(tuning.giveUpTilt) ? "the trunk tips over" : nearest > restPelvisHeight * tuning.giveUpReach * (holdsOut ? 1.3f : 1.0f) ? "no foot gets under the body" : "";
	if (*gaveUp != 0)
		return Result::Falling;

	// Caught: standing still over both feet, or walking on.
	bool stance = feet[0].planted && feet[1].planted;
	for (int i = 0; i < 2; ++i)
		stance = stance && glm::distance(Flat(StanceSpot(i)), Flat(feet[i].position)) < tuning.stanceError * 1.3f;
	bool strong = true;   // again, after a hit
	bool catches = false;
	for (const ReactionPart& part : parts)
		strong = strong && (!part.powered || part.Strength(tuning) > 0.95f);
	for (const Foot& foot : feet)
		catches = catches || !foot.planted && !foot.light;
	staggers = walks ? beside > 1.1f + 0.2f * glm::length(walk)
		: catches && outside > (crouched ? tuning.crouchedStagger : pushed ? tuning.stepMargin : tuning.shotStagger);
	caughtTime = (walks ? trouble < 0.25f : outside <= tuning.stepMargin) ? caughtTime + dt : 0.0f;

	const bool calm = strong && (walks ? walksOn : outside <= 0.0f && glm::length(velocity) < 0.3f && stance);
	calmTime = calm ? calmTime + dt : 0.0f;
	if (calmTime > 0.12f && Limps() < 0.05f)
		blendingOut = true;
	else if (pushed ? outside > tuning.stepMargin && !walksOn : staggers)
		blendingOut = false;   // (after a bullet it does not go back and forth for a small step)
	blend = glm::clamp(blend + (blendingOut ? -dt : dt) / tuning.recoverBlend, 0.0f, 1.0f);

	// The capsule goes with the body, and closes what is between them.
	const glm::vec3 drawn = glm::vec3(mesh->GetWorldMatrix() * glm::vec4(PositionOf(animatedModel, rig.pelvis), 1.0f));
	ownerVelocity = velocity + Limited(MathHelper::XZ(hips - drawn) * 8.0f, 3.0f);

	pose = animated;
	model = animatedModel;
	if (blend <= 0.0f)
	{
		weaponDisturbance = Identity;
		return Result::Recovered;
	}
	ReadPose(parts, pose);

	if (BodyReaction::DebugDraw)
	{
		const glm::vec3 floor(0.0f, groundY + 0.02f, 0.0f);
		::DebugDraw::Point(MathHelper::XZ(centre) + floor, 0.04f, 0.02f, DebugColor::White);
		::DebugDraw::Point(MathHelper::XZ(capture) + floor, 0.05f, 0.02f, outside > 0.0f ? DebugColor::Red : DebugColor::Green);
		for (const Foot& foot : feet)
			::DebugDraw::Point(foot.planted ? foot.position : foot.to, 0.05f, 0.02f, foot.planted ? DebugColor::Cyan : DebugColor::Yellow);
	}
	return Result::Balancing;
}
