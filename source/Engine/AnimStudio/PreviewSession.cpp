#include "PreviewSession.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <memory>
#include <set>
#include <exception>
#include <limits>

#include <SDL2/SDL.h>
#include <utility>

#include "../Camera.h"
#include "../Console/Console.h"
#include "../DebugDraw.hpp"
#include "../EngineMain.h"
#include "../Entity.h"
#include "../FileSystem/FileSystem.h"
#include "../Level.hpp"
#include "../MathHelper.hpp"
#include "../Physics.h"
#include "../SkeletalMesh.hpp"
#include "../Time.hpp"
#include "AnimModel.h"
#include "BodyBuilder.h"
#include "BodyMistakes.h"
#include "FootContacts.h"
#include "JointLimits.h"
#include "MetaDocument.h"
#include "PreviewGraph.h"
#include "PreviewHandles.h"
#include "PreviewOverlay.h"
#include "PreviewScene.h"

using nlohmann::json;

namespace AnimStudio
{
	namespace
	{
		constexpr float StepSeconds = 1.0f / 60.0f;
		constexpr float FieldOfView = 34.0f;   // narrow, so that a part near the camera keeps its shape
		constexpr float HitSeconds = 0.8f;     // how long a push or a shot is shown
		const glm::vec4 Clay(0.76f, 0.76f, 0.77f, 1.0f);

		enum class Mode { Animation, Limp, Following };
		const char* const ModeNames[] = { "animation", "limp", "following" };
		const char* const ToolNames[] = { "size", "move", "turn", "limits" };

		// A push or a shot, kept in the body's own space so that it can be done again at the same place.
		struct Hit
		{
			bool valid = false;
			std::string kind;
			std::string bone;
			glm::vec3 local = glm::vec3(0.0f);
			glm::vec3 direction = glm::vec3(0.0f);
			float impulse = 0.0f;
			float damage = 0.0f;
			float time = 0.0f;
			std::string clip;
		};

		struct Grab
		{
			std::string bone;   // empty while nothing is held
			glm::vec3 local = glm::vec3(0.0f);
			glm::vec3 target = glm::vec3(0.0f);
			float impulse = 0.0f;
		};

		// What the warnings are made from, for one part.
		struct PartHistory
		{
			float worstGap = 0.0f;
			std::deque<std::pair<glm::vec3, float>> recent;   // where it was and how fast it turned, the last second
		};

		struct Session
		{
			Entity* stage = nullptr;     // the character
			Entity* scenery = nullptr;   // the place around it
			PreviewMesh* mesh = nullptr;
			PreviewMesh* ghost = nullptr;
			PreviewMesh* beside = nullptr;        // the character as the game animates it without the graph
			PreviewGraph graph;                   // while it runs, it moves the character instead of a clip
			std::unique_ptr<AnimModel> model;
			std::unique_ptr<roj::Animator> sampler;
			std::string sampled;
			MetaDocument document;                // the .skmm as the app last gave it, with what the mesh does not know
			std::vector<JointRange> ranges;       // how far the clips turn the joints
			std::string rangesOf;                 // the joints they were measured for

			PreviewPlace place;
			PreviewCamera camera;
			Scenery look;
			std::unique_ptr<PreviewOverlay> overlay;

			std::string clip;
			bool loop = true;
			bool playing = false;
			bool rest = false;
			float speed = 1.0f;
			float accumulator = 0.0f;
			float simulated = 0.0f;
			float ragdollSeconds = 0.0f;
			Uint64 lastCounter = 0;
			bool announced = false;

			Mode mode = Mode::Animation;
			float strength = 0.5f;

			std::string selected;
			Tool tool = Tool::Size;
			bool drawBoxes = true;
			bool drawGhost = true;   // in the test modes
			bool both = false;       // what is dragged on one side changes the other as well
			glm::vec4 ownColor = glm::vec4(1.0f);

			// The mouse, as the app last told.
			bool hovering = false;
			glm::vec2 mouse = glm::vec2(0.0f);
			std::string hoveredPart;
			std::string hoveredHandle;

			// A drag that is not applied yet: the picture shows it already.
			std::string dragged;   // the handle, empty without a drag
			HitboxData edited;

			std::vector<AnimationEvent> events;
			std::map<std::string, PartHistory> history;
			Hit lastHit;
			float hitShownFrom = -100.0f;   // in simulated seconds
			Grab grab;
		};

		Session* g = nullptr;

		// ---------------------------------------------------------------------------------------------------------
		// Small helpers

		// What a command got wrong. It keeps its own text.
		struct CommandError : std::exception
		{
			explicit CommandError(std::string text) : message(std::move(text)) {}
			const char* what() const noexcept override { return message.c_str(); }
			std::string message;
		};

		[[noreturn]] void Fail(const std::string& message)
		{
			throw CommandError(message);
		}

		float Round(float value)
		{
			return std::isfinite(value) ? std::round(value * 10000.0f) / 10000.0f : 0.0f;
		}

		json Vector(const glm::vec3& value)
		{
			return json::array({ Round(value.x), Round(value.y), Round(value.z) });
		}

		glm::vec2 ReadPixel(const json& value)
		{
			if (value.is_array() == false || value.size() != 2 || value[0].is_number() == false || value[1].is_number() == false)
				Fail("a screen point is [x, y]");
			return glm::vec2(value[0].get<float>(), value[1].get<float>());
		}

		glm::vec3 ReadVector(const json& value)
		{
			if (value.is_array() == false || value.size() != 3 || value[0].is_number() == false || value[1].is_number() == false || value[2].is_number() == false)
				Fail("a point is [x, y, z]");
			return glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
		}

		void SetDelta(float seconds)
		{
			Time::DeltaTime = seconds;
			Time::DeltaTimeF = seconds;
		}

		void NeedModel()
		{
			if (g->mesh == nullptr) Fail("no model is loaded");
		}

		const HitboxData* FindData(const std::string& bone)
		{
			for (const HitboxData& data : g->mesh->metaData.hitboxes)
				if (data.boneName == bone) return &data;
			return nullptr;
		}

		RigidTransform BodyPose(const Body* body)
		{
			return { FromPhysics(body->GetPosition()), FromPhysics(body->GetRotation()) };
		}

		Body* NeedBody(const std::string& bone)
		{
			Body* body = g->mesh->FindHitboxByName(bone);
			if (body == nullptr) Fail("no part is on bone '" + bone + "'");
			return body;
		}

		PartView ViewPart(const HitboxData& data)
		{
			PartView part;
			part.data = data;
			part.bone = BodyPose(g->mesh->FindHitboxByName(data.boneName));
			part.hasJoint = data.parentBone.empty() == false && FindData(data.parentBone) != nullptr;

			if (part.hasJoint)
				part.restRotation = BodyPose(g->mesh->FindHitboxByName(data.parentBone)).rotation
					* glm::inverse(g->model->bones[g->model->FindBone(data.parentBone)].rest.rotation)
					* g->model->bones[g->model->FindBone(data.boneName)].rest.rotation;

			return part;
		}

		void DropDrag()
		{
			g->dragged.clear();
		}

		// In the tests the character is plain clay, so that the colours of the parts can be read on dark clothes too.
		void Dress()
		{
			const bool testing = g->mode != Mode::Animation;
			g->mesh->ColorTexture = testing ? PlainTexture() : nullptr;
			g->mesh->Color = testing ? Clay : g->ownColor;
		}

		void ShowGhost()
		{
			if (g->ghost) g->ghost->Visible = g->drawGhost && g->mode != Mode::Animation;
		}

		// The bones as the clip has them at the current time, or at rest, in world space.
		std::vector<RigidTransform> TargetBones()
		{
			std::vector<RigidTransform> bones;

			if (g->rest || g->clip.empty() || g->model->SamplePose(g->clip, g->mesh->GetAnimationTime(), bones) == false)
			{
				bones.clear();
				for (const ModelBone& bone : g->model->bones)
					bones.push_back(bone.rest);
			}

			for (RigidTransform& bone : bones)
				bone.position += g->mesh->Position;

			return bones;
		}

		// ---------------------------------------------------------------------------------------------------------
		// The character

		AnimationPose TargetPose()
		{
			if (g->graph.IsRunning()) return g->graph.Pose();

			AnimationPose pose;
			pose.boneTreeRoot = g->mesh->GetRootNode();

			if (g->rest || g->clip.empty())
				return pose;   // no entry for a bone leaves it at rest

			if (g->sampled != g->clip)
			{
				g->sampler->set(g->clip);
				g->sampled = g->clip;
			}

			g->sampler->m_currTime = g->mesh->GetAnimationTime() * g->sampler->m_currAnim->ticksPerSec;
			g->sampler->UpdateAnimationPose();
			pose.boneTransforms = g->sampler->GetBonePoseArray();

			return pose;
		}

