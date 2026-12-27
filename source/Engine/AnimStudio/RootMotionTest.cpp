#include "GraphTest.h"

#include <memory>

#include "../AnimGraph/AnimInstance.h"
#include "../AssetRegistry.h"
#include "../FileSystem/FileSystem.h"
#include "../SkeletalMesh.hpp"
#include "GraphTestTools.h"

using nlohmann::json;

namespace AnimStudio
{
	namespace
	{
		// A clip that does nothing but move the root, so that what has to come out is known. It is put among those of the model
		// for as long as the checks run; the data stays, as skeletons that were built with it may be around.
		struct RootClip
		{
			roj::EvaluatableClip clip;
			std::vector<float> times = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
			std::vector<glm::vec3> places;
			std::vector<glm::quat> turns;
		};

		// One second in which the root goes `move` and turns `yaw` degrees, evenly, both as seen by the character.
		void Give(roj::SkinnedModel& model, const AnimSkeleton& skeleton, const char* name, const glm::vec3& move, float yaw)
		{
			static std::vector<std::unique_ptr<RootClip>> kept;
			RootClip& own = *kept.emplace_back(std::make_unique<RootClip>());

			const int root = skeleton.rootBone;
			BoneTransform above;
			for (int bone = skeleton.parents[root]; bone >= 0; bone = skeleton.parents[bone]) above = skeleton.rest[bone] * above;
			const glm::quat back = glm::inverse(above.rotation);
			for (const float time : own.times)
			{
				own.places.push_back(skeleton.rest[root].position + back * (move * time) / above.scale);
				own.turns.push_back(glm::normalize(back * glm::angleAxis(glm::radians(yaw) * time, glm::vec3(0, 1, 0)) * above.rotation * skeleton.rest[root].rotation));
			}

			own.clip.name = name;
			own.clip.duration = 1.0f;
			own.clip.ticksPerSec = 1.0f;
			own.clip.boneCount = static_cast<uint16_t>(model.skeleton.boneCount);
			own.clip.tracks = new roj::BoneTrack[model.skeleton.boneCount]();
			roj::BoneTrack& track = own.clip.tracks[skeleton.inModel[root]];
			track.posTimes = own.times;
			track.posValues = own.places;
			track.rotTimes = own.times;
			track.rotValues = own.turns;
			model.clips[name] = &own.clip;
		}

		class RootMotionTest
		{
		public:

			RootMotionTest(const std::string& path, const CheckFunction& to) : check(to)
			{
				folder = path.substr(0, path.find_last_of('/') + 1);
				file = json::parse(FileSystemEngine::ReadFile(path), nullptr, false);
				if (file.is_object() == false) return;
				file.erase("functions");
				model = file.value("model", std::string());
				file.erase("clipsFrom");
				before = json::parse(FileSystemEngine::ReadFile(model + ".skmm"), nullptr, false);
				skeleton = AnimSkeleton::Of(model);
			}

			void Run()
			{
				roj::SkinnedModel* source = AssetRegistry::GetSkinnedAnimationFromFile(model);
				if (skeleton == nullptr || source == nullptr || before.is_object() == false) return check(false, "root_motion", "the model does not load");
				if (skeleton->rootBone < 0) return check(false, "root_motion", model + " has no bone \"root\"");

				Give(*source, *skeleton, "rm_forward", { 0, 0, 2 }, 0.0f);
				Give(*source, *skeleton, "rm_side", { 1, 0, 0 }, 0.0f);
				Give(*source, *skeleton, "rm_turn", { 0, 0, 1 }, 90.0f);
				json meta = before;
				meta["slots"] = json::array({ "Action", "Other" });
				AnimSkeleton::UseMeta(model, meta);
				skeleton = AnimSkeleton::Of(model);

				OwnClips();
				Alone();
				BlendOuts();
				SlotAfterSlot();
				Blends();
				Switches();
				Settings();

				for (const char* name : { "rm_forward", "rm_side", "rm_turn" }) source->clips.erase(hashed_string(name));
				AnimSkeleton::UseMeta(model, json::object());
				AnimSkeleton::UseMeta(model, before);
			}

		private:

