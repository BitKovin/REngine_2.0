#include "GraphTest.h"

#include <functional>
#include <map>
#include <set>

#include "../AnimGraph/AdditiveNodes.h"
#include "../AnimGraph/AnimInstance.h"
#include "../AnimGraph/BoneNodes.h"
#include "../AnimGraph/Nodes.h"
#include "../FileSystem/FileSystem.h"
#include "../MathHelper.hpp"
#include "GraphTestTools.h"

using nlohmann::json;

namespace AnimStudio
{
	namespace
	{
		constexpr float Step = 1.0f / 60.0f;

		class PoseTest
		{
		public:

			PoseTest(const std::string& path, const CheckFunction& to) : check(to)
			{
				folder = path.substr(0, path.find_last_of('/') + 1);
				file = json::parse(FileSystemEngine::ReadFile(path), nullptr, false);
				if (file.is_object() == false) return;
				file.erase("functions");
				model = file.value("model", std::string());
				skeleton = AnimSkeleton::Of(model);
				if (skeleton) meta = json::parse(FileSystemEngine::ReadFile(model + ".skmm"), nullptr, false);
			}

			void Run()
			{
				if (skeleton == nullptr || meta.is_object() == false) return check(false, "poses", "the model does not load");

				AgainstEngine();
				MakeAndApply();
				AdditiveClips();
				AdditivePlaces();
				AdditiveMistakes();
				Moments();
				Chance();
				Blends();
				Sides();
				OneBone();
				Looks();
				Reach();
				Kept();
				Virtual();
				Chain();
				Copies();
				Cached();
			}

		private:

			const CheckFunction& check;
			std::string folder, model;
			json file, meta;
			std::shared_ptr<const AnimSkeleton> skeleton;

			// A graph of a few nodes that runs.
			struct Shown
			{
				std::shared_ptr<const AnimGraphAsset> graph;
				std::unique_ptr<AnimInstance> anim = std::make_unique<AnimInstance>();

				Shown& Run(float seconds)
				{
					for (float at = 0.0f; at < seconds - 0.5f * Step; at += Step) anim->Update(Step), anim->GetPose();
					return *this;
				}
				const Pose& Get() { return anim->GetPose(); }

				std::string Mistakes() const
				{
					std::string all;
					for (const AnimMistake& mistake : graph->mistakes) all += "; " + mistake.where + ": " + mistake.message;
					return all;
				}
			};

			Shown Show(const json& nodes, const char* output, const json& variables = json::array(), const json& functions = json::object()) const
			{
				json small = file;
				if (functions.empty() == false) small["functions"] = functions;
				small["graph"] = { { "nodes", nodes }, { "output", output } };
				if (variables.empty() == false) small["variables"] = variables;
				Shown shown;
				shown.graph = AnimGraphAsset::Read(small, folder, "small");
				shown.anim->Use(shown.graph);
				shown.anim->Update(0.0f);
				shown.anim->GetPose();
				return shown;
			}

			static json Node(const char* id, const char* type, json fields = json::object())
			{
				fields["id"] = id;
				fields["type"] = type;
				return fields;
			}
			static json Moment(const char* id, const char* clip, float time) { return Node(id, "EvaluateClip", { { "clip", clip }, { "time", time } }); }

			Pose Raw(const char* clip, float time) const { return skeleton->Sample(skeleton->FindClip(clip), time, false); }
			static Difference Apart(const Pose& a, const Pose& b) { return Compare(ModelBones(a), ModelBones(b)); }
			static bool Same(const Difference& d, float degrees = 0.1f) { return d.degrees < degrees && d.metres < 0.0005f; }
			static std::string Off(const Difference& d) { return Text("%.3f degrees, %.2f mm", d.degrees, d.metres * 1000.0f); }

			// The .skmm with some clips made additive, as the editor sends it before it is saved.
			struct ChangedClips
			{
				std::string model;
				json before;
				ChangedClips(const PoseTest& test, const std::vector<std::pair<std::string, json>>& clips) : model(test.model), before(test.meta)
				{
					json changed = before;
					for (const auto& [name, additive] : clips)
					{
						json* entry = nullptr;
						for (json& each : changed["animations"]) if (each.value("animationName", std::string()) == name) entry = &each;
						if (entry == nullptr) entry = &changed["animations"].emplace_back(json{ { "animationName", name } });
						(*entry)["additive"] = additive;
					}
					AnimSkeleton::UseMeta(model, changed);
				}
				~ChangedClips() { AnimSkeleton::UseMeta(model, before); }
			};

			// ---- additive

			// The engine has had additive poses for a while: both must do the same. A name that is there twice (the guard's head
			// is a mesh and a bone) is added twice by the engine, so it says nothing.
			void AgainstEngine()
			{
				std::map<std::string, int> uses;
				const std::function<void(const roj::BoneNode&)> count = [&](const roj::BoneNode& bone) { ++uses[bone.name.str()]; for (const roj::BoneNode& child : bone.children) count(child); };
				count(*skeleton->tree);
				int twice = 0;
				for (const std::string& name : skeleton->names) if (uses[name] > 1) ++twice;

				for (const bool mesh : { false, true })
				{
					Difference most;
					std::string where;
					int poses = 0;
					for (const float weight : { 0.0f, 0.35f, 1.0f })
						for (const char* clip : { "pistol_aim", "run", "scared" })
						{
							const Pose target = Raw(clip, 0.2f), reference = Raw("idle", 0.0f), under = Raw("walk", 0.4f);
							const PoseKind kind = mesh ? PoseKind::Mesh : PoseKind::Local;
							const Pose now = Anim::ApplyAdditive(under, Anim::MakeAdditive(target, reference, kind), weight);

							const auto space = mesh ? AnimationPose::AdditiveSpace::Mesh : AnimationPose::AdditiveSpace::Local;
							AnimationPose difference, whole = under.ToAnimationPose();
							AnimationPose::MakeAdditive(difference, skeleton->tree, reference.ToAnimationPose(), target.ToAnimationPose(), space);
							AnimationPose::ApplyAdditiveInPlace(hashed_string(skeleton->names[0]), skeleton->tree, whole, difference, space, weight);

							std::vector<BoneTransform> ours, theirs;
							const Pose engine = skeleton->From(whole);
							for (int i = 0; i < skeleton->BoneCount(); ++i)
							{
								const bool counts = uses[skeleton->names[i]] < 2;
								ours.push_back(counts ? now.local[i] : BoneTransform());
								theirs.push_back(counts ? engine.local[i] : BoneTransform());
							}
							const Difference apart = Compare(ours, theirs);
							if (apart.degrees > most.degrees) where = Text(" (%s, %.2f of %s)", skeleton->names[apart.turned].c_str(), weight, clip);
							most.degrees = std::max(most.degrees, apart.degrees);
							most.metres = std::max(most.metres, apart.metres);
							++poses;
						}
					check(Same(most) && twice < 3, "additive_engine", Text("%s: %d poses against the engine's additive code, without %d bones whose name is there twice: at most %s off%s", mesh ? "mesh" : "local", poses, twice, Off(most).c_str(), where.c_str()));
				}
			}