		// Shows the pose of the clip on the mesh and lets the hitboxes follow it, or set the motors after it.
		void ShowPose()
		{
			const AnimationPose pose = TargetPose();
			g->mesh->PasteAnimationPose(pose);
			g->mesh->UpdateHitboxes();

			if (g->ghost)
				g->ghost->PasteAnimationPose(pose);
			if (g->beside)
				g->beside->PasteAnimationPose(g->graph.RivalPose());
		}

		// Puts the pose there at once: the kinematic bodies get no speed from the jump.
		void SnapPose()
		{
			SetDelta(StepSeconds);
			ShowPose();
			ShowPose();
		}

		void ForgetHistory()
		{
			g->history.clear();
			g->ragdollSeconds = 0.0f;
		}

		void ApplyMode()
		{
			g->mesh->RagdollPoseFollowStrength = g->mode == Mode::Following ? g->strength : 0.0f;

			if (g->mode == Mode::Animation)
			{
				if (g->mesh->InRagdoll)
				{
					g->mesh->StopRagdoll();
					SnapPose();
				}
			}
			else if (g->mesh->InRagdoll == false)
			{
				g->mesh->StartRagdoll();
				ForgetHistory();
			}

			Dress();
			ShowGhost();
		}

		// New bodies and joints from the hitbox data, in the current pose and mode.
		void Rebuild()
		{
			SetDelta(StepSeconds);

			if (g->mesh->InRagdoll)
				g->mesh->StopRagdoll();

			// The joints take their rest from the pose the bodies are made in, which in a game is the model's.
			AnimationPose restPose;
			restPose.boneTreeRoot = g->mesh->GetRootNode();
			g->mesh->PasteAnimationPose(restPose);
			g->mesh->CreateHitboxes(g->stage);

			// The parts weigh what the data says.
			for (const HitboxData& data : g->mesh->metaData.hitboxes)
				g->mesh->FindHitboxByName(data.boneName)->GetMotionProperties()->ScaleToMass(std::max(0.1f, data.mass));

			SnapPose();
			ForgetHistory();
			DropDrag();
			g->grab = Grab();
			g->hitShownFrom = -100.0f;
			ApplyMode();
		}

		void CollectEvents()
		{
			for (AnimationEvent& event : g->mesh->PullAnimationEvents())
				g->events.push_back(event);

			if (g->events.size() > 256)
				g->events.erase(g->events.begin(), g->events.end() - 256);
		}

		void SetClipTime(float time)
		{
			if (g->clip.empty()) return;

			const float length = g->mesh->GetAnimationDuration();
			g->mesh->SetAnimationTime(std::clamp(time, 0.0f, std::max(0.0f, length)));

			// A jump in time passes no events; what was waiting stays.
			CollectEvents();
			const size_t waiting = g->events.size();
			SetDelta(0.0f);
			g->mesh->Update();
			CollectEvents();
			g->events.resize(waiting);
		}

		void PlayClip(const std::string& name, bool loop)
		{
			SetDelta(0.0f);
			g->clip = name;
			g->loop = loop;
			g->rest = false;
			g->mesh->PlayAnimation(name, loop, 0.0f);
			SetClipTime(0.0f);
		}

		float Gap(const HitboxData& data)
		{
			if (data.parentBone.empty() || FindData(data.parentBone) == nullptr) return 0.0f;

			const int child = g->model->FindBone(data.boneName);
			const int parent = g->model->FindBone(data.parentBone);
			const glm::vec3 pivot = g->model->bones[parent].rest.ToLocal(g->model->bones[child].rest.position);

			return glm::distance(BodyPose(g->mesh->FindHitboxByName(data.parentBone)).ToModel(pivot), BodyPose(g->mesh->FindHitboxByName(data.boneName)).position);
		}

		void Watch()
		{
			if (g->mesh->InRagdoll == false) return;

			g->ragdollSeconds += StepSeconds;

			for (const HitboxData& data : g->mesh->metaData.hitboxes)
			{
				PartHistory& history = g->history[data.boneName];
				const Body* body = g->mesh->FindHitboxByName(data.boneName);

				history.worstGap = std::max(history.worstGap, Gap(data));
				history.recent.push_back({ BodyPose(body).position, body->GetAngularVelocity().Length() });
				while (history.recent.size() > 60)
					history.recent.pop_front();
			}
		}

		void PullGrabbed()
		{
			if (g->grab.bone.empty()) return;

			Body* body = g->mesh->FindHitboxByName(g->grab.bone);
			if (body == nullptr || g->mesh->InRagdoll == false) return;

			const glm::vec3 point = BodyPose(body).ToModel(g->grab.local);
			const glm::vec3 centreOfMass = FromPhysics(body->GetCenterOfMassPosition());
			const glm::vec3 velocity = FromPhysics(body->GetLinearVelocity()) + glm::cross(FromPhysics(body->GetAngularVelocity()), point - centreOfMass);
			const HitboxData* part = FindData(g->grab.bone);
			const HitboxData* parent = part ? FindData(part->parentBone) : nullptr;
			const float mass = 1.0f / std::max(0.001f, body->GetMotionProperties()->GetInverseMass())
				+ (parent ? parent->mass : 0.0f);   // a hand alone is too light to lift the arm

			// Towards the target at a speed that closes the distance in a tenth of a second.
			const glm::vec3 impulse = ((g->grab.target - point) * 10.0f - velocity) * mass * 0.5f;

			g->grab.impulse = glm::length(impulse);
			Physics::Activate(body);
			Physics::AddImpulseAtLocation(body, impulse, point);
		}

		// One step of the game, in the order a game runs it: physics, then the clip, then the hitboxes.
		void Advance()
		{
			SetDelta(StepSeconds);

			if (g->mesh->InRagdoll)
			{
				PullGrabbed();
				Physics::Simulate();
			}

			if (g->graph.IsRunning())
			{
				g->graph.Advance(StepSeconds);
				g->look.Walk(g->graph.Walked());
			}
			else if (g->rest == false && g->clip.empty() == false)
			{
				g->mesh->Update();
				CollectEvents();
			}

			ShowPose();
			Watch();
			g->simulated += StepSeconds;
		}

		// ---------------------------------------------------------------------------------------------------------
		// Loading

		// Throws with what is wrong. Parts on bones the model lacks are dropped and named in `dropped`.
		SkeletalMeshMetaData ReadMeta(const json& value, const AnimModel& model, json& dropped)
		{
			if (value.is_object() == false) Fail("the .skmm is not a JSON object");

			SkeletalMeshMetaData data = value.get<SkeletalMeshMetaData>();
			std::set<std::string> seen;
			std::vector<HitboxData> kept;

			for (const HitboxData& part : data.hitboxes)
			{
				if (model.FindBone(part.boneName) < 0)
				{
					dropped.push_back(part.boneName);
					continue;
				}

				if (seen.insert(part.boneName).second == false) Fail("two parts are on bone '" + part.boneName + "'");
				if (std::min({ part.size.x, part.size.y, part.size.z }) < MinPartSide - 0.0001f)
					Fail("part '" + part.boneName + "' has a side under 1 cm");
				if (part.parentBone == part.boneName) Fail("part '" + part.boneName + "' is its own parent");

				kept.push_back(part);
			}

			data.hitboxes = kept;
			return data;
		}

		json ParseText(const std::string& text)
		{
			const json value = json::parse(text, nullptr, false);
			if (value.is_discarded()) Fail("the .skmm is not valid JSON");
			return value;
		}

		void DropCharacter()
		{
			if (g->mesh == nullptr) return;

			if (g->mesh->InRagdoll) g->mesh->StopRagdoll();
			g->mesh->ClearHitboxes();
			g->stage->Drawables.clear();
			delete g->mesh;
			delete g->ghost;
			delete g->beside;
			g->mesh = nullptr;
			g->ghost = nullptr;
			g->beside = nullptr;
			g->sampler.reset();
			g->model.reset();
		}

		PreviewMesh* MakeMesh(const std::string& path)
		{
			PreviewMesh* mesh = new PreviewMesh(g->stage);
			mesh->LoadFromFile(path, AssetLoadTier::VisualImmediately);
			mesh->PreloadAssets();
			mesh->CastShadows = false;
			return mesh;
		}