			const CheckFunction& check;
			std::string folder, model;
			json file, before;
			std::shared_ptr<const AnimSkeleton> skeleton;

			struct Moved
			{
				glm::vec3 position = glm::vec3(0.0f);
				glm::quat turn = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				float rootAway = 0.0f;   // the most the root of a pose was away from its place
			};

			struct Shown
			{
				std::shared_ptr<const AnimGraphAsset> graph;
				std::unique_ptr<AnimInstance> anim = std::make_unique<AnimInstance>();
				glm::mat4 world = glm::mat4(1.0f);
				Moved moved;

				// Pulls after every frame and puts the way together as a game would.
				void Run(float seconds, float step = 1.0f / 60.0f, bool shows = false)
				{
					for (int i = 0, count = static_cast<int>(std::round(seconds / step)); i < count; ++i)
					{
						anim->Update(step, world);
						const MathHelper::Transform now = anim->PullRootMotion();
						moved.position += moved.turn * now.Position;
						moved.turn = glm::normalize(moved.turn * now.RotationQuaternion);
						if (shows == false) continue;
						const Pose& pose = anim->GetPose();
						const int root = pose.skeleton->rootBone;
						moved.rootAway = std::max({ moved.rootAway, glm::distance(pose.local[root].position, pose.skeleton->rest[root].position),
							DegreesBetween(pose.local[root].rotation, pose.skeleton->rest[root].rotation) / 90.0f });
					}
				}
			};

			static json Node(const char* id, const char* type, json fields = json::object())
			{
				fields["id"] = id;
				fields["type"] = type;
				return fields;
			}
			static json Slot(const char* id, const char* input, const char* name, float blendOut = 0.0f, const char* kind = "Inertia")
			{
				return Node(id, "Slot", { { "pose", input }, { "name", name }, { "blendIn", 0.0f }, { "blendOut", blendOut }, { "blend", { { "kind", kind }, { "curve", "Linear" } } } });
			}

			std::unique_ptr<Shown> Show(const json& nodes, const char* output, const json& montages = json::object()) const
			{
				json small = file;
				small["graph"] = { { "nodes", nodes }, { "output", output } };
				small["variables"] = json::array({ { { "name", "flag" }, { "type", "bool" } } });
				small["montages"] = montages;
				small["slots"] = json::array({ "Action", "Other" });
				small["blendSpaces"] = json::object();
				auto shown = std::make_unique<Shown>();
				shown->graph = AnimGraphAsset::Read(small, folder, "small");
				shown->anim->Use(shown->graph);
				return shown;
			}

			std::unique_ptr<Shown> InSlot(float blendOut = 0.0f, const char* kind = "Inertia", const json& montages = json::object()) const
			{
				return Show(json::array({ Node("rest", "RestPose"), Slot("slot", "rest", "Action", blendOut, kind) }), "slot", montages);
			}

			static PlaySettings In(const char* slot)
			{
				PlaySettings settings;
				settings.slot = slot;
				return settings;
			}

			void Expect(const char* name, const Moved& moved, const glm::vec3& position, float yaw, float within = 0.002f)
			{
				const float turned = DegreesBetween(moved.turn, glm::angleAxis(glm::radians(yaw), glm::vec3(0, 1, 0)));
				check(glm::distance(moved.position, position) <= within && turned <= 0.2f && moved.rootAway < 0.001f, name,
					Text("moved %.3f %.3f %.3f, off by %.1f deg; the root of the pose away %.4f (expected %.3f %.3f %.3f, %.0f deg)",
						moved.position.x, moved.position.y, moved.position.z, turned, moved.rootAway, position.x, position.y, position.z, yaw));
			}