			void MakeAndApply()
			{
				const auto nodes = [&](const char* space, const char* under, json more = json::object())
				{
					more.update({ { "base", "under" }, { "additive", "made" } });
					return json::array({ Moment("pose", "pistol_aim", 0.2f), Moment("base", "idle", 0.5f), Moment("under", under, 0.5f),
						Node("made", "MakeAdditive", { { "pose", "pose" }, { "base", "base" }, { "space", space } }), Node("sum", "ApplyAdditive", more) });
				};
				const Pose target = Raw("pistol_aim", 0.2f), base = Raw("idle", 0.5f), run = Raw("run", 0.5f);

				// What is taken away and added again is the same; no weight adds nothing.
				Difference back;
				for (const char* space : { "Local", "Mesh" })
				{
					const Difference one = Apart(Show(nodes(space, "idle"), "sum").Get(), target), none = Apart(Show(nodes(space, "idle", { { "weight", 0 } }), "sum").Get(), base);
					back.degrees = std::max({ back.degrees, one.degrees, none.degrees });
					back.metres = std::max({ back.metres, one.metres, none.metres });
				}

				// Over a run: in mesh space a hand is turned from the character by what the aim turns it; in local space from its parent.
				const int hand = skeleton->FindBone("hand_r");
				const glm::quat asked = target.GetModel(hand).rotation * glm::inverse(base.GetModel(hand).rotation);
				const auto turned = [&](const char* space) { return DegreesBetween(Show(nodes(space, "run"), "sum").Get().GetModel(hand).rotation * glm::inverse(run.GetModel(hand).rotation), asked); };
				const float mesh = turned("Mesh"), local = turned("Local");
				check(Same(back) && mesh < 0.1f && local > 1.0f, "additive_nodes", Text("the base and the difference give the pose again (%s off); over a run the hand turns from the character as in the aim: mesh %.2f degrees off, local %.1f", Off(back).c_str(), mesh, local));

				// Only on some bones.
				const Pose arm = Show(nodes("Local", "run", { { "branches", json::array({ { { "bone", "clavicle_r" } } }) } }), "sum").Get(), all = Show(nodes("Local", "run"), "sum").Get();
				const int left = skeleton->FindBone("hand_l"), foot = skeleton->FindBone("foot_l");
				const auto near = [](const BoneTransform& a, const BoneTransform& b) { return DegreesBetween(a.rotation, b.rotation) < 0.1f && glm::distance(a.position, b.position) < 0.0005f; };
				const bool only = near(arm.local[hand], all.local[hand]) && near(arm.local[left], run.local[left]) && near(arm.GetModel(foot), run.GetModel(foot)) && near(all.local[left], run.local[left]) == false;
				check(only, "additive_bones", only ? "with a branch the right arm gets it, the left hand and the feet stay" : "other bones changed too");
			}

			// Clips that are additive by themselves, against every kind of base.
			void AdditiveClips()
			{
				struct Case { const char* name; json additive; Pose base; };
				const float length = skeleton->clips[skeleton->FindClip("pistol_fire")].length, other = skeleton->clips[skeleton->FindClip("walk")].length;
				const float at = length * 0.6f;
				const Case cases[] = {
					{ "a frame of its own", { { "space", "Mesh" }, { "base", "OwnFrame" }, { "time", 0.1 } }, Raw("pistol_fire", 0.1f) },
					{ "a frame of another clip", { { "space", "Local" }, { "base", "OtherFrame" }, { "clip", "pistol_aim" }, { "time", 0.3 } }, Raw("pistol_aim", 0.3f) },
					{ "another clip in step", { { "space", "Local" }, { "base", "OtherClip" }, { "clip", "walk" } }, Raw("walk", other * 0.6f) },
					{ "the rest pose", { { "space", "Mesh" }, { "base", "RestPose" } }, skeleton->RestPose() },
				};
				std::string wrong;
				Difference most;
				for (const Case& each : cases)
				{
					const ChangedClips changed(*this, { { "pistol_fire", each.additive } });
					const PoseKind kind = each.additive["space"] == "Mesh" ? PoseKind::Mesh : PoseKind::Local;
					const Pose should = Anim::ApplyAdditive(Raw("crouch_idle", 0.0f), Anim::MakeAdditive(Raw("pistol_fire", at), each.base, kind));

					// Shown by Evaluate Clip and by Play Clip, which gets there in frames.
					Shown moment = Show(json::array({ Moment("fire", "pistol_fire", at), Moment("under", "crouch_idle", 0), Node("sum", "ApplyAdditive", { { "base", "under" }, { "additive", "fire" } }) }), "sum");
					Shown plays = Show(json::array({ Node("fire", "PlayClip", { { "clip", "pistol_fire" }, { "start", at }, { "rate", 0 } }), Moment("under", "crouch_idle", 0), Node("sum", "ApplyAdditive", { { "base", "under" }, { "additive", "fire" } }) }), "sum");
					for (Shown* shown : { &moment, &plays })
					{
						const Difference apart = Apart(shown->Get(), should);
						if (shown->graph->mistakes.empty() == false || Same(apart) == false) wrong += Text("; %s: %s off%s", each.name, Off(apart).c_str(), shown->Mistakes().c_str());
						most.degrees = std::max(most.degrees, apart.degrees);
						most.metres = std::max(most.metres, apart.metres);
					}
				}
				check(wrong.empty(), "additive_clips", Text("compared with a frame of its own, of another clip, another clip in step, the rest pose: %s off%s", Off(most).c_str(), wrong.c_str()));

				// The clip itself stays what it was as soon as the setting is gone.
				const bool back = AnimSkeleton::Of(model)->clips[skeleton->FindClip("pistol_fire")].kind == PoseKind::Whole;
				const ChangedClips lost(*this, { { "pistol_fire", { { "space", "Mesh" }, { "base", "OtherFrame" }, { "clip", "gone" } } } });
				const Shown told = Show(json::array({ Moment("under", "idle", 0) }), "under");
				check(back && told.graph->mistakes.size() == 1, "additive_clip_mistake", "a base clip that is missing is told" + told.Mistakes());
			}