		// Looks at a part, or at the whole character. Yaw is counted from the front of the character.
		void FrameCamera(const std::string& bone, float yaw, float pitch)
		{
			std::vector<glm::vec3> points;
			for (const HitboxData& data : g->mesh->metaData.hitboxes)
				if (bone.empty() || data.boneName == bone)
					for (const glm::vec3& corner : ViewPart(data).Corners())
						points.push_back(corner);

			if (bone.empty())
			{
				// Heads and feet go on beyond their bones.
				const std::vector<RigidTransform> bones = TargetBones();
				float low = std::numeric_limits<float>::max(), high = -low;
				for (const RigidTransform& place : bones)
				{
					low = std::min(low, place.position.y);
					high = std::max(high, place.position.y);
				}
				for (const RigidTransform& place : bones)
					points.push_back(place.position + glm::vec3(0.0f, place.position.y > (low + high) * 0.5f ? 0.1f * (high - low) : 0.0f, 0.0f));

				if (g->beside)
					for (size_t i = 0, count = points.size(); i < count; ++i)
						points.push_back(points[i] + g->beside->Position - g->mesh->Position);
			}

			const glm::vec3 forward = g->model->Forward();
			const float turn = glm::degrees(std::atan2(forward.x, forward.z)) + yaw;
			g->camera.Frame(points, turn, pitch, bone.empty() ? 0.8f : 0.42f, bone.empty() ? 0.8f : 0.34f);
			g->camera.Apply();
		}

		void Load(const json& in, json& out)
		{
			const std::string path = in.at("model").get<std::string>();
			const size_t dot = path.find_last_of('.');
			const std::string extension = dot == std::string::npos ? std::string() : path.substr(dot);

			if (extension != ".glb" && extension != ".gltf" && extension != ".fbx") Fail("not a model file: " + path);
			if (FileSystemEngine::ReadFileBinary(path).empty()) Fail("the model cannot be read: " + path);

			std::unique_ptr<AnimModel> model = std::make_unique<AnimModel>();
			if (model->Load(path) == false) Fail("the model has no skeleton: " + path);

			// Everything that can be wrong is checked before the old character goes.
			const std::string metaPath = in.value("meta", path + ".skmm");
			const std::string text = FileSystemEngine::ReadFile(metaPath);
			json dropped = json::array();
			SkeletalMeshMetaData meta;
			if (text.empty() == false)
				meta = ReadMeta(ParseText(text), *model, dropped);
			else if (in.contains("meta"))
				Fail("cannot read " + metaPath);

			if (FileSystemEngine::ReadFile(path + ".skmm").empty() == false)
				ParseText(FileSystemEngine::ReadFile(path + ".skmm"));   // the mesh reads it itself while loading

			DropCharacter();
			SkeletalMesh::ClearMetaDataCache();

			g->model = std::move(model);
			g->mesh = MakeMesh(path);
			g->ghost = MakeMesh(path);
			if (g->mesh->CoverUntextured())
				g->mesh->Color = Clay;
			g->ownColor = g->mesh->Color;
			g->document = MetaDocument();
			if (text.empty() == false) g->document.Parse(text);
			g->rangesOf.clear();
			g->ghost->HauntBehind(g->mesh);
			g->ghost->Color = glm::vec4(0.55f, 0.76f, 1.0f, 0.34f);
			g->ghost->ColorTexture = PlainTexture();
			g->ghost->DepthWrite = false;
			g->mesh->metaData = meta;
			g->mesh->Position = g->ghost->Position = glm::vec3(0.0f, g->place.standHeight, 0.0f);
			g->stage->Drawables = { g->mesh, g->ghost };
			g->sampler = std::make_unique<roj::Animator>(g->model->source);
			g->sampled.clear();
			g->clip.clear();
			g->selected.clear();
			g->hoveredPart.clear();
			g->hoveredHandle.clear();
			g->events.clear();
			g->lastHit = Hit();
			g->playing = false;
			g->mode = Mode::Animation;
			g->rest = true;

			Rebuild();

			const std::vector<std::string> clips = g->model->ClipNames();
			if (clips.empty() == false)
			{
				const auto idle = std::find(clips.begin(), clips.end(), "idle");
				PlayClip(idle != clips.end() ? *idle : clips.front(), true);
				SnapPose();
			}
			FrameCamera("", 35.0f, 9.0f);

			out["model"] = path;
			out["parts"] = static_cast<int>(g->mesh->metaData.hitboxes.size());
			out["clips"] = static_cast<int>(clips.size());
			out["droppedParts"] = dropped;
		}

		void Apply(const json& in, json& out)
		{
			NeedModel();

			json dropped = json::array();
			const SkeletalMeshMetaData meta = ReadMeta(in.at("meta"), *g->model, dropped);

			const float time = g->clip.empty() ? 0.0f : g->mesh->GetAnimationTime();
			const bool rest = g->rest;

			g->document.Parse(in.at("meta").dump());
			AnimSkeleton::UseMeta(g->model->path, in.at("meta"));
			g->mesh->metaData = meta;
			g->mesh->currentAnimationData = nullptr;
			if (g->clip.empty() == false)
			{
				PlayClip(g->clip, g->loop);   // picks up the clip's events again
				SetClipTime(time);
				g->rest = rest;
			}
			Rebuild();

			if (FindData(g->selected) == nullptr) g->selected.clear();

			out["parts"] = static_cast<int>(meta.hitboxes.size());
			out["droppedParts"] = dropped;
		}

		// ---------------------------------------------------------------------------------------------------------
		// Changing the body

		// How far the clips turn the joints. All clips are played for it, so it is kept until a joint changes.
		const std::vector<JointRange>& RangesOf(const std::vector<BodyPart>& parts)
		{
			std::string joints;
			for (const BodyPart& part : parts)
				joints += part.data.boneName + "/" + part.data.parentBone + "/" + Vector(part.data.constraintRotation).dump() + ";";

			if (g->rangesOf != joints)
			{
				g->ranges = MeasureJointRanges(*g->model, parts, g->model->ClipNames());
				g->rangesOf = joints;
			}
			return g->ranges;
		}

		// Limits as wide as the clips need them. With both sides, as wide as either of them needs.
		void FitLimits(std::vector<BodyPart>& parts, const std::string& bone, bool both)
		{
			const std::string other = both ? OtherSideName(bone) : std::string();
			if (both) MirrorPart(*g->model, parts, bone);

			std::vector<JointRange> wanted;
			for (const JointRange& range : RangesOf(parts))
				if (range.bone == bone || range.bone == other) wanted.push_back(range);
			if (wanted.empty()) Fail("no clip moves the joint of '" + bone + "'");

			if (wanted.size() == 2)
			{
				wanted[0].twistMin = wanted[1].twistMin = std::min(wanted[0].twistMin, wanted[1].twistMin);
				wanted[0].twistMax = wanted[1].twistMax = std::max(wanted[0].twistMax, wanted[1].twistMax);
				wanted[0].swing = wanted[1].swing = std::max(wanted[0].swing, wanted[1].swing);
			}
			ApplyLimitsFromClips(parts, wanted);
		}

		// Limits that are too narrow for the clips get as wide as they need, the same on both sides.
		void CoverClips(std::vector<BodyPart>& parts)
		{
			std::vector<BodyPart> fitted = parts;
			ApplyLimitsFromClips(fitted, RangesOf(parts));

			const std::vector<BodyPart> first = parts;
			for (size_t i = 0; i < parts.size(); ++i)
			{
				glm::vec3 limits = first[i].data.twistParameters;
				for (const std::string& bone : { first[i].data.boneName, OtherSideName(first[i].data.boneName) })
				{
					const int side = FindPart(fitted, bone);
					if (side < 0 || fitted[side].data.parentBone.empty()) continue;
					const glm::vec3 needed = fitted[side].data.twistParameters;
					limits = glm::vec3(std::min(limits.x, needed.x), std::max(limits.y, needed.y), std::max(limits.z, needed.z));
				}
				parts[i].data.twistParameters = limits;
			}
		}

		void DoToBody(const std::string& what, const json& in, std::vector<BodyPart>& parts, const std::string& bone, bool both)
		{
			const std::string other = both ? OtherSideName(bone) : std::string();

			if (what == "build")
			{
				BodyOptions options;
				options.totalMass = std::clamp(in.value("weight", options.totalMass), 1.0f, 5000.0f);
				parts = BuildBody(*g->model, options, parts);
				if (parts.empty()) Fail("the model has no skin to build a body from");
				CoverClips(parts);
			}
			else if (what == "copy")
			{
				MetaDocument source;
				const std::string from = in.at("from").get<std::string>();
				if (source.Load(from) == false) Fail("cannot read " + from);
				parts = CopyBody(source.GetParts(), *g->model);
				if (parts.empty()) Fail("no part of " + from + " is on a bone of this model");
			}
			else if (what == "weight")
			{
				float total = 0.0f;
				for (const BodyPart& part : parts)
					total += part.data.mass;
				if (total <= 0.0f) Fail("the body weighs nothing");
				for (BodyPart& part : parts)
					part.data.mass *= std::clamp(in.at("weight").get<float>(), 1.0f, 5000.0f) / total;
			}
			else if (what == "limitsAll")
			{
				ApplyLimitsFromClips(parts, RangesOf(parts));
			}
			else if (what == "add")
			{
				if (AddPart(*g->model, parts, bone) == false) Fail("no part can be added on bone '" + bone + "'");
				if (other.empty() == false) AddPart(*g->model, parts, other);
			}
			else if (what == "remove")
			{
				if (RemovePart(parts, bone) == false) Fail("no part is on bone '" + bone + "'");
				if (other.empty() == false) RemovePart(parts, other);
			}
			else if (what == "fit")
			{
				const int index = FindPart(parts, bone);
				if (index < 0 || FitPart(*g->model, parts, index) == false) Fail("the model has nothing to fit '" + bone + "' to");
			}
			else if (what == "limits") FitLimits(parts, bone, both);
			else if (what == "mirror")
			{
				if (MirrorPart(*g->model, parts, bone) == false) Fail("'" + bone + "' has no other side");
			}
			else Fail("unknown change '" + what + "'");
		}