			// The clips of the model itself that move the root, with the bones above it as the file has them: the character ends
			// up where the root of the clip does.
			void OwnClips()
			{
				std::string report;
				int wrong = 0;
				for (int clip = 0; clip < static_cast<int>(skeleton->clips.size()); ++clip)
				{
					const AnimClip& own = skeleton->clips[clip];
					if (own.name.starts_with("rm_") || skeleton->MovesRoot(clip) == false) continue;

					const BoneTransform from = skeleton->Sample(clip, 0.0f, false).GetModel(skeleton->rootBone), to = skeleton->Sample(clip, own.length, false).GetModel(skeleton->rootBone);
					auto shown = InSlot();
					shown->anim->PlayClip(own.name);
					shown->Run(own.length + 0.2f, 1.0f / 60.0f, true);

					const glm::vec3 expected = to.position - from.position, moved = shown->moved.position;
					wrong += glm::distance(expected, moved) > 0.01f || shown->moved.rootAway > 0.001f;
					report += Text(" %s %.2f %.2f %.2f (the root goes %.2f %.2f %.2f);", own.name.c_str(), moved.x, moved.y, moved.z, expected.x, expected.y, expected.z);
				}
				check(wrong == 0, "root_motion_own_clips", report.empty() ? std::string("none of them moves the root") : report);
			}

			void Alone()
			{
				for (const float step : { 1.0f / 200.0f, 1.0f / 60.0f, 0.1f, 0.3f })
					for (const bool shows : { false, true })
					{
						auto shown = InSlot();
						shown->anim->PlayClip("rm_forward");
						shown->Run(1.5f, step, shows);
						Expect("root_motion_montage", shown->moved, { 0, 0, 2 }, 0.0f);
					}

				// Going and turning at once: the steps add up to where the clip ends, however long they are.
				for (const float step : { 1.0f / 200.0f, 0.3f })
				{
					auto shown = InSlot();
					shown->anim->PlayClip("rm_turn");
					shown->Run(1.5f, step, true);
					Expect("root_motion_turn", shown->moved, { 0, 0, 1 }, 90.0f);
				}

				// Two clips behind each other: the cut between them takes the character nowhere.
				auto two = InSlot(0.0f, "Inertia", { { "twice", { { "clips", { { { "clip", "rm_forward" } }, { { "clip", "rm_forward" }, { "from", 0.5 } } } } } } });
				two->anim->Play("twice");
				two->Run(2.0f, 0.07f, true);
				Expect("root_motion_cut", two->moved, { 0, 0, 3 }, 0.0f);

				PlaySettings loop;
				loop.loop = true;
				auto round = InSlot();
				round->anim->PlayClip("rm_forward", loop);
				round->Run(2.5f, 0.1f);
				Expect("root_motion_loop", round->moved, { 0, 0, 5 }, 0.0f);
			}

			// A montage that goes out counts by its weight: all of 1.6 m up to the blend, then about half of the last 0.4 m.
			void BlendOuts()
			{
				for (const char* kind : { "Inertia", "CrossFade" })
				{
					auto off = InSlot(0.2f, kind), on = InSlot(0.2f, kind);
					off->anim->PlayClip("rm_forward");
					on->anim->PlayClip("rm_forward");
					off->Run(1.5f);
					on->Run(1.5f, 1.0f / 60.0f, true);
					Expect("root_motion_blend_out", off->moved, { 0, 0, 1.8f }, 0.0f, 0.06f);
					check(glm::distance(off->moved.position, on->moved.position) < 0.001f, "root_motion_off_screen",
						Text("%s: %.4f off screen, %.4f on screen", kind, off->moved.position.z, on->moved.position.z));
				}

				auto stopped = InSlot(0.4f);
				stopped->anim->PlayClip("rm_forward");
				stopped->Run(0.5f);
				stopped->anim->StopSlot("Action");
				stopped->Run(1.0f);
				Expect("root_motion_stop", stopped->moved, { 0, 0, 1.4f }, 0.0f, 0.06f);
			}

			void SlotAfterSlot()
			{
				const json nodes = json::array({ Node("rest", "RestPose"), Slot("low", "rest", "Other"), Slot("high", "low", "Action") });
				auto over = Show(nodes, "high");
				over->anim->PlayClip("rm_forward", In("Other"));
				over->anim->PlayClip("rm_side", In("Action"));
				over->Run(1.5f, 1.0f / 60.0f, true);
				Expect("root_motion_slot_over_slot", over->moved, { 1, 0, 0 }, 0.0f, 0.04f);

				// Without motion of its own it still covers the whole body, and so the motion below.
				auto still = Show(nodes, "high", { { "still", { { "slot", "Action" }, { "rootMotion", false }, { "clips", { { { "clip", "rm_side" } } } } } } });
				still->anim->PlayClip("rm_forward", In("Other"));
				still->anim->Play("still");
				still->Run(1.0f, 1.0f / 60.0f, true);
				Expect("root_motion_covered", still->moved, { 0, 0, 0 }, 0.0f, 0.04f);
			}

