#pragma once

#include <memory>
#include <string>
#include <vector>

#include "../glm.h"
#include "../skinned_model.hpp"
#include "../model_animator.hpp"

// A model as the body and clip tools see it: its skeleton in the rest pose, its skinned vertices, what each bone is,
// and its clips sampled into world transforms of the bones. Model space is that of the mesh: metres, Y up.

namespace AnimStudio
{
	// What a bone is, read from its name (the Unreal and Mixamo naming). Other = not known.
	enum class BoneRole
	{
		Hips, Spine, Neck, Head, Clavicle, UpperArm, LowerArm, Hand, Finger, Thigh, Calf, Foot, Toe,
		Weapon,
		Helper,   // a connector such as "Bone.003", or a twist bone
		Other
	};

	BoneRole RoleOfBone(const std::string& name);

	// The same bone of the other side ("thigh_l" - "thigh_r", "LeftArm" - "RightArm", "leg_fl" - "leg_fr"), "" when the
	// name has no side.
	std::string OtherSideName(const std::string& name);

	bool IsLeftName(const std::string& name);

	// A position and a rotation; scale is left out, as it is for the hitbox bodies.
	struct RigidTransform
	{
		glm::vec3 position = glm::vec3(0.0f);
		glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

		glm::vec3 ToModel(const glm::vec3& local) const { return position + rotation * local; }
		glm::vec3 ToLocal(const glm::vec3& point) const { return glm::inverse(rotation) * (point - position); }
	};

	RigidTransform ToRigid(const glm::mat4& matrix);

	struct ModelBone
	{
		std::string name;
		int parent = -1;
		bool skinned = false;     // vertices can be bound to it
		BoneRole role = BoneRole::Other;
		RigidTransform rest;
		int vertexCount = 0;      // vertices that follow this bone more than any other
	};

	struct ModelVertex
	{
		glm::vec3 position = glm::vec3(0.0f);   // model space, rest pose
		int bone = -1;                          // the bone it follows most
	};

	class AnimModel
	{
	public:

		// Loads the model and its geometry. False when there is no skeleton.
		bool Load(const std::string& path);

		std::string path;
		roj::SkinnedModel* source = nullptr;
		std::vector<ModelBone> bones;       // parents before children
		std::vector<ModelVertex> vertices;

		int FindBone(const std::string& name) const;   // -1 when missing

		std::vector<std::string> ClipNames() const;    // sorted
		float ClipDuration(const std::string& clip) const;   // seconds, 0 for a clip the model lacks

		// The bones of a clip at a time, in model space, one for each entry of `bones`.
		bool SamplePose(const std::string& clip, float time, std::vector<RigidTransform>& out);

		// Which model axis goes from one side to the other, where the middle of the body is on it, and which way the
		// body faces (+1 or -1 on the other level axis).
		int lateralAxis = 0;
		float lateralCentre = 0.0f;
		int forwardAxis = 2;
		float forwardSign = 1.0f;

		glm::vec3 Forward() const;
		glm::vec3 Mirror(const glm::vec3& point) const;       // a point to the other side
		glm::vec3 MirrorDirection(glm::vec3 direction) const;

	private:

		std::unique_ptr<roj::Animator> animator;
		std::string sampledClip;

		void FindAxes();
	};
}