			// Where else additive clips go: blend spaces and slots.
			void AdditivePlaces()
			{
				const json local = { { "space", "Local" }, { "base", "OtherFrame" }, { "clip", "idle" }, { "time", 0 } };
				const ChangedClips changed(*this, { { "pistol_aim", local }, { "scared", local }, { "pistol_fire", local } });
				const auto now = AnimSkeleton::Of(model);

				const auto space = BlendSpace::Read(json::parse(R"({ "x": { "min": 0, "max": 1 }, "points": [ { "clip": "pistol_aim", "at": [0, 0] }, { "clip": "scared", "at": [1, 0] } ] })"), "additive", *now);
				const auto mixed = BlendSpace::Read(json::parse(R"({ "x": { "min": 0, "max": 1 }, "points": [ { "clip": "pistol_aim", "at": [0, 0] }, { "clip": "walk", "at": [1, 0] } ] })"), "mixed", *now);
				BlendSpacePlayer player;
				player.Update(*space, { 0.0f, 0.0f }, 0.0f, 0.0f);
				const bool spaces = space->mistakes.empty() && space->kind == PoseKind::Local && mixed->mistakes.size() == 1;

				// A shot in a slot is added to what goes in, and the input runs on.
				Shown shown = Show(json::array({ Moment("under", "run", 0.3f), Node("slot", "Slot", { { "pose", "under" }, { "name", "Action" } }) }), "slot");
				shown.anim->PlayClip("pistol_fire", { .slot = "Action", .blendIn = 0.0f, .blendOut = 0.0f });
				shown.Run(0.1f);
				float best = 1e6f;
				for (size_t i = 0; i < shown.graph->slots.size(); ++i)
				{
					const auto& slot = shown.anim->Slot(static_cast<int>(i));
					if (slot.clip < 0) continue;
					const Pose should = Anim::ApplyAdditive(Raw("run", 0.3f), Anim::MakeAdditive(Raw("pistol_fire", slot.time), Raw("idle", 0.0f), PoseKind::Local));
					best = std::min(best, Apart(shown.Get(), should).degrees);
				}
				check(spaces && best < 0.2f, "additive_places", Text("a blend space of additive clips %d (one that mixes both is told: %s); a shot in a slot is added to its input: %.3f degrees off", spaces, mixed->mistakes.empty() ? "NO" : mixed->mistakes[0].c_str(), best));
			}

			void AdditiveMistakes()
			{
				const json made = json::array({ Moment("a", "pistol_aim", 0), Moment("b", "idle", 0), Node("local", "MakeAdditive", { { "pose", "a" }, { "base", "b" } }), Node("mesh", "MakeAdditive", { { "pose", "a" }, { "base", "b" }, { "space", "Mesh" } }) });
				struct { json node; const char* message; } const cases[] = {
					{ Node("x", "ApplyAdditive", { { "base", "a" }, { "additive", "b" } }), "this needs an additive pose" },
					{ Node("x", "ApplyAdditive", { { "base", "local" }, { "additive", "local" } }), "this pose is additive" },
					{ Node("x", "Blend", { { "a", "a" }, { "b", "local" } }), "only one of them is additive" },
					{ Node("x", "Blend", { { "a", "mesh" }, { "b", "local" } }), "different spaces" },
					{ Node("x", "Blend", { { "a", "local" }, { "b", "local" } }), "the result is additive" } };
				std::string wrong;
				for (const auto& each : cases)
				{
					json nodes = made;
					nodes.push_back(each.node);
					Shown shown = Show(nodes, "x");
					bool found = false;
					for (const AnimMistake& mistake : shown.graph->mistakes) found = found || (mistake.node == "x" && mistake.message.find(each.message) != std::string::npos);
					if (found == false || shown.Get().Empty() || shown.Get().kind != PoseKind::Whole) wrong += Text("; \"%s\" is not told%s", each.message, shown.Mistakes().c_str());
				}
				check(wrong.empty(), "additive_mistakes", Text("%d wrong connections are explained at their node, and still show a pose%s", static_cast<int>(std::size(cases)), wrong.c_str()));
			}

			// ---- clips

			void Moments()
			{
				const float length = skeleton->clips[skeleton->FindClip("walk")].length;
				struct { json fields; float at; } const cases[] = {
					{ { { "time", 0.4 } }, 0.4f }, { { { "time", 12 }, { "unit", "Frames" } }, 0.4f }, { { { "time", 0.25 }, { "unit", "Share" } }, length * 0.25f },
					{ { { "time", length + 0.3f } }, length }, { { { "time", length + 0.3f }, { "loop", true } }, 0.3f }, { { { "time", -0.2f }, { "loop", true } }, length - 0.2f } };
				Difference most;
				std::string wrong;
				for (const auto& each : cases)
				{
					json fields = each.fields;
					fields["clip"] = "walk";
					Shown shown = Show(json::array({ Node("clip", "EvaluateClip", fields) }), "clip");
					shown.Run(0.3f);                   // time that passes changes nothing
					const Difference apart = Apart(shown.Get(), Raw("walk", each.at));
					if (Same(apart) == false || shown.graph->mistakes.empty() == false) wrong += "; " + each.fields.dump() + " " + Off(apart) + shown.Mistakes();
					most.degrees = std::max(most.degrees, apart.degrees);
				}
				check(wrong.empty(), "evaluate_clip", Text("seconds, frames, a share of the length, held at the end, going round: at most %.3f degrees off%s", most.degrees, wrong.c_str()));

				// The time comes from a value: the clip follows it back and forth.
				Shown led = Show(json::array({ Node("clip", "EvaluateClip", { { "clip", "walk" }, { "time", "at" } }) }), "clip", json::parse(R"([ { "name": "at", "type": "float" } ])"));
				float off = 0.0f;
				for (const float at : { 0.1f, 0.7f, 0.2f, 0.5f })
				{
					led.anim->Set("at", at);
					led.anim->Update(Step);
					off = std::max(off, Apart(led.Get(), Raw("walk", at)).degrees);
				}

				Shown space = Show(json::array({ Node("space", "EvaluateBlendSpace", { { "space", "walk_run" }, { "x", 0 }, { "y", 0 }, { "time", 0.5 } }) }), "space");
				space.Run(0.2f);
				const float idle = Apart(space.Get(), Raw("idle", skeleton->clips[skeleton->FindClip("idle")].length * 0.5f)).degrees;
				check(led.graph->mistakes.empty() && space.graph->mistakes.empty() && off < 0.1f && idle < 0.1f, "evaluate_time", Text("led by a variable %.3f degrees off, a blend space at half its time %.3f%s", off, idle, space.Mistakes().c_str()));
			}