		// Changes the body and shows it: {part, set: fields of the hitbox, joint: kind, do: what, both: the other side as
		// well}. Answers with all hitboxes for the app to keep; nothing changes when any of it fails.
		void Change(const json& in, json& out)
		{
			NeedModel();

			MetaDocument document = g->document;
			std::vector<BodyPart> parts = document.GetParts();
			const std::string bone = in.value("part", std::string());
			const std::string what = in.value("do", std::string());
			const bool both = in.value("both", false);

			if (in.contains("set") || in.contains("joint"))
			{
				const int index = FindPart(parts, bone);
				if (index < 0) Fail("no part is on bone '" + bone + "'");

				if (in.contains("joint"))
				{
					const std::string name = in.at("joint").get<std::string>();
					bool known = false;
					for (const JointKind kind : { JointKind::Hinge, JointKind::Ball, JointKind::Stiff })
						if (name == JointName(kind)) known = SetPartKind(*g->model, parts, index, kind);
					if (known == false) Fail("unknown joint '" + name + "'");
				}
				if (in.contains("set"))
				{
					// A joint that had no kind in the file keeps the one it was shown with.
					const JointKind kind = JointKindOf(parts[index]);
					const std::string before = parts[index].data.parentBone;
					json data = parts[index].data;
					data.merge_patch(in.at("set"));
					parts[index].data = data.get<HitboxData>();
					parts[index].data.boneName = bone;
					parts[index].data.size = glm::max(parts[index].data.size, glm::vec3(MinPartSide));
					if (in.at("set").contains("twistParameters")) parts[index].kind = kind;

					// The other side hangs on the other side of the new parent.
					const std::string parent = parts[index].data.parentBone;
					const int other = both ? FindPart(parts, OtherSideName(bone)) : -1;
					if (other >= 0 && parent != before)
						parts[other].data.parentBone = FindPart(parts, OtherSideName(parent)) >= 0 ? OtherSideName(parent) : parent;
				}
			}
			if (what.empty() == false) DoToBody(what, in, parts, bone, both);
			if (both && FindPart(parts, bone) >= 0) MirrorPart(*g->model, parts, bone);

			document.SetParts(parts);

			json dropped = json::array();
			const SkeletalMeshMetaData meta = ReadMeta(document.Json(), *g->model, dropped);

			g->document = document;
			g->mesh->metaData.hitboxes = meta.hitboxes;
			if (FindData(g->selected) == nullptr) g->selected.clear();
			Rebuild();

			out["hitboxes"] = document.Json().value("hitboxes", json::array());
		}

		// The other side as it would be with this data on the part.
		bool MirrorData(const HitboxData& data, HitboxData& result)
		{
			const HitboxData* other = FindData(OtherSideName(data.boneName));
			if (other == nullptr) return false;

			std::vector<BodyPart> parts(2);
			parts[0].data = data;
			parts[1].data = *other;
			if (MirrorPart(*g->model, parts, data.boneName) == false) return false;
			result = parts[1].data;
			return true;
		}

		// What is wrong with the body and how far the clips turn its joints.
		void Check(json& out)
		{
			NeedModel();

			std::vector<BodyPart> parts;
			for (BodyPart& part : g->document.GetParts())
				if (g->model->FindBone(part.data.boneName) >= 0) parts.push_back(part);

			json joints = json::array();
			for (const JointRange& range : RangesOf(parts))
				joints.push_back({ { "part", range.bone }, { "twist", json::array({ Round(range.twistMin), Round(range.twistMax) }) },
					{ "swing", Round(range.swing) }, { "twistClip", range.twistClip }, { "swingClip", range.swingClip } });

			json kinds = json::object();
			for (const BodyPart& part : parts)
				kinds[part.data.boneName] = JointName(JointKindOf(part));

			MistakeOptions options;
			options.ranges = &RangesOf(parts);
			json mistakes = json::array();
			for (const Mistake& mistake : FindMistakes(parts, g->model.get(), options))
				mistakes.push_back({ { "part", mistake.part }, { "kind", MistakeKindName(mistake.kind) }, { "message", mistake.message } });

			out["ranges"] = joints;
			out["joints"] = kinds;
			out["mistakes"] = mistakes;
		}

		// ---------------------------------------------------------------------------------------------------------
		// The state

