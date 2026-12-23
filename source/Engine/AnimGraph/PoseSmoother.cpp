#include "PoseSmoother.h"

#include <algorithm>
#include <cmath>

#include "AnimNode.h"

namespace
{
	// The turn that takes `from` to `to`, as a rotation vector, the short way round.
	glm::vec3 TurnBetween(const glm::quat& from, const glm::quat& to)
	{
		glm::quat q = to * glm::inverse(from);
		if (q.w < 0.0f) q = -q;
		const glm::vec3 axis(q.x, q.y, q.z);
		const float length = glm::length(axis);
		return length < 1e-7f ? glm::vec3(0.0f) : axis / length * (2.0f * std::atan2(length, q.w));
	}

	glm::quat FromTurn(const glm::vec3& turn)
	{
		const float angle = glm::length(turn);
		return angle < 1e-7f ? glm::quat(1.0f, 0.0f, 0.0f, 0.0f) : glm::angleAxis(angle, turn / angle);
	}
}

void PoseSmoother::Start(float blendTime, const std::vector<float>* boneSpeeds)
{
	if (last.empty()) return;   // nothing was shown yet: the new pose appears at once

	if (blendTime <= 0.0f)
	{
		step = Step::Idle;
		return;
	}

	seconds = longest = blendTime;
	speeds.clear();
	if (boneSpeeds && boneSpeeds->size() == last.size())
	{
		speeds = *boneSpeeds;
		for (float& speed : speeds)
		{
			speed = std::clamp(speed, 0.1f, 10.0f);
			longest = std::max(longest, blendTime / speed);
		}
	}

	time = 0.0f;
	step = Step::Switched;
}

Pose PoseSmoother::Apply(Pose pose, const AnimFrame& frame)
{
	if (frame.restarted || last.size() != pose.local.size() || kind != pose.kind)
	{
		kind = pose.kind;
		last.clear();
		before.clear();
		step = Step::Idle;
	}

	// While time stands still, nothing goes on and nothing is learnt about speeds.
	if (frame.deltaTime <= 1e-6f && last.empty() == false && step == Step::Idle)
	{
		last = pose.local;
		return pose;
	}

	if (step == Step::Switched) ContinueOldMotion(pose, frame.deltaTime);
	else if (step != Step::Idle) CloseGap(pose, frame.deltaTime);

	before.swap(last);
	last = pose.local;
	lastDelta = frame.deltaTime;
	return pose;
}

// The first frame after the switch: the old motion goes on for one more frame, and the gap to the new pose is taken.
void PoseSmoother::ContinueOldMotion(Pose& pose, float dt)
{
	firstNew = pose.local;
	gaps.assign(pose.local.size(), Gap{});
	const bool moved = before.size() == last.size() && lastDelta > 1e-6f;

	for (size_t i = 0; i < gaps.size(); ++i)
	{
		Gap& gap = gaps[i];
		if (moved)
		{
			gap.turnSpeed = TurnBetween(before[i].rotation, last[i].rotation) / lastDelta;
			gap.moveSpeed = (last[i].position - before[i].position) / lastDelta;
		}

		const BoneTransform goesOn{ last[i].position + gap.moveSpeed * dt, glm::normalize(FromTurn(gap.turnSpeed * dt) * last[i].rotation), last[i].scale };
		gap.turn = TurnBetween(pose.local[i].rotation, goesOn.rotation);
		gap.move = goesOn.position - pose.local[i].position;
		gap.grow = goesOn.scale - pose.local[i].scale;
		pose.local[i] = goesOn;
	}

	step = Step::FirstBlend;
}

void PoseSmoother::CloseGap(Pose& pose, float dt)
{
	if (dt <= 1e-6f)
	{
		pose.local = last;
		return;
	}

	if (step == Step::FirstBlend)
	{
		// Now the new pose's own speed is known. Only the difference is carried over: a bone that moves the same in both
		// poses is left alone.
		for (size_t i = 0; i < gaps.size(); ++i)
		{
			gaps[i].turnSpeed -= TurnBetween(firstNew[i].rotation, pose.local[i].rotation) / dt;
			gaps[i].moveSpeed -= (pose.local[i].position - firstNew[i].position) / dt;
		}
		step = Step::Blending;
	}

	time += dt;
	if (time >= longest)
	{
		step = Step::Idle;
		return;
	}

	for (size_t i = 0; i < gaps.size(); ++i)
	{
		const float own = speeds.empty() ? seconds : seconds / speeds[i];
		if (time >= own) continue;

		const float stiffness = 6.6f / own;   // about 1 % of the gap is left at the end; the fade takes that away
		const float fade = std::exp(-stiffness * time) * (1.0f - glm::smoothstep(0.6f * own, own, time));
		const Gap& gap = gaps[i];
		BoneTransform& bone = pose.local[i];
		bone.rotation = glm::normalize(FromTurn((gap.turn + (gap.turnSpeed + stiffness * gap.turn) * time) * fade) * bone.rotation);
		bone.position += (gap.move + (gap.moveSpeed + stiffness * gap.move) * time) * fade;
		bone.scale += gap.grow * (1.0f + stiffness * time) * fade;
	}
}