			void Blends()
			{
				const auto run = [&](const json& last, const char* name, const glm::vec3& expected)
				{
					auto shown = Show(json::array({ Node("rest", "RestPose"), Slot("a", "rest", "Other"), Slot("b", "rest", "Action"), last }), "out");
					shown->anim->PlayClip("rm_forward", In("Other"));
					shown->anim->PlayClip("rm_side", In("Action"));
					shown->Run(1.5f, 1.0f / 60.0f, true);
					Expect(name, shown->moved, expected, 0.0f, 0.04f);
				};
				const auto layered = [](const json& layer) { return Node("out", "LayeredBlend", { { "base", "a" }, { "layers", json::array({ layer }) } }); };

				run(Node("out", "Blend", { { "a", "a" }, { "b", "b" }, { "weight", 0.25f } }), "root_motion_blend", { 0.25f, 0, 1.5f });
				run(layered({ { "pose", "b" }, { "branches", json::array({ { { "bone", skeleton->names[skeleton->BoneCount() - 1] } } }) } }), "root_motion_layer_upper", { 0, 0, 2 });
				run(layered({ { "pose", "b" }, { "branches", json::array({ { { "bone", "root" } } }) } }), "root_motion_layer_root", { 1, 0, 0 });
				run(layered({ { "pose", "b" }, { "weight", 0.5f } }), "root_motion_layer_half", { 0.5f, 0, 1 });
			}

			// The node switches to a pose without the slot: with inertia the motion still goes over, not at once.
			void Switches()
			{
				for (const char* kind : { "Inertia", "CrossFade" })
				{
					const json nodes = json::array({ Node("rest", "RestPose"), Slot("slot", "rest", "Action"),
						Node("out", "BlendByBool", { { "whenTrue", "rest" }, { "whenFalse", "slot" }, { "value", "flag" }, { "toTrue", 0.2f }, { "blend", { { "kind", kind }, { "curve", "Linear" } } } }) });
					auto shown = Show(nodes, "out");
					shown->anim->PlayClip("rm_forward");
					shown->Run(0.5f);
					shown->anim->Set("flag", true);
					shown->Run(1.0f);
					Expect("root_motion_switch", shown->moved, { 0, 0, 1.2f }, 0.0f, 0.06f);
				}
			}

			void Settings()
			{
				PlaySettings mirrored, still;
				mirrored.mirrored = true;
				still.rootMotion = false;

				auto other = InSlot();
				other->anim->PlayClip("rm_side", mirrored);
				other->Run(1.5f, 0.05f, true);
				Expect("root_motion_mirrored", other->moved, { -1, 0, 0 }, 0.0f);

				auto none = InSlot();
				none->anim->PlayClip("rm_forward", still);
				none->Run(1.5f, 0.05f, true);
				Expect("root_motion_off", none->moved, { 0, 0, 0 }, 0.0f);

				// The world the character stands in turns and scales what comes out, and a pull takes all since the last one.
				auto placed = InSlot();
				const glm::mat4 world = glm::translate(glm::vec3(5, 0, 3)) * glm::mat4_cast(glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0))) * glm::scale(glm::vec3(2.0f));
				placed->anim->PlayClip("rm_forward");
				for (int i = 0; i < 30; ++i) placed->anim->Update(0.05f, world);
				const glm::vec3 pulled = placed->anim->PullRootMotion().Position, again = placed->anim->PullRootMotion().Position;
				check(glm::distance(pulled, glm::vec3(4, 0, 0)) < 0.002f && glm::length(again) == 0.0f, "root_motion_world",
					Text("%.3f %.3f %.3f, then %.3f (expected 4 0 0, then nothing)", pulled.x, pulled.y, pulled.z, glm::length(again)));
			}
		};
	}

	void RunRootMotionTest(const std::string& graphPath, const CheckFunction& check)
	{
		RootMotionTest(graphPath, check).Run();
	}
}