			void Chance()
			{
				Shown shown = Show(json::array({ Node("some", "RandomClips", { { "rate", 4 }, { "clips", json::array({ { { "clip", "idle" }, { "chance", 3 } }, { { "clip", "scared" } }, { { "clip", "pistol_fire" }, { "least", 2 }, { "most", 2 } } }) } }) }), "some");
				const auto* node = dynamic_cast<const RandomClipsNode*>(shown.anim->Node(0));
				std::set<int> seen;
				int changes = 0, last = -1;
				float jump = 0.0f;
				std::vector<BoneTransform> before;
				for (int i = 0; i < 60 * 120; ++i)
				{
					shown.anim->Update(Step);
					const std::vector<BoneTransform> now = ModelBones(shown.Get());
					if (before.empty() == false) jump = std::max(jump, Compare(now, before).metres);
					before = now;
					if (node->picked != last) ++changes, last = node->picked;
					seen.insert(node->picked);
				}
				check(shown.graph->mistakes.empty() && seen.size() == 3 && changes > 10 && jump < 0.25f, "random_clips", Text("%d of 3 clips played in two minutes, %d changes, at most %.1f cm from one frame to the next%s", static_cast<int>(seen.size()), changes, jump * 100.0f, shown.Mistakes().c_str()));
			}

			// ---- blends

			void Blends()
			{
				const json three = json::array({ Moment("a", "idle", 0), Moment("b", "pistol_aim", 0), Moment("c", "scared", 0) });
				const Pose a = Raw("idle", 0), b = Raw("pistol_aim", 0), c = Raw("scared", 0);
				const auto with = [&three](const json& node) { json nodes = three; nodes.push_back(node); return nodes; };

				Shown half = Show(with(Node("x", "Blend", { { "a", "a" }, { "b", "b" }, { "weight", 0.3 } })), "x");
				const float two = Apart(half.Get(), Anim::Blend(a, b, 0.3f)).degrees;

				const auto multi = [&](float wa, float wb, float wc)
				{
					return Show(with(Node("x", "BlendMulti", { { "poses", json::array({ { { "pose", "a" }, { "weight", wa } }, { { "pose", "b" }, { "weight", wb } }, { { "pose", "c" }, { "weight", wc } } }) } })), "x").Get();
				};
				const float one = Apart(multi(0, 2, 0), b).degrees, pair = Apart(multi(3, 1, 0), Anim::Blend(a, b, 0.25f)).degrees, none = multi(0, 0, 0).Empty() ? 1.0f : 0.0f;

				Shown number = Show(with(Node("x", "BlendByInt", { { "value", "which" }, { "entries", json::array({ { { "pose", "a" } }, { { "pose", "b" } }, { { "pose", "c" } } }) } })), "x", json::parse(R"([ { "name": "which", "type": "int" } ])"));
				float picked = Apart(number.Get(), a).degrees;
				for (const auto& [value, pose] : { std::pair<int, const Pose&>{ 1, b }, { 2, c }, { 9, c }, { -3, a } })
				{
					number.anim->Set("which", value);
					number.Run(0.6f);
					picked = std::max(picked, Apart(number.Get(), pose).degrees);
				}
				const bool clean = half.graph->mistakes.empty() && number.graph->mistakes.empty();
				check(clean && two < 0.1f && one < 0.1f && pair < 0.1f && none == 0.0f && picked < 0.2f, "blends", Text("two by a weight %.3f degrees off, several by their weights %.3f and %.3f, no weight at all still a pose %d, by a number %.3f%s%s",
					two, one, pair, none == 0.0f, picked, half.Mistakes().c_str(), number.Mistakes().c_str()));
			}

			void Sides()
			{
				const std::vector<int> others = Anim::OtherSides(*skeleton);
				const int left = skeleton->FindBone("hand_l"), right = skeleton->FindBone("hand_r"), foot = skeleton->FindBone("foot_l"), footR = skeleton->FindBone("foot_r"), head = skeleton->FindBone("head");
				const bool pairs = others[left] == right && others[right] == left && others[foot] == footR && others[head] == head;

				const Pose pose = Raw("pistol_aim", 0.1f);
				Shown once = Show(json::array({ Moment("a", "pistol_aim", 0.1f), Node("x", "Mirror", { { "pose", "a" } }) }), "x");
				Shown twice = Show(json::array({ Moment("a", "pistol_aim", 0.1f), Node("b", "Mirror", { { "pose", "a" } }), Node("x", "Mirror", { { "pose", "b" } }) }), "x");
				Shown off = Show(json::array({ Moment("a", "pistol_aim", 0.1f), Node("x", "Mirror", { { "pose", "a" }, { "on", false } }) }), "x");

				// The right hand is where the left one was, on the other side; the head looks the other way.
				const auto flipped = [](glm::vec3 at) { return glm::vec3(-at.x, at.y, at.z); };
				float way = 0.0f;
				for (const int bone : { left, right, foot, footR, head }) way = std::max(way, glm::distance(once.Get().GetModel(bone).position, flipped(pose.GetModel(others[bone]).position)));
				const Difference back = Apart(twice.Get(), pose), same = Apart(off.Get(), pose);
				check(pairs && once.graph->mistakes.empty() && way < 0.03f && Same(back, 0.5f) && Same(same), "mirror", Text("sides found by name %d, hands, feet and head are on the other side within %.1f cm, twice is the same again (%s off), switched off nothing changes", pairs, way * 100.0f, Off(back).c_str()));
			}

