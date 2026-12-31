#include "AnimModel.h"

#include <algorithm>
#include <cctype>

#include "../AssetRegistry.h"

namespace AnimStudio
{
	namespace
	{
		std::string Lower(std::string text)
		{
			std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

			const size_t prefix = text.find(':');
			if (prefix != std::string::npos) text.erase(0, prefix + 1);

			return text;
		}

		bool Has(const std::string& text, const char* part)
		{
			return text.find(part) != std::string::npos;
		}

		bool ReplaceEnd(std::string& name, const char* from, const char* to)
		{
			const std::string end = from;
			if (name.size() <= end.size() || Lower(name.substr(name.size() - end.size())) != end) return false;

			// Keeps the case the name was written in.
			for (size_t i = 0; i < end.size(); ++i)
			{
				char& c = name[name.size() - end.size() + i];
				c = std::isupper(static_cast<unsigned char>(c)) ? static_cast<char>(std::toupper(static_cast<unsigned char>(to[i]))) : to[i];
			}

			return true;
		}
	}

	BoneRole RoleOfBone(const std::string& name)
	{
		std::string text = Lower(name);

		if (Has(text, "weapon") || Has(text, "muzzle")) return BoneRole::Weapon;
		if (text == "bone" || text.rfind("bone.", 0) == 0 || text.rfind("bone_", 0) == 0 || Has(text, "twist")) return BoneRole::Helper;

		for (const char* finger : { "thumb", "index", "middle", "pinky", "finger" })
			if (Has(text, finger)) return BoneRole::Finger;
		if (Has(text, "handring") || Has(text, "ring_")) return BoneRole::Finger;

		if (Has(text, "pelvis") || Has(text, "hips")) return BoneRole::Hips;
		if (Has(text, "spine")) return BoneRole::Spine;
		if (Has(text, "neck")) return BoneRole::Neck;
		if (Has(text, "head")) return BoneRole::Head;
		if (Has(text, "clavicle") || Has(text, "shoulder")) return BoneRole::Clavicle;
		if (Has(text, "lowerarm") || Has(text, "forearm")) return BoneRole::LowerArm;
		if (Has(text, "upperarm") || text == "leftarm" || text == "rightarm") return BoneRole::UpperArm;
		if (Has(text, "hand")) return BoneRole::Hand;
		if (Has(text, "thigh") || Has(text, "upleg")) return BoneRole::Thigh;
		if (Has(text, "calf") || Has(text, "shin") || text == "leftleg" || text == "rightleg") return BoneRole::Calf;
		if (Has(text, "foot")) return BoneRole::Foot;
		if (Has(text, "toe") || text.rfind("ball_", 0) == 0) return BoneRole::Toe;

		return BoneRole::Other;
	}

	std::string OtherSideName(const std::string& name)
	{
		std::string other = name;

		if (ReplaceEnd(other, "_l", "_r") || ReplaceEnd(other, "_fl", "_fr") || ReplaceEnd(other, "_bl", "_br")) return other;
		if (ReplaceEnd(other, "_r", "_l") || ReplaceEnd(other, "_fr", "_fl") || ReplaceEnd(other, "_br", "_bl")) return other;

		if (const size_t left = other.find("Left"); left != std::string::npos) return other.replace(left, 4, "Right");
		if (const size_t right = other.find("Right"); right != std::string::npos) return other.replace(right, 5, "Left");

		return "";
	}

	bool IsLeftName(const std::string& name)
	{
		const std::string text = Lower(name);
		const auto ends = [&text](const std::string& end) { return text.size() > end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0; };

		return ends("_l") || ends("_fl") || ends("_bl") || Has(text, "left");
	}

	RigidTransform ToRigid(const glm::mat4& matrix)
	{
		const glm::mat3 rotation(glm::normalize(glm::vec3(matrix[0])), glm::normalize(glm::vec3(matrix[1])), glm::normalize(glm::vec3(matrix[2])));

		return { glm::vec3(matrix[3]), glm::normalize(glm::quat_cast(rotation)) };
	}

	bool AnimModel::Load(const std::string& modelPath)
	{
		path = modelPath;
		source = AssetRegistry::GetSkinnedModelFromFile(modelPath, AssetLoadTier::VisualImmediately);
		animator.reset();
		sampledClip.clear();
		bones.clear();
		vertices.clear();

		if (source == nullptr || source->skeleton.boneCount == 0 || source->boneInfoMap.empty()) return false;

		const roj::FlatSkeleton& skeleton = source->skeleton;

		std::vector<glm::mat4> world(skeleton.boneCount);
		std::vector<int> boneOfSkin(MAX_SKINNED_BONES, -1);

		for (uint16_t i = 0; i < skeleton.boneCount; ++i)
		{
			const roj::SkeletonBone& bone = skeleton.bones[i];
			const int parent = bone.parentIdx == INVALID_BONE_IDX ? -1 : bone.parentIdx;

			world[i] = parent < 0 ? bone.localBind : world[parent] * bone.localBind;

			ModelBone entry;
			entry.name = bone.name.str();
			entry.parent = parent;
			entry.skinned = bone.skinIdx >= 0;
			entry.role = RoleOfBone(entry.name);
			entry.rest = ToRigid(world[i]);
			bones.push_back(entry);

			if (bone.skinIdx >= 0 && bone.skinIdx < MAX_SKINNED_BONES) boneOfSkin[bone.skinIdx] = i;
		}

		// A mesh of the model can have the name of a bone ("head") and is taken for it: the skin hangs on the later one, the bone.
		for (int i = 0; i < static_cast<int>(bones.size()); ++i)
		{
			const int skin = skeleton.bones[i].skinIdx;
			bones[i].skinned = skin >= 0 && (skin >= MAX_SKINNED_BONES || boneOfSkin[skin] == i);
		}

		for (const roj::SkinnedMesh& mesh : source->meshes)
		{
			for (const VertexData& vertex : mesh.vertices)
			{
				glm::vec3 position = glm::vec3(0.0f);
				float total = 0.0f;
				float strongest = 0.0f;
				int strongestBone = -1;

				for (int i = 0; i < 4; ++i)
				{
					const float weight = vertex.BlendWeights[i];
					const int skin = static_cast<int>(vertex.BlendIndices[i]);
					if (weight <= 0.0f || skin < 0 || skin >= MAX_SKINNED_BONES || boneOfSkin[skin] < 0) continue;

					const int bone = boneOfSkin[skin];
					position += weight * glm::vec3(world[bone] * skeleton.bones[bone].invBind * glm::vec4(vertex.Position, 1.0f));
					total += weight;

					if (weight > strongest)
					{
						strongest = weight;
						strongestBone = bone;
					}
				}

				if (strongestBone < 0) continue;

				vertices.push_back({ position / total, strongestBone });
				++bones[strongestBone].vertexCount;
			}
		}

		FindAxes();

		return true;
	}

