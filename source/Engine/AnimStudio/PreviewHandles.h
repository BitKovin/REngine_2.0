#pragma once

#include <string>
#include <vector>

#include "../glm.h"
#include "../SkeletalMesh.hpp"
#include "AnimModel.h"
#include "JointLimits.h"
#include "PreviewOverlay.h"
#include "PreviewScene.h"

// Hitboxes, joint limits and the handles that edit them: how they look, what the mouse is on and what a drag changes.

namespace AnimStudio
{
	// One tool at a time has its handles in the picture.
	enum class Tool { Size, Move, Turn, Limits };

	// A part as it stands in the scene.
	struct PartView
	{
		HitboxData data;
		RigidTransform bone;          // where the part's body is
		bool hasJoint = false;
		glm::quat restRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);   // how the bone would be turned with the joint at rest

		glm::vec3 Centre() const;
		glm::quat Rotation() const;
		std::vector<glm::vec3> Corners() const;
	};

	// The joint with the bodies where they are: the frame of its limits, how it is drawn and what it reads now.
	struct JointView
	{
		JointKind kind = JointKind::Ball;
		glm::vec3 pivot = glm::vec3(0.0f);
		glm::quat frame = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);   // X twist axis, at zero twist and swing
		SwingTwist now;
		glm::vec3 limbNow = glm::vec3(0.0f);   // the way the limb points now
		glm::vec3 limb = glm::vec3(0.0f);      // the way it points at zero twist and swing, in the frame
		glm::vec3 zero = glm::vec3(0.0f);      // in the frame, across the twist axis: where the twist is counted from
		bool bends = false;                    // the twist axis is across the limb, so twisting bends it
		float length = 0.0f;                   // how large the limits are drawn
	};

	JointView ViewJoint(const PartView& part);

	struct PartHandle
	{
		std::string name;
		std::vector<glm::vec2> path;   // one point for a dot, more for an arrow or a ring
		glm::vec2 grip = glm::vec2(0.0f);   // where to take it
		glm::vec4 color = Paint::Light;
	};

	std::vector<PartHandle> HandlesOf(const PartView& part, Tool tool, const PreviewCamera& camera);

	// The handle under a pixel, or nothing.
	std::string HandleAt(const std::vector<PartHandle>& handles, const glm::vec2& pixel);

	// The hitbox as dragging a handle from one pixel to another leaves it. False for a handle the part does not have.
	bool DragHandle(const PartView& part, const std::string& handle, const PreviewCamera& camera,
		const glm::vec2& from, const glm::vec2& to, HitboxData& result);

	// What a handle stands for in words: "24 cm", "Swing 70°". `before` is the hitbox before the drag.
	std::string HandleValue(const HitboxData& before, const PartView& part, const std::string& handle);

	enum class BoxLook { Calm, Back, Hovered, Selected };

	// `seen` is how much of the box is not behind other parts.
	void DrawBox(PreviewOverlay& overlay, const PreviewCamera& camera, const PartView& part, BoxLook look, float seen);
	void DrawLimits(PreviewOverlay& overlay, const PreviewCamera& camera, const PartView& part);
	void DrawHandles(PreviewOverlay& overlay, const PartView& part, Tool tool, const std::vector<PartHandle>& handles, const std::string& hovered);
}