			// ---- bones

			void OneBone()
			{
				const int hand = skeleton->FindBone("hand_r"), finger = skeleton->parents[hand];
				const Pose pose = Raw("idle", 0.2f);
				const auto change = [&](json fields)
				{
					fields["pose"] = "a";
					fields["bone"] = "hand_r";
					return Show(json::array({ Moment("a", "idle", 0.2f), Node("x", "ModifyBone", fields) }), "x");
				};
				const BoneTransform before = pose.GetModel(hand);
				const json put = { 0.3, 1.2, 0.4 }, by = { 0, 0.1, 0 }, turn = { 30, 0, 0 };

				Shown a = change({ { "move", "Add" }, { "position", by }, { "turn", "Keep" } });
				Shown b = change({ { "move", "Replace" }, { "position", put }, { "turn", "Keep" } });
				Shown c = change({ { "rotation", turn } });
				Shown d = change({ { "rotation", turn }, { "turn", "Replace" }, { "space", "Parent" } });
				Shown e = change({ { "move", "Add" }, { "position", { 0.1, 0, 0 } }, { "turn", "Keep" }, { "space", "Bone" } });
				Shown f = change({ { "turn", "Keep" }, { "grow", "Add" }, { "scale", { 2, 2, 2 } } });

				const glm::quat by30 = Anim::Turn(30, 0, 0);
				const float moved = glm::distance(a.Get().GetModel(hand).position, before.position + glm::vec3(0, 0.1f, 0)), placed = glm::distance(b.Get().GetModel(hand).position, glm::vec3(0.3f, 1.2f, 0.4f));
				const float turned = DegreesBetween(c.Get().GetModel(hand).rotation, by30 * before.rotation), own = DegreesBetween(d.Get().local[hand].rotation, by30);
				const float along = glm::distance(e.Get().GetModel(hand).position, before.position + before.rotation * (before.scale * glm::vec3(0.1f, 0, 0)));
				const float grown = glm::length(f.Get().local[hand].scale / pose.local[hand].scale - glm::vec3(2.0f));
				const bool parentStays = Same(Difference{ DegreesBetween(c.Get().GetModel(finger).rotation, pose.GetModel(finger).rotation), 0.0f });
				const bool clean = a.graph->mistakes.empty() && d.graph->mistakes.empty() && f.graph->mistakes.empty();
				check(clean && moved < 0.001f && placed < 0.001f && turned < 0.1f && own < 0.1f && along < 0.001f && grown < 0.001f && parentStays, "modify_bone",
					Text("moved %.2f mm off, put %.2f mm off, turned about the character %.3f degrees off, set on its parent %.3f, along its own axes %.2f mm, twice as large %d%s", moved * 1000, placed * 1000, turned, own, along * 1000, grown < 0.001f, a.Mistakes().c_str()));
			}

			void Looks()
			{
				const int head = skeleton->FindBone("head");
				const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(5, 0, -3)) * glm::mat4_cast(Anim::Turn(90, 0, 0));
				const auto look = [&](glm::vec3 to, const char* space, float yaw, float pitch)
				{
					json bones = json::array({ { { "bone", "neck_01" }, { "yaw", 0.4 }, { "pitch", 0.4 }, { "roll", 0.4 } }, { { "bone", "head" }, { "yaw", 0.6 }, { "pitch", 0.6 }, { "roll", 0.6 } } });
					if (skeleton->FindBone("neck_01") < 0) bones = json::array({ { { "bone", "head" } } });
					Shown shown = Show(json::array({ Moment("a", "idle", 0), Node("x", "LookAt", { { "pose", "a" }, { "target", { to.x, to.y, to.z } }, { "space", space }, { "bones", bones } }) }), "x");
					for (int i = 0; i < 120; ++i) shown.anim->Update(Step, world), shown.anim->GetPose();
					const glm::vec3 way = shown.Get().GetModel(head).rotation * glm::inverse(Raw("idle", 0).GetModel(head).rotation) * MathHelper::GetForwardVector(glm::vec3(0.0f));
					const glm::vec2 got(glm::degrees(std::atan2(way.x, way.z)), glm::degrees(std::asin(std::clamp(-way.y, -1.0f, 1.0f))));
					return shown.graph->mistakes.empty() ? glm::distance(got, glm::vec2(yaw, pitch)) : 999.0f;
				};
				const glm::vec3 eyes = Raw("idle", 0).GetModel(head).position;
				const glm::vec3 aside = eyes + glm::vec3(2, 0, 2), below = eyes + glm::vec3(0, -2, 2), behind = eyes + glm::vec3(2, 0, -2);
				const float a = look(aside, "Character", 45, 0), b = look(below, "Character", 0, 45), c = look(behind, "Character", 80, 0), d = look(glm::vec3(world * glm::vec4(aside, 1.0f)), "World", 45, 0);
				check(a < 1.5f && b < 1.5f && c < 1.5f && d < 1.5f, "look_at", Text("aside %.2f degrees off, down %.2f, no farther than its limit %.2f, a point of the world %.2f", a, b, c, d));
			}