	void AnimModel::FindAxes()
	{
		glm::vec3 spread = glm::vec3(0.0f);
		glm::vec3 middle = glm::vec3(0.0f);
		int pairs = 0;

		for (const ModelBone& bone : bones)
		{
			if (IsLeftName(bone.name) == false) continue;

			const int other = FindBone(OtherSideName(bone.name));
			if (other < 0) continue;

			spread += glm::abs(bone.rest.position - bones[other].rest.position);
			middle += (bone.rest.position + bones[other].rest.position) * 0.5f;
			++pairs;
		}

		lateralAxis = spread.z > spread.x ? 2 : 0;
		forwardAxis = 2 - lateralAxis;
		lateralCentre = pairs > 0 ? middle[lateralAxis] / pairs : 0.0f;

		// Feet point forward from the ankle. A model without them is taken to face the positive way.
		float toes = 0.0f;
		for (const ModelVertex& vertex : vertices)
		{
			int bone = vertex.bone;
			if (bones[bone].role == BoneRole::Toe && bones[bone].parent >= 0) bone = bones[bone].parent;
			if (bones[bone].role == BoneRole::Foot) toes += vertex.position[forwardAxis] - bones[bone].rest.position[forwardAxis];
		}

		forwardSign = toes < 0.0f ? -1.0f : 1.0f;
	}

	int AnimModel::FindBone(const std::string& name) const
	{
		int found = -1;

		// Of two with one name the one the skin hangs on.
		for (size_t i = 0; i < bones.size(); ++i)
		{
			if (bones[i].name != name) continue;
			if (bones[i].skinned) return static_cast<int>(i);
			if (found < 0) found = static_cast<int>(i);
		}

		return found;
	}

	std::vector<std::string> AnimModel::ClipNames() const
	{
		std::vector<std::string> names;
		for (const auto& [name, clip] : source->clips)
			names.push_back(name.str());

		std::sort(names.begin(), names.end());

		return names;
	}

	float AnimModel::ClipDuration(const std::string& clip) const
	{
		const auto found = source->clips.find(hashed_string(clip));
		if (found == source->clips.end()) return 0.0f;

		return found->second->duration / found->second->ticksPerSec;
	}

	bool AnimModel::SamplePose(const std::string& clip, float time, std::vector<RigidTransform>& out)
	{
		const auto found = source->clips.find(hashed_string(clip));
		if (found == source->clips.end()) return false;

		// The engine's own sampler, so the tools see the pose the game shows.
		if (animator == nullptr) animator = std::make_unique<roj::Animator>(source);

		if (sampledClip != clip)
		{
			animator->set(hashed_string(clip));
			sampledClip = clip;
		}

		animator->Loop = false;
		animator->m_currTime = time * found->second->ticksPerSec;
		animator->UpdateAnimationPose();

		const auto& local = animator->GetBonePoseArray();
		const roj::FlatSkeleton& skeleton = source->skeleton;

		std::vector<glm::mat4> world(skeleton.boneCount);
		out.resize(skeleton.boneCount);

		for (uint16_t i = 0; i < skeleton.boneCount; ++i)
		{
			const auto pose = local.find(skeleton.bones[i].name);
			const glm::mat4 matrix = pose != local.end() ? pose->second : skeleton.bones[i].localBind;

			world[i] = bones[i].parent < 0 ? matrix : world[bones[i].parent] * matrix;
			out[i] = ToRigid(world[i]);
		}

		return true;
	}

	glm::vec3 AnimModel::Forward() const
	{
		glm::vec3 forward = glm::vec3(0.0f);
		forward[forwardAxis] = forwardSign;
		return forward;
	}

	glm::vec3 AnimModel::Mirror(const glm::vec3& point) const
	{
		glm::vec3 result = point;
		result[lateralAxis] = 2.0f * lateralCentre - point[lateralAxis];
		return result;
	}

	glm::vec3 AnimModel::MirrorDirection(glm::vec3 direction) const
	{
		direction[lateralAxis] = -direction[lateralAxis];
		return direction;
	}
}