		json PartStates()
		{
			json parts = json::array();
			const std::vector<RigidTransform> target = TargetBones();

			std::string root;
			for (const HitboxData& data : g->mesh->metaData.hitboxes)
				if (data.parentBone.empty()) { root = data.boneName; break; }

			for (const HitboxData& data : g->mesh->metaData.hitboxes)
			{
				const Body* body = g->mesh->FindHitboxByName(data.boneName);
				const RigidTransform now = BodyPose(body);
				const RigidTransform wanted = target[g->model->FindBone(data.boneName)];

				float poseError = 0.0f;
				if (root.empty() == false)
				{
					const RigidTransform rootNow = BodyPose(g->mesh->FindHitboxByName(root));
					poseError = glm::distance(rootNow.ToLocal(now.position), target[g->model->FindBone(root)].ToLocal(wanted.position));
				}

				glm::quat turn = glm::inverse(wanted.rotation) * now.rotation;
				if (data.parentBone.empty() == false && FindData(data.parentBone) != nullptr)
				{
					const glm::quat parentNow = BodyPose(g->mesh->FindHitboxByName(data.parentBone)).rotation;
					const glm::quat parentWanted = target[g->model->FindBone(data.parentBone)].rotation;
					turn = glm::inverse(glm::inverse(parentWanted) * wanted.rotation) * (glm::inverse(parentNow) * now.rotation);
				}

				const glm::vec3 centre = ViewPart(data).Centre();
				glm::vec2 pixel(0.0f);
				const bool seen = g->camera.Project(centre, pixel);

				json part = { { "bone", data.boneName }, { "parent", data.parentBone },
					{ "position", Vector(now.position) }, { "centre", Vector(centre) },
					{ "distance", Round(glm::distance(now.position, wanted.position)) }, { "poseError", Round(poseError) },
					{ "angle", Round(glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(turn.w))))) },
					{ "jointGap", Round(Gap(data)) } };
				if (seen) part["screen"] = json::array({ Round(pixel.x), Round(pixel.y) });
				parts.push_back(part);
			}

			return parts;
		}

		json Warnings()
		{
			json warnings = json::array();
			if (g->mesh->InRagdoll == false) return warnings;

			// A part that follows a playing clip is meant to move.
			const bool still = g->mode == Mode::Limp || g->playing == false;
			bool moving = false;

			for (const HitboxData& data : g->mesh->metaData.hitboxes)
			{
				const auto found = g->history.find(data.boneName);
				if (found == g->history.end()) continue;

				const PartHistory& history = found->second;
				const Body* body = g->mesh->FindHitboxByName(data.boneName);
				moving = moving || body->GetLinearVelocity().Length() > 0.05f || body->GetAngularVelocity().Length() > 0.5f;

				if (history.worstGap > 0.05f)
					warnings.push_back({ { "kind", "jointApart" }, { "part", data.boneName }, { "worst", Round(history.worstGap) } });

				if (still && g->ragdollSeconds > 2.0f && history.recent.size() == 60)
				{
					float turning = 0.0f;
					for (const auto& sample : history.recent)
						turning += sample.second;
					turning /= history.recent.size();

					// Turning all the time while going nowhere.
					if (turning > 1.0f && glm::distance(history.recent.front().first, history.recent.back().first) < 0.03f)
						warnings.push_back({ { "kind", "shaking" }, { "part", data.boneName }, { "turning", Round(turning) } });
				}
			}

			if (still && moving && g->ragdollSeconds > 5.0f)
				warnings.push_back({ { "kind", "notResting" }, { "seconds", Round(g->ragdollSeconds) } });

			return warnings;
		}

		// When the feet of a clip are on the ground, as the model shows it.
		void Contacts(const json& in, json& out)
		{
			NeedModel();
			const std::string name = in.at("clip").get<std::string>();
			if (g->model->ClipDuration(name) <= 0.0f) Fail("the model has no clip '" + name + "'");

			json feet = json::array();
			for (const ModelBone& bone : g->model->bones)
				if (bone.role == BoneRole::Foot) feet.push_back(bone.name);

			const ClipFeet found = FindFootContacts(*g->model, name);
			json contacts = json::array();
			for (const FootContact& contact : found.contacts)
				contacts.push_back({ { "foot", contact.foot }, { "start", Round(contact.start) }, { "end", Round(contact.end) } });

			out["clip"] = name;
			out["feet"] = feet;
			out["contacts"] = contacts;
			out["ownSpeed"] = Round(found.ownSpeed);
		}

		// Whether the clip has run out, with nothing else going on.
		bool HasEnded()
		{
			return g->mesh && g->loop == false && g->rest == false && g->mode == Mode::Animation && g->clip.empty() == false
				&& g->mesh->GetAnimationTime() >= g->mesh->GetAnimationDuration() - 0.001f;
		}

		void SetLoop(bool loop)
		{
			NeedModel();
			g->loop = loop;
			if (g->clip.empty()) return;

			const float time = g->mesh->GetAnimationTime();
			const bool rest = g->rest;
			PlayClip(g->clip, loop);
			SetClipTime(time);
			g->rest = rest;
			SnapPose();
		}

		// What changes from frame to frame, for the app to ask often.
		void Now(json& out)
		{
			out["playing"] = g->playing;
			out["simulated"] = Round(g->simulated);
			out["mode"] = ModeNames[static_cast<int>(g->mode)];
			if (g->mesh == nullptr) return;

			out["clip"] = g->clip;
			out["rest"] = g->rest;
			out["time"] = Round(g->clip.empty() ? 0.0f : g->mesh->GetAnimationTime());
			out["length"] = Round(g->clip.empty() ? 0.0f : g->mesh->GetAnimationDuration());
			out["warnings"] = Warnings();
			out["ended"] = HasEnded();
		}

		json HandleStates();

		void State(json& out)
		{
			const glm::vec2 screen = PreviewCamera::ScreenSize();
			out["screen"] = json::array({ screen.x, screen.y });
			out["place"] = g->place.name;
			out["places"] = PreviewPlace::Names();
			out["playing"] = g->playing;
			out["speed"] = Round(g->speed);
			out["simulated"] = Round(g->simulated);
			out["mode"] = ModeNames[static_cast<int>(g->mode)];
			out["strength"] = Round(g->strength);
			out["selected"] = g->selected;
			out["tool"] = ToolNames[static_cast<int>(g->tool)];
			out["held"] = g->grab.bone;

			if (g->mesh == nullptr)
			{
				out["model"] = nullptr;
				return;
			}

			out["model"] = g->model->path;
			out["clip"] = g->clip;
			out["loop"] = g->loop;
			out["rest"] = g->rest;
			out["time"] = Round(g->clip.empty() ? 0.0f : g->mesh->GetAnimationTime());
			out["length"] = Round(g->clip.empty() ? 0.0f : g->mesh->GetAnimationDuration());

			json events = json::array();
			for (const AnimationEvent& event : g->events)
				events.push_back(event);
			g->events.clear();
			out["events"] = events;

			json bones = json::array();
			for (const ModelBone& bone : g->model->bones)
				bones.push_back(bone.name);
			out["bones"] = bones;

			json clips = json::array();
			for (const std::string& clip : g->model->ClipNames())
				clips.push_back({ { "name", clip }, { "length", Round(g->model->ClipDuration(clip)) } });
			out["clips"] = clips;

			out["parts"] = PartStates();
			out["handles"] = HandleStates();
			out["warnings"] = Warnings();
		}

		// ---------------------------------------------------------------------------------------------------------
		// The mouse

		// The part a ray hits, as a shot of a game would find it.
		Physics::HitResult TraceParts(const glm::vec2& pixel)
		{
			const glm::vec3 direction = g->camera.RayDirection(pixel);
			return Physics::LineTrace(g->camera.position, g->camera.position + direction * 100.0f, BodyType::HitBox);
		}

		// Where on which part: the screen point of the request, or the middle of the part it names.
		bool FindPoint(const json& in, std::string& bone, glm::vec3& point, glm::vec3& direction)
		{
			if (in.contains("screen"))
			{
				const glm::vec2 pixel = ReadPixel(in.at("screen"));
				const Physics::HitResult hit = TraceParts(pixel);
				if (hit.hasHit == false) return false;

				bone = hit.hitboxName;
				point = hit.position;
				direction = g->camera.RayDirection(pixel);
				return true;
			}

			bone = in.at("bone").get<std::string>();
			NeedBody(bone);
			point = ViewPart(*FindData(bone)).Centre();
			direction = glm::normalize(point - g->camera.position);
			return true;
		}

		void DescribeHit(const Hit& hit, json& out)
		{
			const Body* body = NeedBody(hit.bone);
			const float multiplier = FindData(hit.bone)->damageMultiplier;

			out["hit"] = true;
			out["kind"] = hit.kind;
			out["part"] = hit.bone;
			out["point"] = Vector(BodyPose(body).ToModel(hit.local));
			out["local"] = Vector(hit.local);
			out["direction"] = Vector(hit.direction);
			out["multiplier"] = Round(multiplier);
			out["damage"] = Round(hit.damage * multiplier);
			out["impulse"] = Round(hit.impulse);
			out["moved"] = g->mesh->InRagdoll;   // kinematic parts take no impulse
			out["clip"] = hit.clip;
			out["time"] = Round(hit.time);
		}

		void DoHit(const Hit& hit)
		{
			g->hitShownFrom = g->simulated;
			if (g->mesh->InRagdoll == false) return;

			Body* body = NeedBody(hit.bone);
			Physics::Activate(body);
			Physics::AddImpulseAtLocation(body, hit.direction * hit.impulse, BodyPose(body).ToModel(hit.local));
		}

		void PushOrShoot(const std::string& kind, const json& in, json& out)
		{
			NeedModel();

			Hit hit;
			glm::vec3 point;
			hit.kind = kind;
			hit.impulse = in.value("impulse", kind == "shoot" ? 15.0f : 40.0f);
			hit.damage = kind == "shoot" ? in.value("damage", 10.0f) : 0.0f;
			hit.clip = g->clip;
			hit.time = g->clip.empty() ? 0.0f : g->mesh->GetAnimationTime();

			if (FindPoint(in, hit.bone, point, hit.direction) == false)
			{
				out["hit"] = false;
				return;
			}

			hit.local = BodyPose(NeedBody(hit.bone)).ToLocal(point);
			hit.valid = true;
			g->lastHit = hit;

			DescribeHit(hit, out);
			DoHit(hit);
		}

		// The last hit again: at the same moment of the clip, with the parts back in the clip's pose.
		void Repeat(json& out)
		{
			NeedModel();
			if (g->lastHit.valid == false) Fail("there is no hit to repeat");

			const Hit hit = g->lastHit;
			if (hit.clip.empty() == false)
			{
				if (g->clip != hit.clip) PlayClip(hit.clip, g->loop);
				SetClipTime(hit.time);
			}
			Rebuild();

			DescribeHit(hit, out);
			DoHit(hit);
		}

		void Hold(const json& in, json& out)
		{
			NeedModel();

			std::string bone;
			glm::vec3 point, direction;
			if (FindPoint(in, bone, point, direction) == false)
			{
				out["hit"] = false;
				return;
			}

			g->grab.bone = bone;
			g->grab.local = BodyPose(NeedBody(bone)).ToLocal(point);
			g->grab.target = point;
			g->grab.impulse = 0.0f;

			out["hit"] = true;
			out["part"] = bone;
			out["point"] = Vector(point);
			out["multiplier"] = Round(FindData(bone)->damageMultiplier);
			out["impulse"] = 0.0f;
			out["moved"] = g->mesh->InRagdoll;
		}

		void HoldMove(const json& in, json& out)
		{
			NeedModel();
			if (g->grab.bone.empty()) Fail("nothing is held");

			// The target stays as far from the camera as it was.
			const float distance = glm::distance(g->camera.position, g->grab.target);
			g->grab.target = g->camera.position + g->camera.RayDirection(ReadPixel(in.at("screen"))) * distance;

			out["part"] = g->grab.bone;
			out["target"] = Vector(g->grab.target);
			out["impulse"] = Round(g->grab.impulse);
		}

		// ---------------------------------------------------------------------------------------------------------
		// Handles

		// The part that is being edited, or null.
		const HitboxData* SelectedData()
		{
			return g->mesh == nullptr || g->selected.empty() || g->mode != Mode::Animation ? nullptr : FindData(g->selected);
		}

		// Where the handles of the selected part are on the screen.
		json HandleStates()
		{
			json handles = json::array();
			if (const HitboxData* selected = SelectedData())
				for (const PartHandle& handle : HandlesOf(ViewPart(*selected), g->tool, g->camera))
					handles.push_back({ { "name", handle.name }, { "screen", json::array({ Round(handle.grip.x), Round(handle.grip.y) }) } });

			return handles;
		}

		// What is under a pixel. A handle goes before the part behind it.
		void Look(const glm::vec2& pixel, std::string& handle, std::string& part)
		{
			handle.clear();
			if (const HitboxData* selected = SelectedData())
				handle = HandleAt(HandlesOf(ViewPart(*selected), g->tool, g->camera), pixel);

			const Physics::HitResult hit = TraceParts(pixel);
			part = hit.hasHit ? hit.hitboxName : std::string();
		}

		void DescribeLook(const std::string& handle, const std::string& part, json& out)
		{
			out["handle"] = nullptr;
			out["part"] = nullptr;
			if (handle.empty() == false)
			{
				out["handle"] = handle;
				out["handlePart"] = g->selected;
			}
			if (part.empty() == false) out["part"] = part;
		}

		void Pick(const json& in, json& out)
		{
			NeedModel();
			std::string handle, part;
			Look(ReadPixel(in.at("screen")), handle, part);
			DescribeLook(handle, part, out);
		}

		// The mouse is here, or without a point: it left the picture.
		void Hover(const json& in, json& out)
		{
			NeedModel();
			if (in.contains("screen") == false)
			{
				g->hovering = false;
				return;
			}

			g->mouse = ReadPixel(in.at("screen"));
			g->hovering = true;
			Look(g->mouse, g->hoveredHandle, g->hoveredPart);
			DescribeLook(g->hoveredHandle, g->hoveredPart, out);
		}

		// The hitbox data as dragging a handle would leave it. The picture shows it until the drag is let go or applied.
		void Drag(const json& in, json& out)
		{
			NeedModel();

			const std::string bone = in.value("part", g->selected);
			const HitboxData* found = FindData(bone);
			if (found == nullptr) Fail("no part is on bone '" + bone + "'");

			const std::string handle = in.at("handle").get<std::string>();
			const glm::vec2 from = ReadPixel(in.at("from")), to = ReadPixel(in.at("to"));
			HitboxData data;
			if (DragHandle(ViewPart(*found), handle, g->camera, from, to, data) == false)
				Fail("part '" + bone + "' has no handle '" + handle + "'");

			if (bone == g->selected)
			{
				g->edited = data;
				g->dragged = handle;
				g->mouse = to;
			}

			out["hitbox"] = data;
		}

		// ---------------------------------------------------------------------------------------------------------
		// Drawing

		// Nothing up to 3 cm, then over orange to red at 30 cm.
		glm::vec3 DistanceTint(float distance)
		{
			const glm::vec3 near(1.0f), middle(1.0f, 0.70f, 0.40f), far(1.0f, 0.42f, 0.36f);
			const float part = std::clamp((distance - 0.03f) / 0.27f, 0.0f, 1.0f);
			return part < 0.5f ? glm::mix(near, middle, part * 2.0f) : glm::mix(middle, far, part * 2.0f - 1.0f);
		}

		// How much of a part is in front of the others.
		float Seen(const PartView& part)
		{
			const glm::vec3 centre = part.Centre();
			std::vector<glm::vec3> points = part.Corners();
			points.push_back(centre);

			int seen = 0;
			for (const glm::vec3& point : points)
			{
				const glm::vec3 inside = glm::mix(centre, point, 0.7f);
				const Physics::HitResult hit = Physics::LineTrace(g->camera.position, inside, BodyType::HitBox);
				if (hit.hasHit == false || hit.hitboxName == part.data.boneName) ++seen;
			}
			return static_cast<float>(seen) / points.size();
		}

		void DrawHit()
		{
			const float age = g->simulated - g->hitShownFrom;
			if (g->lastHit.valid == false || age < 0.0f || age > HitSeconds) return;

			const Body* body = g->mesh->FindHitboxByName(g->lastHit.bone);
			if (body == nullptr) return;

			const glm::vec3 point = BodyPose(body).ToModel(g->lastHit.local);
			glm::vec2 at, from;
			if (g->camera.Project(point, at) == false) return;

			PreviewOverlay& overlay = *g->overlay;
			const float strength = std::min(1.0f, (HitSeconds - age) * 4.0f);

			std::vector<glm::vec2> ring;
			for (int i = 0; i < 32; ++i)
				ring.push_back(at + glm::vec2(std::cos(i * glm::pi<float>() / 16.0f), std::sin(i * glm::pi<float>() / 16.0f)) * 11.0f * overlay.Unit());
			overlay.Path(ring, Paint::Faded(Paint::Dark, strength), 4.6f, true);
			overlay.Path(ring, Paint::Faded(Paint::Hover, strength), 2.4f, true);
			overlay.Handle(at, 3.6f, Paint::Faded(Paint::Hover, strength));

			// A hit that comes from the camera has no length in the picture: the ring alone shows it.
			const float length = 120.0f * overlay.Unit() * g->camera.PixelSize(point);
			if (g->camera.Project(point - g->lastHit.direction * length, from) && glm::distance(from, at) > 40.0f * overlay.Unit())
				overlay.Arrow(from, at + glm::normalize(from - at) * 13.0f * overlay.Unit(), Paint::Faded(Paint::Hover, strength), 3.6f);

			overlay.Label(at, g->lastHit.bone);
		}

		void DrawShadows()
		{
			std::vector<ContactShadow> shadows;
			for (const HitboxData& data : g->mesh->metaData.hitboxes)
			{
				const std::vector<glm::vec3> corners = ViewPart(data).Corners();
				glm::vec3 low = corners.front(), high = corners.front();
				for (const glm::vec3& corner : corners)
				{
					low = glm::min(low, corner);
					high = glm::max(high, corner);
				}
				shadows.push_back({ glm::vec3((low.x + high.x) * 0.5f, low.y + 0.05f, (low.z + high.z) * 0.5f), std::max(high.x - low.x, high.z - low.z) * 0.75f });
			}
			g->look.Shadows(g->place, shadows);
		}

		void Draw()
		{
			DebugDraw::ClearCommands();

			LightTheStage(g->camera);

			PreviewOverlay& overlay = *g->overlay;
			overlay.Begin(g->camera);
			if (g->beside)
			{
				// Two who look the same: which one is which.
				const std::pair<const PreviewMesh*, const char*> two[] = { { g->mesh, "Graph" }, { g->beside, "Old animator" } };
				for (const auto& [mesh, name] : two)
					if (glm::vec2 at; g->camera.Project(mesh->Position, at))
						overlay.Name(at + glm::vec2(0.0f, 20.0f) * overlay.Unit(), name);
			}
			if (g->mesh == nullptr) return;

			DrawShadows();

			const std::vector<HitboxData>& parts = g->mesh->metaData.hitboxes;
			const bool testing = g->mode != Mode::Animation;
			const HitboxData* selected = SelectedData();
			const bool busy = g->dragged.empty() == false;

			// The other side follows a drag at once.
			HitboxData mirrored;
			const bool follows = selected && busy && g->both && MirrorData(g->edited, mirrored);

			std::vector<std::pair<std::string, glm::vec3>> tints;
			if (testing)
			{
				const std::vector<RigidTransform> target = TargetBones();
				for (const HitboxData& data : parts)
					tints.push_back({ data.boneName, DistanceTint(glm::distance(ViewPart(data).bone.position, target[g->model->FindBone(data.boneName)].position)) });

				// Fingers and other bones without a part go with the part they hang on.
				for (int bone = 0; bone < static_cast<int>(g->model->bones.size()); ++bone)
				{
					int owner = bone;
					while (owner >= 0 && FindData(g->model->bones[owner].name) == nullptr)
						owner = g->model->bones[owner].parent;
					if (owner < 0 || owner == bone) continue;
					for (size_t i = 0; i < parts.size(); ++i)
						if (parts[i].boneName == g->model->bones[owner].name)
							tints.push_back({ g->model->bones[bone].name, tints[i].second });
				}
			}
			g->mesh->SetBoneColors(tints);

			const std::string hovered = g->hovering && busy == false && g->hoveredHandle.empty() ? g->hoveredPart : std::string();

			// The limits of a joint are read against the limb, without the boxes of the others.
			if (testing == false && g->drawBoxes && (selected == nullptr || g->tool != Tool::Limits))
			{
				std::vector<std::pair<float, PartView>> ordered;
				for (const HitboxData& data : parts)
					if (data.boneName != g->selected && data.boneName != hovered)
					{
						PartView part = ViewPart(data);
						if (follows && data.boneName == mirrored.boneName) part.data = mirrored;
						ordered.push_back({ glm::distance(part.Centre(), g->camera.position), part });
					}
				std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

				for (const auto& [distance, part] : ordered)
					DrawBox(overlay, g->camera, part, selected ? BoxLook::Back : BoxLook::Calm, Seen(part));
			}

			if (hovered.empty() == false && hovered != g->selected && FindData(hovered))
				DrawBox(overlay, g->camera, ViewPart(*FindData(hovered)), BoxLook::Hovered, 1.0f);

			if (selected)
			{
				const PartView before = ViewPart(*selected);
				PartView part = before;
				if (busy) part.data = g->edited;

				DrawBox(overlay, g->camera, part, g->tool == Tool::Limits ? BoxLook::Back : BoxLook::Selected, 1.0f);
				if (g->tool == Tool::Limits) DrawLimits(overlay, g->camera, part);

				const std::string handle = busy ? g->dragged : g->hovering ? g->hoveredHandle : std::string();
				DrawHandles(overlay, part, g->tool, HandlesOf(part, g->tool, g->camera), handle);
				if (handle.empty() == false)
					overlay.Label(g->mouse, HandleValue(before.data, part, handle));
			}

			if (g->grab.bone.empty() == false)
			{
				glm::vec2 from, to;
				if (g->camera.Project(BodyPose(g->mesh->FindHitboxByName(g->grab.bone)).ToModel(g->grab.local), from) && g->camera.Project(g->grab.target, to))
				{
					overlay.Line(from, to, Paint::Dark, 4.6f);
					overlay.Line(from, to, Paint::Hover, 2.4f);
					overlay.Handle(from, 3.6f, Paint::Hover);
					overlay.Handle(to, 5.8f, Paint::Hover);
				}
			}

			DrawHit();

			if (hovered.empty() == false && g->grab.bone.empty())
				overlay.Label(g->mouse, hovered);
		}

		// ---------------------------------------------------------------------------------------------------------
		// The graph

		void SetBeside(bool on)
		{
			if (g->beside)
			{
				g->stage->Drawables = { g->mesh, g->ghost };
				delete g->beside;
				g->beside = nullptr;
			}
			if (g->graph.SetRival(on, g->stage) == false) Fail("the game has no other way to animate this character");
			if (on == false) return;

			g->beside = MakeMesh(g->model->path);
			g->beside->CoverUntextured();        // the model is that of both, and loading it again looked for its textures again
			g->beside->ColorTexture = PlainTexture();
			g->beside->Color = Clay;
			g->beside->Position = g->mesh->Position + MathHelper::GetRightVector(glm::vec3(0.0f)) * 1.1f;
			g->stage->Drawables.push_back(g->beside);
			ShowPose();
		}

		void RunGraph(const json& in, json& out)
		{
			if (in.value("on", true) == false)
			{
				if (g->graph.IsRunning() == false) return;
				SetBeside(false);
				g->graph.Drop();
				g->look.Walk(glm::vec3(0.0f));
				SnapPose();
				return;
			}

			const bool first = g->graph.IsRunning() == false;
			g->graph.Read(in, out);
			if (g->mesh == nullptr || g->model->path != g->graph.Model())
			{
				json loaded;
				Load({ { "model", g->graph.Model() } }, loaded);
			}
			if (g->mode != Mode::Animation)
			{
				g->mode = Mode::Animation;
				ApplyMode();
			}
			g->rest = false;
			SnapPose();
			if (first) g->playing = true;
		}

		void NeedGraph()
		{
			if (g->graph.IsRunning() == false) Fail("no graph is running");
		}

		// ---------------------------------------------------------------------------------------------------------
		// Commands

		void SetCamera(const json& in, json& out)
		{
			PreviewCamera camera = g->camera;   // kept only when all of it makes sense
			if (in.contains("target")) camera.target = ReadVector(in.at("target"));

			if (in.contains("position"))
				camera.position = ReadVector(in.at("position"));
			else if (in.contains("yaw") || in.contains("pitch") || in.contains("distance"))
			{
				const glm::vec3 arm = camera.position - camera.target;
				const float distance = std::max(0.1f, in.value("distance", glm::length(arm)));
				const float yaw = glm::radians(in.value("yaw", glm::degrees(std::atan2(arm.x, arm.z))));
				const float pitch = glm::radians(std::clamp(in.value("pitch", glm::degrees(std::asin(std::clamp(arm.y / std::max(0.001f, glm::length(arm)), -1.0f, 1.0f)))), -89.0f, 89.0f));
				camera.position = camera.target + glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)) * distance;
			}

			if (glm::distance(camera.position, camera.target) < 0.01f) Fail("the camera is on its target");
			g->camera = camera;
			camera.Apply();

			out["position"] = Vector(camera.position);
			out["target"] = Vector(camera.target);
		}

		// The mouse moves the camera around its target, or both of them, by pixels.
		void MoveCamera(const std::string& command, const json& in)
		{
			const glm::vec3 arm = g->camera.position - g->camera.target;
			const float distance = std::max(0.01f, glm::length(arm));

			if (command == "zoom")
			{
				g->camera.position = g->camera.target + arm / distance * std::clamp(distance * std::pow(0.88f, in.at("steps").get<float>()), 0.15f, 40.0f);
				g->camera.Apply();
				return;
			}

			const glm::vec2 by = ReadPixel(in.at("by"));
			const float yaw = std::atan2(arm.x, arm.z), pitch = std::asin(std::clamp(arm.y / distance, -1.0f, 1.0f));

			if (command == "orbit")
			{
				const float scale = glm::pi<float>() * 1.4f / PreviewCamera::ScreenSize().y;
				const float turned = yaw - by.x * scale, raised = std::clamp(pitch + by.y * scale, -1.5f, 1.5f);
				g->camera.position = g->camera.target + glm::vec3(std::sin(turned) * std::cos(raised), std::sin(raised), std::cos(turned) * std::cos(raised)) * distance;
			}
			else
			{
				const glm::vec3 right(std::cos(yaw), 0.0f, -std::sin(yaw));
				const glm::vec3 up = glm::cross(arm / distance, right);
				const glm::vec3 move = (up * by.y - right * by.x) * g->camera.PixelSize(g->camera.target);
				g->camera.position += move;
				g->camera.target += move;
			}
			g->camera.Apply();
		}

		void SetPlace(const json& in)
		{
			const std::string name = in.at("name").get<std::string>();
			const glm::vec3 forward = g->model ? g->model->Forward() : glm::vec3(0.0f, 0.0f, 1.0f);

			if (g->place.Set(name, forward) == false) Fail("unknown place '" + name + "'");
			g->look.Build(*g->scenery, g->place);

			if (g->mesh)
			{
				g->mesh->Position = g->ghost->Position = glm::vec3(0.0f, g->place.standHeight, 0.0f);
				if (g->beside) g->beside->Position = g->mesh->Position + MathHelper::GetRightVector(glm::vec3(0.0f)) * 1.1f;
				Rebuild();
				FrameCamera("", 35.0f, 9.0f);
			}
		}

		// The picture's size, for a preview without a window of its own to drag.
		void SetSize(const json& in)
		{
			const int width = in.at("width").get<int>(), height = in.at("height").get<int>();
			if (width < 64 || height < 64 || width > 7680 || height > 4320) Fail("the size is 64 x 64 to 7680 x 4320");
			SDL_SetWindowFullscreen(EngineMain::MainInstance->Window, 0);   // the game's settings may have set it
			SDL_SetWindowSize(EngineMain::MainInstance->Window, width, height);
			EngineMain::MainInstance->UpdateScreenSize();
		}

		void SetView(const json& in)
		{
			// Everything is read before anything changes.
			std::string bone = g->selected;
			Tool tool = g->tool;

			if (in.contains("select"))
			{
				NeedModel();
				bone = in.at("select").get<std::string>();
				if (bone.empty() == false && FindData(bone) == nullptr) Fail("no part is on bone '" + bone + "'");
			}
			if (in.contains("tool"))
			{
				const std::string name = in.at("tool").get<std::string>();
				const auto found = std::find(std::begin(ToolNames), std::end(ToolNames), name);
				if (found == std::end(ToolNames)) Fail("unknown tool '" + name + "'");
				tool = static_cast<Tool>(found - std::begin(ToolNames));
			}
			const bool boxes = in.value("boxes", g->drawBoxes);
			const bool ghost = in.value("ghost", g->drawGhost);
			const bool both = in.value("both", g->both);

			g->selected = bone;
			g->tool = tool;
			g->drawBoxes = boxes;
			g->drawGhost = ghost;
			g->both = both;
			g->hoveredHandle.clear();
			DropDrag();
			ShowGhost();
		}

		void Run(const std::string& command, const json& in, json& out)
		{
			if (command == "load") Load(in, out);
			else if (command == "apply") Apply(in, out);
			else if (command == "change") Change(in, out);
			else if (command == "check") Check(out);
			else if (command == "state") State(out);
			else if (command == "now") Now(out);
			else if (command == "contacts") Contacts(in, out);
			else if (command == "api") out["api"] = DescribeAnimApi();
			else if (command == "graph") RunGraph(in, out);
			else if (command == "graphNow")
			{
				NeedGraph();
				g->graph.Now(in, out);
			}
			else if (command == "graphSet")
			{
				NeedGraph();
				g->graph.Set(in.at("values"));
			}
			else if (command == "graphPlay")
			{
				NeedGraph();
				g->graph.Play(in);
			}
			else if (command == "graphMontage")
			{
				NeedGraph();
				g->graph.Watch(in);
				SnapPose();
			}
			else if (command == "graphStop")
			{
				NeedGraph();
				g->graph.Stop(in.at("slot").get<std::string>());
			}
			else if (command == "beside")
			{
				NeedGraph();
				SetBeside(in.value("on", true));
			}
			else if (command == "loop") SetLoop(in.value("on", true));
			else if (command == "place") SetPlace(in);
			else if (command == "camera") SetCamera(in, out);
			else if (command == "orbit" || command == "pan" || command == "zoom") MoveCamera(command, in);
			else if (command == "clip")
			{
				NeedModel();
				const std::string name = in.at("name").get<std::string>();
				if (g->model->ClipDuration(name) <= 0.0f) Fail("the model has no clip '" + name + "'");
				PlayClip(name, in.value("loop", true));
				SnapPose();
			}
			else if (command == "play")
			{
				NeedModel();
				// A clip that ran out starts over.
				if (g->clip.empty() == false && g->mesh->IsAnimationPlaying() == false)
				{
					const float time = g->mesh->GetAnimationTime();
					PlayClip(g->clip, g->loop);
					SetClipTime(time >= g->mesh->GetAnimationDuration() - 0.001f ? 0.0f : time);
				}
				g->rest = false;
				g->playing = true;
			}
			else if (command == "pause") g->playing = false;
			else if (command == "step")
			{
				NeedModel();
				const int frames = in.value("frames", 1);
				if (frames < 1 || frames > 3600) Fail("frames is 1 to 3600");
				for (int i = 0; i < frames; ++i)
					Advance();
			}
			else if (command == "time")
			{
				NeedModel();
				g->rest = false;
				SetClipTime(in.at("time").get<float>());
				SnapPose();
				out["time"] = Round(g->clip.empty() ? 0.0f : g->mesh->GetAnimationTime());
			}
			else if (command == "speed")
			{
				const float speed = in.at("speed").get<float>();
				if (speed < 0.0f || speed > 4.0f) Fail("speed is 0 to 4");
				g->speed = speed;
			}
			else if (command == "rest")
			{
				NeedModel();
				g->rest = in.value("on", true);
				if (g->rest) g->playing = false;
				SnapPose();
			}
			else if (command == "mode")
			{
				NeedModel();
				const std::string name = in.at("mode").get<std::string>();
				if (name == "reactions") Fail("reactions are not available yet");

				const auto found = std::find(std::begin(ModeNames), std::end(ModeNames), name);
				if (found == std::end(ModeNames)) Fail("unknown mode '" + name + "'");

				g->strength = std::clamp(in.value("strength", g->strength), 0.0f, 1.0f);
				g->mode = static_cast<Mode>(found - std::begin(ModeNames));
				ApplyMode();
			}
			else if (command == "reset")
			{
				NeedModel();
				Rebuild();
			}
			else if (command == "view") SetView(in);
			else if (command == "size") SetSize(in);
			else if (command == "frame")
			{
				NeedModel();
				const std::string bone = in.value("part", std::string());
				if (bone.empty() == false && FindData(bone) == nullptr) Fail("no part is on bone '" + bone + "'");
				if (in.value("keep", false))
				{
					// From where the camera looks now.
					const glm::vec3 arm = glm::normalize(g->camera.position - g->camera.target), forward = g->model->Forward();
					FrameCamera(bone, glm::degrees(std::atan2(arm.x, arm.z) - std::atan2(forward.x, forward.z)),
						std::clamp(glm::degrees(std::asin(std::clamp(arm.y, -1.0f, 1.0f))), -85.0f, 85.0f));
				}
				else FrameCamera(bone, in.value("yaw", 35.0f), std::clamp(in.value("pitch", 9.0f), -85.0f, 85.0f));
				out["position"] = Vector(g->camera.position);
				out["target"] = Vector(g->camera.target);
			}
			else if (command == "hover") Hover(in, out);
			else if (command == "push" || command == "shoot") PushOrShoot(command, in, out);
			else if (command == "repeat") Repeat(out);
			else if (command == "grab") Hold(in, out);
			else if (command == "grabMove") HoldMove(in, out);
			else if (command == "release")
			{
				g->grab = Grab();
				DropDrag();
			}
			else if (command == "pick") Pick(in, out);
			else if (command == "drag") Drag(in, out);
			else if (command == "quit")
			{
				SDL_Event event = {};
				event.type = SDL_QUIT;
				SDL_PushEvent(&event);
			}
			else Fail("unknown command '" + command + "'");
		}

		void Answer(const json& out)
		{
			std::cout << "[anim_preview] " << out.dump(-1, ' ', false, json::error_handler_t::replace) << std::endl;
		}

		void Command(const std::vector<std::string>& args)
		{
			json out = { { "ok", false } };

			try
			{
				if (args.empty()) Fail("usage: anim <command> [json]");

				out["cmd"] = args[0];

				std::string text = Console::Get().CurrentArgumentText();
				const size_t space = text.find(' ');
				text = space == std::string::npos ? std::string() : text.substr(space + 1);

				json in = json::object();
				if (text.find_first_not_of(' ') != std::string::npos)
				{
					in = json::parse(text, nullptr, false);
					if (in.is_discarded() || in.is_object() == false) Fail("the arguments are not a JSON object");
				}
				if (in.contains("id")) out["id"] = in["id"];

				Run(args[0], in, out);
				out["ok"] = true;
			}
			catch (const std::exception& error)
			{
				// The text of an error of the JSON library can come out empty here.
				const std::string text = error.what();
				out["error"] = text.empty() ? "an argument is missing or of the wrong type" : text;
			}

			Answer(out);
		}

		bool Frame()
		{
			const Uint64 counter = SDL_GetPerformanceCounter();
			const float elapsed = g->lastCounter == 0 ? 0.0f
				: std::min(0.25f, static_cast<float>(static_cast<double>(counter - g->lastCounter) / SDL_GetPerformanceFrequency()));
			g->lastCounter = counter;

			if (g->announced == false)
			{
				g->announced = true;
				g->overlay = std::make_unique<PreviewOverlay>();
				UsePlainPicture(*g->overlay);
				g->stage = new PreviewStage();
				g->scenery = new PreviewStage();
				Level::Current->AddEntity(g->stage);
				Level::Current->AddEntity(g->scenery);
				g->place.Set("flat", glm::vec3(0.0f, 0.0f, 1.0f));
				g->look.Build(*g->scenery, g->place);
				g->camera.Apply();
				Answer({ { "ok", true }, { "cmd", "ready" } });
			}

			if (g->playing && g->mesh)
			{
				g->accumulator += elapsed * g->speed;
				for (int i = 0; i < 16 && g->accumulator >= StepSeconds; ++i)
				{
					g->accumulator -= StepSeconds;
					Advance();
				}
			}
			else
				g->accumulator = 0.0f;

			Camera::FOV = FieldOfView;
			g->camera.Apply();
			Draw();

			SetDelta(elapsed);
			Level::Current->AddPendingLevelObjects();
			Level::Current->PreFinalize();   // what a game's update ends with: the meshes read their places and lights
			EngineMain::MainInstance->RunFinishFrame();
			return true;
		}
	}

	void InitPreviewFromArguments()
	{
		EngineMain* engine = EngineMain::MainInstance;
		if (engine == nullptr || engine->Arguments.count("anim_preview") == 0 || g != nullptr) return;

		g = new Session();
		Time::TargetFrameRate = 60.0;
		Time::TargetFrameTime = 1.0 / 60.0;

		Console::Get().RegisterCommand({ "anim", "anim <command> [json] - the animation preview (-anim_preview)", Command });
		engine->FrameHook = Frame;
	}
}