			void Reach()
			{
				const Pose pose = Raw("idle", 0.0f);
				const int hand = skeleton->FindBone("hand_l"), elbow = skeleton->parents[hand], shoulder = skeleton->parents[elbow], other = skeleton->FindBone("hand_r");
				const glm::vec3 from = pose.GetModel(shoulder).position;
				const auto reach = [&](json fields)
				{
					fields["pose"] = "a";
					fields["bone"] = "hand_l";
					return Show(json::array({ Moment("a", "idle", 0), Node("x", "TwoBoneIk", fields) }), "x");
				};
				const auto list = [](glm::vec3 v) { return json{ v.x, v.y, v.z }; };

				float off = 0.0f, turned = 0.0f, longer = 0.0f;
				const float upper = glm::distance(from, pose.GetModel(elbow).position), lower = glm::distance(pose.GetModel(elbow).position, pose.GetModel(hand).position);
				for (const glm::vec3 way : { glm::vec3(0.1f, 0.0f, 0.35f), glm::vec3(0.2f, 0.25f, 0.2f), glm::vec3(-0.15f, -0.1f, 0.3f), glm::vec3(0.0f, -0.4f, 0.0f) })
				{
					Shown shown = reach({ { "target", list(from + way) } });
					const Pose& now = shown.Get();
					off = std::max(off, glm::distance(now.GetModel(hand).position, from + way));
					turned = std::max(turned, DegreesBetween(now.GetModel(hand).rotation, pose.GetModel(hand).rotation));
					longer = std::max({ longer, std::abs(glm::distance(now.GetModel(shoulder).position, now.GetModel(elbow).position) - upper), std::abs(glm::distance(now.GetModel(elbow).position, now.GetModel(hand).position) - lower) });
				}

				// Too far away: straight toward it. A chosen side: the elbow goes there. From another bone: beside the other hand.
				Shown far = reach({ { "target", list(from + glm::vec3(0, 0, 5)) } });
				const glm::vec3 arm = glm::normalize(far.Get().GetModel(hand).position - from);
				const glm::vec3 to = from + glm::vec3(0, 0, 0.35f);
				Shown up = reach({ { "target", list(to) }, { "bend", "TowardPoint" }, { "toward", list(from + glm::vec3(0, 2, 0.2f)) } }), down = reach({ { "target", list(to) }, { "bend", "TowardPoint" }, { "toward", list(from + glm::vec3(0, -2, 0.2f)) } });
				const float height = up.Get().GetModel(elbow).position.y - down.Get().GetModel(elbow).position.y;
				Shown beside = reach({ { "space", "Bone" }, { "targetBone", "hand_r" }, { "target", { 0, 0, 0 } }, { "end", "AsTarget" } });
				const float onHand = glm::distance(beside.Get().GetModel(hand).position, pose.GetModel(other).position), asHand = DegreesBetween(beside.Get().GetModel(hand).rotation, pose.GetModel(other).rotation);
				const bool farOther = glm::distance(from, pose.GetModel(other).position) < upper + lower;

				Shown broken = Show(json::array({ Moment("a", "idle", 0), Node("x", "TwoBoneIk", { { "pose", "a" }, { "bone", skeleton->names[0] } }) }), "x");
				check(off < 0.002f && turned < 0.1f && longer < 0.0005f && arm.z > 0.999f && height > 0.1f && (farOther == false || onHand < 0.005f) && asHand < 0.2f && broken.graph->mistakes.size() == 1, "two_bone_ik",
					Text("the hand is %.2f mm from its point and turned by %.3f degrees, bones keep their length (%.2f mm), out of reach the arm is straight %d, the elbow goes to its side %d, on the other hand %.1f cm and %.2f degrees off%s%s", off * 1000, turned, longer * 1000, arm.z > 0.999f, height > 0.1f, onHand * 100, asHand, farOther ? "" : " (it is out of reach)", broken.Mistakes().c_str()));
			}

			void Kept()
			{
				Shown shown = Show(json::array({ Node("a", "SavedPose", { { "name", "lying" } }) }), "a");
				const bool rests = Same(Apart(shown.Get(), skeleton->RestPose()));

				// As a ragdoll hands it over, and the one that shows.
				const Pose lying = Raw("scared", 0.3f);
				shown.anim->SavePose("lying", lying.ToAnimationPose());
				shown.anim->Update(Step);
				const float first = Apart(shown.Get(), lying).degrees;
				shown.anim->SavePose("again");
				const Pose* again = shown.anim->SavedPose("again");
				const Shown rest = Show(json::array({ Node("a", "RestPose") }), "a");
				check(shown.graph->mistakes.empty() && rest.graph->mistakes.empty() && rests && first < 0.1f && again && Same(Apart(*again, lying)), "pose_snapshot", Text("nothing kept: the rest pose %d, that of a ragdoll %.3f degrees off, the one that shows is kept %d", rests, first, again != nullptr));
			}

			// ---- virtual bones and what reaches for them

			// Where one bone is from another.
			BoneTransform Beside(const Pose& pose, const char* bone, const char* of) const
			{
				const BoneTransform there = pose.GetModel(pose.skeleton->FindBone(bone)), from = pose.GetModel(pose.skeleton->FindBone(of));
				return { glm::inverse(from.rotation) * (there.position - from.position), glm::inverse(from.rotation) * there.rotation };   // in metres: bones have scales
			}

			static json Virtual(const char* id, const char* pose, const char* name = "hold", const char* bone = "hand_l", const char* parent = "hand_r")
			{
				return Node(id, "MakeVirtualBone", { { "pose", pose }, { "name", name }, { "bone", bone }, { "parent", parent } });
			}

			// The left hand on the pistol while something is added to the aim.
			void Virtual()
			{
				std::string wrong;
				const Pose aim = Raw("pistol_aim", 0.0f);
				const BoneTransform held = Beside(aim, "hand_l", "hand_r");
				float loose = 100.0f, off = 0.0f, turned = 0.0f, moved = 0.0f;
				bool hidden = true;
				for (const char* space : { "Local", "Mesh" })
				{
					const json nodes = json::array({ Moment("aim", "pistol_aim", 0), Virtual("made", "aim"), Moment("a", "run", 0.3f), Moment("b", "idle", 0), Node("add", "MakeAdditive", { { "pose", "a" }, { "base", "b" }, { "space", space } }),
						Node("sum", "ApplyAdditive", { { "base", "made" }, { "additive", "add" }, { "weight", 0.5f } }),
						Node("ik", "TwoBoneIk", { { "pose", "sum" }, { "bone", "hand_l" }, { "space", "Bone" }, { "targetBone", "hold" }, { "end", "AsTarget" } }),
						Node("fabrik", "Fabrik", { { "pose", "sum" }, { "tip", "hand_l" }, { "root", "upperarm_l" }, { "targetBone", "hold" } }) });
					Shown sum = Show(nodes, "sum");
					wrong += sum.Mistakes();
					const Pose before = sum.Get();
					loose = std::min(loose, glm::distance(Beside(before, "hand_l", "hand_r").position, held.position));
					moved = std::max(moved, glm::distance(before.GetModel(skeleton->FindBone("hand_r")).position, aim.GetModel(skeleton->FindBone("hand_r")).position));
					hidden = hidden && before.ToAnimationPose().boneTransforms.count("hold") == 0;
					for (const char* solver : { "ik", "fabrik" })
					{
						Shown shown = Show(nodes, solver);
						const BoneTransform now = Beside(shown.Get(), "hand_l", "hand_r");
						off = std::max(off, glm::distance(now.position, held.position));
						turned = std::max(turned, DegreesBetween(now.rotation, held.rotation));
					}
				}
				check(wrong.empty() && loose > 0.02f && moved > 0.02f && off < 0.002f && turned < 0.2f && hidden, "virtual_bone",
					Text("a run is added to the aim, the right hand moves %.1f cm: the left one would be %.1f cm away from its place on the weapon, now %.2f mm and %.3f degrees; the game does not see the bone %d%s", moved * 100, loose * 100, off * 1000, turned, hidden, wrong.c_str()));

				// A clip has it where the bone is in that clip, so a pose without the node blends with one that has it. The other bones stay as they are.
				Shown clip = Show(json::array({ Moment("a", "run", 0.2f), Virtual("made", "a") }), "a");
				const float own = Apart(clip.Get(), clip.Get()).metres + glm::distance(clip.Get().GetModel(clip.Get().skeleton->FindBone("hold")).position, Raw("run", 0.2f).GetModel(skeleton->FindBone("hand_l")).position);
				bool same = Show(json::array({ Moment("a", "run", 0.2f) }), "a").graph->skeleton->virtuals.empty();
				for (int i = 0; i < skeleton->BoneCount(); ++i) same = same && glm::distance(clip.Get().local[i].position, Raw("run", 0.2f).local[i].position) < 1e-5f;

				const auto told = [&](const json& nodes) { return static_cast<int>(Show(nodes, "x").graph->mistakes.size()); };
				const int nameless = told(json::array({ Moment("a", "idle", 0), Virtual("x", "a", "") })), taken = told(json::array({ Moment("a", "idle", 0), Virtual("x", "a", "head") })), lost = told(json::array({ Moment("a", "idle", 0), Virtual("x", "a", "hold", "hand_x") }));
				const int two = told(json::array({ Moment("a", "idle", 0), Virtual("b", "a"), Virtual("x", "b", "hold", "hand_l", "head") })), again = told(json::array({ Moment("a", "idle", 0), Virtual("b", "a"), Virtual("x", "b") }));
				const int chained = told(json::array({ Moment("a", "idle", 0), Virtual("b", "a", "second", "hand_l", "hold"), Virtual("x", "b") }));
				check(own < 1e-4f && same && nameless == 1 && taken == 1 && lost == 1 && two == 1 && again == 0 && chained == 0, "virtual_bone_everywhere",
					Text("in a clip it is %.3f mm from the bone, the bones of the model stay %d; told: no name %d, name of a real bone %d, a missing bone %d, two parents %d; made twice alike %d, one on another %d", own * 1000, same, nameless, taken, lost, two, again, chained));
			}

			void Chain()
			{
				const Pose pose = Raw("idle", 0.0f);
				const int hand = skeleton->FindBone("hand_l"), root = skeleton->FindBone("spine_01");
				const auto list = [](glm::vec3 v) { return json{ v.x, v.y, v.z }; };
				const auto reach = [&](const char* first, glm::vec3 to, json fields = json::object())
				{
					fields.update({ { "pose", "a" }, { "tip", "hand_l" }, { "root", first }, { "space", "Character" }, { "target", list(to) } });
					return Show(json::array({ Moment("a", "idle", 0), Node("x", "Fabrik", fields) }), "x");
				};

				// A long chain, from the spine to the hand: it gets there, no bone changes its length and nothing above the chain moves.
				float off = 0.0f, longer = 0.0f, turned = 0.0f;
				const glm::vec3 from = pose.GetModel(hand).position;
				for (const glm::vec3 way : { glm::vec3(0.0f, 0.3f, 0.4f), glm::vec3(-0.4f, 0.6f, 0.2f), glm::vec3(0.3f, 0.1f, -0.1f) })
				{
					Shown shown = reach("spine_01", from + way, { { "end", "KeepsRotation" } });
					const Pose& now = shown.Get();
					off = std::max(off, glm::distance(now.GetModel(hand).position, from + way));
					turned = std::max(turned, DegreesBetween(now.GetModel(hand).rotation, pose.GetModel(hand).rotation));
					for (int i = 0; i < skeleton->BoneCount(); ++i) longer = std::max(longer, glm::distance(now.local[i].position, pose.local[i].position));
					longer = std::max(longer, glm::distance(now.GetModel(root).position, pose.GetModel(root).position));
				}

				// Too far away: straight. An arm that is straight toward the point bends nevertheless.
				const glm::vec3 shoulder = pose.GetModel(skeleton->FindBone("upperarm_l")).position;
				Shown far = reach("upperarm_l", shoulder + glm::vec3(0, 0, 5));
				const float straight = glm::normalize(far.Get().GetModel(hand).position - shoulder).z;
				const json arm = { { "pose", "a" }, { "tip", "hand_l" }, { "root", "upperarm_l" }, { "space", "Character" }, { "target", list(shoulder + glm::vec3(0, 0, 5)) } };
				json near = arm;
				near["pose"] = "b", near["target"] = list(shoulder + glm::vec3(0, 0, 0.3f));
				Shown back = Show(json::array({ Moment("a", "idle", 0), Node("b", "Fabrik", arm), Node("x", "Fabrik", near) }), "x");
				const float bends = glm::distance(back.Get().GetModel(hand).position, shoulder + glm::vec3(0, 0, 0.3f));

				const auto told = [&](const char* tip, const char* first, const char* target) { json fields = { { "pose", "a" }, { "tip", tip }, { "root", first }, { "targetBone", target } }; if (*target == 0) fields.erase("targetBone"); return static_cast<int>(Show(json::array({ Moment("a", "idle", 0), Node("x", "Fabrik", fields) }), "x").graph->mistakes.size()); };
				const int fine = told("hand_l", "upperarm_l", "hand_r"), above = told("hand_l", "hand_r", "head"), itself = told("hand_l", "spine_01", "hand_r"), none = told("hand_l", "upperarm_l", "");
				check(off < 0.002f && longer < 1e-4f && turned < 0.1f && straight > 0.999f && bends < 0.002f && fine == 0 && above == 1 && itself == 1 && none == 1, "fabrik",
					Text("from the spine to the hand it is %.2f mm off and turned by %.3f degrees, bones keep their place (%.4f mm); too far away it is straight %.4f, a straight arm bends %.2f mm; told: root not above %d, target in the chain %d, no target %d, else %d",
						off * 1000, turned, longer * 1000, straight, bends * 1000, above, itself, none, fine));
			}

			void Copies()
			{
				const Pose pose = Raw("run", 0.1f);
				const int left = skeleton->FindBone("hand_l"), right = skeleton->FindBone("hand_r");
				const auto copy = [&](json fields)
				{
					fields.update({ { "pose", "a" }, { "from", "hand_r" }, { "bone", "hand_l" } });
					return Show(json::array({ Moment("a", "run", 0.1f), Node("x", "CopyBone", fields) }), "x");
				};
				Shown same = copy(json::object()), turn = copy({ { "position", false } }), own = copy({ { "space", "Parent" } });
				const float place = glm::distance(same.Get().GetModel(left).position, pose.GetModel(right).position), turned = DegreesBetween(same.Get().GetModel(left).rotation, pose.GetModel(right).rotation);
				const float stays = glm::distance(turn.Get().GetModel(left).position, pose.GetModel(left).position), alike = DegreesBetween(turn.Get().GetModel(left).rotation, pose.GetModel(right).rotation);
				const float local = glm::distance(own.Get().local[left].position, pose.local[right].position) + DegreesBetween(own.Get().local[left].rotation, pose.local[right].rotation);
				check(same.Mistakes().empty() && place < 1e-4f && turned < 0.1f && stays < 1e-4f && alike < 0.1f && local < 0.1f, "copy_bone",
					Text("the hand is %.3f mm and %.3f degrees from the other one; only turned: its place moves %.3f mm, %.3f degrees off; on its parent as the other one: %.4f%s", place * 1000, turned, stays * 1000, alike, local, same.Mistakes().c_str()));
			}

			// ---- cached poses

			void Cached()
			{
				// The same as wires, from the graph itself, from a state and from a function. It goes on once a frame however many use it.
				const auto use = [](const char* id, const char* name = "Walk") { return Node(id, "UseCachedPose", { { "name", name } }); };
				const auto state = [&](const json& nodes, const char* output) { return Node("x", "StateMachine", { { "start", "Only" }, { "states", { { { "name", "Only" }, { "pose", { { "nodes", nodes }, { "output", output } } } } } } }); };
				const json walk = Node("w", "PlayClip", { { "clip", "walk" } }), cache = Node("c", "CachePose", { { "pose", "w" }, { "name", "Walk" } });
				const json functions = { { "Inside", { { "nodes", json::array({ use("in") }) }, { "output", "in" } } } };
				const Pose right = Show(json::array({ walk }), "w").Run(0.4f).Get();

				std::string wrong;
				float off = 0.0f;
				const auto compare = [&](Shown shown)
				{
					wrong += shown.Mistakes();
					off = std::max(off, Apart(shown.Run(0.4f).Get(), right).degrees);
				};
				compare(Show(json::array({ walk, cache, use("x") }), "x"));
				compare(Show(json::array({ walk, cache, use("u"), use("v"), Node("x", "Blend", { { "a", "u" }, { "b", "v" }, { "weight", 0.5f } }) }), "x"));
				compare(Show(json::array({ walk, cache, state(json::array({ use("in") }), "in") }), "x"));
				compare(Show(json::array({ walk, cache, Node("x", "Function", { { "function", "Inside" } }) }), "x", json::array(), functions));
				compare(Show(json::array({ walk, cache, state(json::array({ Node("in", "Function", { { "function", "Inside" } }) }), "in") }), "x", json::array(), functions));

				// An additive one stays additive.
				Shown added = Show(json::array({ Moment("a", "walk", 0.3f), Moment("b", "idle", 0), Node("m", "MakeAdditive", { { "pose", "a" }, { "base", "b" } }), Node("c", "CachePose", { { "pose", "m" }, { "name", "Step" } }), use("s", "Step"), Node("x", "ApplyAdditive", { { "base", "b" }, { "additive", "s" } }) }), "x");
				off = std::max(off, Apart(added.Get(), Raw("walk", 0.3f)).degrees);
				wrong += added.Mistakes();

				const auto told = [&](const json& nodes, const char* part)
				{
					const Shown shown = Show(nodes, "x");
					return shown.graph->mistakes.size() == 1 && shown.graph->mistakes[0].message.find(part) != std::string::npos;
				};
				const bool typo = told(json::array({ walk, cache, use("x", "Wal") }), "Did you mean"), twice = told(json::array({ walk, cache, Node("d", "CachePose", { { "pose", "w" }, { "name", "Walk" } }), use("x") }), "two poses");
				const bool circle = told(json::array({ Node("c", "CachePose", { { "pose", "x" }, { "name", "Walk" } }), use("u"), Node("x", "Mirror", { { "pose", "u" } }) }), "made of itself");
				const bool inside = told(json::array({ walk, Node("s", "StateMachine", { { "start", "Only" }, { "states", { { { "name", "Only" }, { "pose", { { "nodes", json::array({ walk, cache }) }, { "output", "c" } } } } } } }), use("x") }), "another state");
				check(wrong.empty() && off < 0.1f && typo && twice && circle && inside, "cached_pose",
					Text("%.3f degrees from the same with wires, in a state and a function too; told: wrong name %d, two of a name %d, a circle %d, one of another state %d%s", off, typo, twice, circle, inside, wrong.c_str()));
			}
		};
	}

	void RunPoseTest(const std::string& graphPath, const CheckFunction& check)
	{
		PoseTest(graphPath, check).Run();
	}
}
