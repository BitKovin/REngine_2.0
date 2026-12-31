#include "GraphTest.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <random>

#include "../AnimGraph/AnimInstance.h"
#include "../AnimGraph/Nodes.h"
#include "../AnimGraph/StateMachine.h"
#include "../Entity.h"
#include "../FileSystem/FileSystem.h"
#include "../MathHelper.hpp"
#include "AnimModel.h"
#include "GraphTestTools.h"
#include "PreviewRival.h"

using nlohmann::json;

namespace AnimStudio
{
	namespace
	{
		ANIM_ENUM(Mood, Sad, Angry, Calm);

		constexpr float Step = 1.0f / 60.0f;

		// A class of the game's own: the variable is a member, and reaches the graph by itself.
		class PacedInstance : public AnimInstance
		{
		public:

			float pace = 0.0f;
			int asked = 0;

		protected:

			void BeforeUpdate(float, const glm::mat4&) override { ++asked; Set("pace", pace); }
		};

		class Test
		{
		public:

			Test(const std::string& path, const CheckFunction& to) : check(to)
			{
				const size_t slash = path.find_last_of('/');
				folder = path.substr(0, slash + 1);
				file = json::parse(FileSystemEngine::ReadFile(path), nullptr, false);
				if (file.is_object()) graph = AnimGraphAsset::Read(file, folder, path.substr(slash + 1));
			}

			void Run()
			{
				if (graph == nullptr)
				{
					check(false, "graph_load", "the graph does not load");
					return;
				}

				Load();
				Clips();
				Variables();
				DerivedClass();
				OtherModel();
				OtherClips();
				Spaces();
				Expressions();
				Wires();
				Branches();
				Mistakes();
				States();
				Slots();
				SameAsBefore();
				Turns();
				Feet();
				Smoothness();
				Exchange();
				Anything();
				Cost();
			}

		private:

			const CheckFunction& check;
			std::string folder;
			json file;
			std::shared_ptr<const AnimGraphAsset> graph;
			Entity owner;

			std::unique_ptr<AnimInstance> Make() const
			{
				auto anim = std::make_unique<AnimInstance>();
				anim->Use(graph);
				return anim;
			}

			std::unique_ptr<PreviewRival> MakeOld()
			{
				const MakeRival* make = RivalOf(*graph);
				return make ? (*make)(&owner) : nullptr;
			}

			static void Set(AnimInstance& anim, const json& values)
			{
				for (const auto& [name, value] : values.items()) anim.SetJson(name, value);
			}

			// Walking at a speed in a direction, degrees to the right from forward.
			static json Walk(float speed, float angle)
			{
				const float a = glm::radians(angle);
				return { { "speed", speed }, { "moveForward", speed * std::cos(a) }, { "moveRight", speed * std::sin(a) } };
			}

			const StateMachineNode* Machine(const AnimInstance& anim) const
			{
				for (int i = 0; i < anim.NodeCount(); ++i)
					if (const auto* machine = dynamic_cast<const StateMachineNode*>(anim.Node(i))) return machine;
				return nullptr;
			}

			void Load()
			{
				std::string wrong;
				for (const AnimMistake& mistake : graph->mistakes) wrong += "; " + mistake.where + ": " + mistake.message;
				check(graph->mistakes.empty(), "graph_load", Text("%d nodes, %d values, %d blend spaces, %d masks%s", static_cast<int>(graph->nodes.size()),
					static_cast<int>(graph->expressions.all.size()), static_cast<int>(graph->blendSpaces.size()), static_cast<int>(graph->masks.size()), wrong.c_str()));

				for (const auto& space : graph->blendSpaces)
				{
					std::string points;
					for (const BlendSpace::Point& point : space->points)
						points += Text(" %s (%.2f, %.2f) x%d", point.clipName.c_str(), point.at.x, point.at.y, point.steps.rounds);
					check(space->mistakes.empty(), "blend_space", space->name + ":" + points);
				}
			}

			// The graph's own sampler against the engine's.
			void Clips()
			{
				AnimModel model;
				if (model.Load(graph->skeleton->model) == false) return check(false, "clip_sampling", "the model does not load");

				float degrees = 0.0f, metres = 0.0f;
				int count = 0;
				std::vector<RigidTransform> engine;
				std::string turned, moved;
				std::vector<int> there;                       // the two may have bones of one parent in another order
				for (const std::string& name : graph->skeleton->names)
				{
					int deepest = -1, most = -1;                  // of those with that name
					for (int i = 0; i < static_cast<int>(model.bones.size()); ++i)
					{
						int depth = 0;
						for (int up = model.bones[i].parent; up >= 0; up = model.bones[up].parent) ++depth;
						if (model.bones[i].name == name && depth > most) deepest = i, most = depth;
					}
					there.push_back(deepest);
				}
				for (int clip = 0; clip < static_cast<int>(graph->skeleton->clips.size()); ++clip)
				{
					// Before the first key and after the last one the engine's sampler goes on in a line ("run" is 23 degrees off
					// in its first 0.04 s); a pose that is held is right there.
					const roj::EvaluatableClip& source = *graph->skeleton->clips[clip].source;
					float first = 0.0f, last = source.duration;
					for (const int bone : graph->skeleton->inModel)
						for (const auto& times : { source.tracks[bone].posTimes, source.tracks[bone].rotTimes })
							if (times.size() > 1) first = std::max(first, times.front()), last = std::min(last, times.back());

					for (int i = 0; i <= 10; ++i)
					{
						const float time = glm::mix(first, last, i / 10.0f) / source.ticksPerSec;
						if (model.SamplePose(graph->skeleton->clips[clip].name, time, engine) == false) continue;
						const std::vector<BoneTransform> own = ModelBones(graph->skeleton->Sample(clip, time, false));
						for (size_t b = 0; b < own.size(); ++b)
						{
							if (there[b] < 0) continue;               // the node above all bones
							const float turn = DegreesBetween(own[b].rotation, engine[there[b]].rotation), way = glm::distance(own[b].position, engine[there[b]].position);
							const std::string where = Text("%s at %.3f of %.3f, %s", graph->skeleton->clips[clip].name.c_str(), time, graph->skeleton->clips[clip].length, graph->skeleton->names[b].c_str());
							if (turn > degrees) degrees = turn, turned = where;
							if (way > metres) metres = way, moved = where;
						}
						++count;
					}
				}
				check(degrees < 0.2f && metres < 0.001f, "clip_sampling", Text("%d poses of %d clips against the engine's sampler: at most %.3f degrees (%s), %.2f mm (%s) off", count,
					static_cast<int>(graph->skeleton->clips.size()), degrees, turned.c_str(), metres * 1000.0f, moved.c_str()));
			}

			// A copy of the graph with one gaze weight replaced: what the text gives is what the node reads.
			AnimValue Work(const std::string& text, const ValueType& type, const AnimInstance& values, ExpressionMistake& mistake, std::string* written = nullptr)
			{
				auto own = std::make_shared<AnimGraphAsset>();
				own->variables = graph->variables;
				own->skeleton = graph->skeleton;
				own->masks = graph->masks;
				own->blendSpaces = graph->blendSpaces;
				own->slots = graph->slots;

				AnimLoader load(*own);
				const int expression = load.Read(text, type, "", {});
				if (expression < 0)
				{
					mistake.message = own->mistakes.back().message;
					mistake.from = own->mistakes.back().from;
					mistake.length = own->mistakes.back().length;
					return {};
				}
				if (written) *written = own->expressions.all[expression].text;

				const auto anim = std::make_unique<AnimInstance>();
				anim->Use(own);
				for (const AnimVariable& variable : graph->variables.all) anim->SetJson(variable.name, values.GetJson(variable.name));
				anim->Update(Step);
				return anim->Value(expression);
			}

			// What a graph asks for is made in it, and code sets it by name.
			void Variables()
			{
				json own = file;
				own.erase("functions");
				own["variables"] = json::parse(R"([ { "name": "pace", "type": "float", "default": 1.5 }, { "name": "mood", "type": "enum", "entries": [ "Calm", "Angry", "Sad" ], "default": "Angry" },
					{ "name": "way", "type": "vec2", "default": [ 1, 2 ] }, { "name": "rounds", "type": "int" }, { "name": "seen", "type": "bool", "default": true }, { "name": "pick", "type": "clip", "default": "idle" } ])");
				own["graph"] = json::parse(R"({ "output": "clip", "nodes": [ { "id": "clip", "type": "PlayClip", "clip": "pick", "rate": "mood == Angry ? pace : way.y * 10" } ] })");
				const auto graph = AnimGraphAsset::Read(own, folder, "variables");
				AnimInstance anim;
				anim.Use(graph);
				const auto rate = [&anim]() { anim.Update(Step); return anim.Value(anim.Node(0)->place.inputs.back().expression).AsFloat(); };

				const bool starts = graph->mistakes.empty() && rate() == 1.5f && anim.Get<bool>("seen") && anim.Get<Mood>("mood") == Mood::Angry && anim.Get<glm::vec2>("way") == glm::vec2(1, 2);
				anim.Set("pace", 3);                    // a whole number where a float is asked for
				const float first = rate();
				anim.Set("mood", Mood::Sad);            // the entries stand in another order in C++
				anim.Set("way", glm::vec2(0, 0.5f));
				anim.Set("pick", "pistol_aim");
				const float second = rate();
				const bool sets = first == 3.0f && second == 5.0f && anim.Get<Mood>("mood") == Mood::Sad && anim.Get<std::string>("mood") == "Sad" && anim.Get<std::string>("pick") == "pistol_aim";

				anim.Set("pase", 1.0f);                 // wrong names and values change nothing
				anim.Set("pace", true);
				anim.Set("mood", "Happy");
				anim.Set("seen", 1);
				const bool refuses = rate() == 5.0f && anim.Get<float>("pace") == 3.0f && anim.Has("pase") == false && anim.Get<float>("pase") == 0.0f;

				// The entries are moved and a default changes: what was set stays, what was not is the new default.
				own["variables"][1]["entries"] = { "Sad", "Calm", "Angry" };
				own["variables"][2]["type"] = "vec3";
				own["variables"][2]["default"] = { 4, 5, 6 };
				own["variables"][4]["default"] = false;
				anim.Use(AnimGraphAsset::Read(own, folder, "variables"));
				const bool keeps = anim.Get<Mood>("mood") == Mood::Sad && anim.Get<float>("pace") == 3.0f && anim.Get<bool>("seen") == false && anim.Get<glm::vec3>("way") == glm::vec3(4, 5, 6) && rate() == 50.0f;
				check(starts && sets && refuses && keeps, "variables", Text("start with their defaults %d, are set from code %d, refuse a wrong name or value %d, go on in a changed graph %d", starts, sets, refuses, keeps));

				own["variables"] = json::parse(R"([ { "name": "a b", "type": "float" }, { "name": "and", "type": "bool" }, { "name": "Min", "type": "bool" }, { "name": "x", "type": "flot" }, { "name": "y", "type": "int" }, { "name": "y", "type": "int" },
					{ "name": "e", "type": "enum" }, { "name": "f", "type": "float", "default": "much" }, { "name": "c", "type": "clip", "default": "idel" } ])");
				own["graph"] = json::parse(R"({ "output": "clip", "nodes": [ { "id": "clip", "type": "PlayClip", "clip": "idle" } ] })");
				const auto broken = AnimGraphAsset::Read(own, folder, "variables");
				std::string all;
				for (const AnimMistake& mistake : broken->mistakes) all += "; " + mistake.field + ": " + mistake.message;
				check(broken->mistakes.size() == 8, "variable_mistakes", Text("%d of 8 wrong ones are explained%s", static_cast<int>(broken->mistakes.size()), all.c_str()));
			}

			void DerivedClass()
			{
				json own = file;
				own.erase("functions");
				own["variables"] = json::parse(R"([ { "name": "pace", "type": "float", "default": 1.5 } ])");
				own["graph"] = json::parse(R"({ "output": "clip", "nodes": [ { "id": "clip", "type": "PlayClip", "clip": "idle", "rate": "pace" } ] })");

				PacedInstance anim;
				anim.pace = 2.0f;
				anim.Update(Step);
				const bool waits = anim.asked == 0;        // there is no graph yet
				anim.Use(AnimGraphAsset::Read(own, folder, "derived"));

				AnimInstance& base = anim;                  // whoever only knows the base class updates it too
				const auto rate = [&base]() { base.Update(Step); return base.Value(base.Node(0)->place.inputs.back().expression).AsFloat(); };
				const bool first = rate() == 2.0f;
				anim.pace = 0.5f;
				const bool follows = rate() == 0.5f && anim.asked == 2;
				check(waits && first && follows, "derived_class", Text("BeforeUpdate waits for a graph %d, its member is read in the same update %d, and follows %d", waits, first, follows));
			}

			// The graph is tied to no model: the same file runs on another one with its own bones and clips.
			void OtherModel()
			{
				const std::string other = "GameData/models/npc/mobster.glb";
				const auto own = AnimGraphAsset::Load(folder + graph->name), onOther = AnimGraphAsset::Load(folder + graph->name, other);
				const bool shared = own && own == AnimGraphAsset::Load(folder + graph->name) && onOther && onOther == AnimGraphAsset::Load(folder + graph->name, other) && own != onOther;
				if (onOther == nullptr) { check(false, "other_model", "does not load for " + other); return; }

				AnimInstance anim;
				anim.Load(folder + graph->name, other);
				anim.Set("speed", 1.1f);
				anim.Set("moveForward", 1.1f);
				for (int i = 0; i < 30; ++i) anim.Update(Step);
				const Pose& pose = anim.GetPose();
				std::string all;
				for (const AnimMistake& mistake : onOther->mistakes) if (all.size() < 300) all += "; " + mistake.message;
				check(shared && onOther->mistakes.empty() && pose.Empty() == false && pose.skeleton->model == other, "other_model", Text("%s: %d bones, %d mistakes%s", other.c_str(), pose.skeleton ? pose.skeleton->BoneCount() : 0,
					static_cast<int>(onOther->mistakes.size()), all.c_str()));
			}

			// A blend space is clips on a field; what the axes are for is none of its business.
			void Spaces()
			{
				const AnimSkeleton& skeleton = *graph->skeleton;
				const auto read = [&skeleton](const char* text) { return BlendSpace::Read(json::parse(text), "test", skeleton); };
				const auto is = [](const BlendSpace::Mix& mix, std::vector<float> shares, float past = 1.0f)
				{
					bool same = mix.weights.size() == shares.size() && std::abs(mix.past - past) < 0.002f;
					for (size_t i = 0; same && i < shares.size(); ++i) same = std::abs(mix.weights[i] - shares[i]) < 0.002f;
					return same;
				};

				// One axis: how tired somebody is, from 0 to 100.
				const auto line = read(R"({ "x": { "name": "Tired", "min": 0, "max": 100 }, "points": [ { "clip": "scared", "at": [100, 0] }, { "clip": "idle", "at": [0, 0] }, { "clip": "smoking", "at": [40, 0] } ] })");
				const bool lines = line->mistakes.empty() && line->triangles.empty() && line->lines.size() == 2 && is(line->MixAt({ 20, 0 }), { 0, 0.5f, 0.5f }) && is(line->MixAt({ 70, 0 }), { 0.5f, 0, 0.5f }) && is(line->MixAt({ 100, 0 }), { 1, 0, 0 });

				// Two axes with nothing in the middle: angles of an aim, 90 one way and 45 the other.
				const auto aim = read(R"({ "x": { "min": -90, "max": 90 }, "y": { "min": -45, "max": 45 }, "points": [ { "clip": "idle", "at": [-90, -45] }, { "clip": "walk", "at": [90, -45] }, { "clip": "run", "at": [-90, 45] }, { "clip": "scared", "at": [90, 45] } ] })");
				const BlendSpace::Mix middle = aim->MixAt({ 0, 0 });
				const bool fields = aim->mistakes.empty() && aim->triangles.size() == 2 && is(aim->MixAt({ 90, 45 }), { 0, 0, 0, 1 }) && is(aim->MixAt({ 0, 45 }), { 0, 0, 0.5f, 0.5f }) &&
					std::abs(middle.weights[0] + middle.weights[1] + middle.weights[2] + middle.weights[3] - 1.0f) < 0.001f;

				// A grid, moved over in small steps: all shares make one, none is below zero, nothing jumps.
				json grid = json::parse(R"({ "x": { "min": -1, "max": 1 }, "y": { "min": 10, "max": 30 }, "points": [] })");
				for (int i = 0; i < 9; ++i) grid["points"].push_back({ { "clip", skeleton.clips[i].name }, { "at", { i % 3 - 1, 10 + i / 3 * 10 } } });
				const auto nine = BlendSpace::Read(grid, "grid", skeleton);
				float jump = 0.0f, wrong = 0.0f;
				BlendSpace::Mix last = nine->MixAt({ -1.4f, 5.0f });
				for (int i = 0; i <= 20000; ++i)
				{
					const float part = i / 20000.0f;
					const BlendSpace::Mix now = nine->MixAt({ -1.4f + 2.8f * part, 20.0f - 15.0f * std::cos(part * 40.0f) });
					float sum = 0.0f;
					for (size_t k = 0; k < now.weights.size(); ++k)
					{
						sum += now.weights[k];
						wrong = std::max(wrong, -now.weights[k]);
						jump = std::max(jump, std::abs(now.weights[k] - last.weights[k]));
					}
					wrong = std::max(wrong, std::abs(sum - 1.0f));
					last = now;
				}
				const bool smooth = nine->triangles.size() == 8 && wrong < 0.001f && jump < 0.02f;

				// Past the outermost clips: held, or faster by as much as it is farther out.
				const char* far = R"({ "x": { "min": -9, "max": 9 }, "y": { "min": -9, "max": 9 }, "past": "%s", "fastest": 1.6, "points": [ { "clip": "idle", "at": [0, 0] }, { "clip": "walk", "at": [0, 3] }, { "clip": "run", "at": [4, 0] }, { "clip": "scared", "at": [-4, 0] } ] })";
				const auto hold = read(Text(far, "Hold").c_str()), faster = read(Text(far, "Faster").c_str());
				const bool past = is(hold->MixAt({ 0, 6 }), { 0, 1, 0, 0 }) && is(faster->MixAt({ 0, 3.6f }), { 0, 1, 0, 0 }, 1.2f) && is(faster->MixAt({ 0, 9 }), { 0, 1, 0, 0 }, 1.6f) && is(faster->MixAt({ 5, 0 }), { 0, 0, 1, 0 }, 1.25f) && is(faster->MixAt({ 0, 1.5f }), { 0.5f, 0.5f, 0, 0 });

				// An angle that goes round follows the short way, and what has no steps is at the same share of its length.
				const auto round = read(R"({ "x": { "min": -180, "max": 180, "wrap": true, "smooth": 0.2 }, "points": [ { "clip": "idle", "at": [-180, 0] }, { "clip": "scared", "at": [180, 0] } ] })");
				BlendSpacePlayer player;
				player.Update(*round, { 170, 0 }, 1.0f, Step);
				bool shortWay = true;
				for (int i = 0; i < 120; ++i) player.Update(*round, { 190, 0 }, 1.0f, Step), shortWay = shortWay && std::abs(player.place.x) > 169.0f;
				shortWay = shortWay && std::abs(player.place.x + 170.0f) < 1.0f;
				const float a = player.TimeOf(*round, 0) / round->points[0].length, b = player.TimeOf(*round, 1) / round->points[1].length;

				const auto broken = read(R"({ "x": { "min": 1, "max": 1 }, "points": [ { "clip": "idel", "at": [0, 0] }, { "clip": "walk" }, { "clip": "run", "at": [0, 0] } ] })");
				check(lines && fields && smooth && past && shortWay && std::abs(a - b) < 0.001f && broken->mistakes.size() == 4, "any_axes", Text("a line %d, a field %d, a grid of nine without jumps %d (%.4f at most), past the edge %d, an angle goes the short way %d, lengths keep together %d, %d of 4 mistakes explained",
					lines, fields, smooth, jump, past, shortWay, std::abs(a - b) < 0.001f, static_cast<int>(broken->mistakes.size())));
			}

			// Clips of other models, beside those of the character's own.
			void OtherClips()
			{
				const std::string model = file.value("model", std::string()), other = "GameData/models/npc/mobster.glb";
				const auto own = AnimSkeleton::Of(model), from = AnimSkeleton::Of(other), both = AnimSkeleton::Of(model, { other });
				if (own == nullptr || from == nullptr || both == nullptr) return check(false, "other_clips", "a model does not load");

				// The numbers of the own clips stay, all others can be called by the name with their file.
				bool names = both->clips.size() == own->clips.size() + from->clips.size() && both == AnimSkeleton::Of(model, { other });
				for (size_t i = 0; i < own->clips.size(); ++i) names = names && both->clips[i].name == own->clips[i].name && both->FindClip(own->clips[i].name) == static_cast<int>(i);
				for (const AnimClip& clip : from->clips) names = names && both->FindClip(clip.name + "_mobster") >= static_cast<int>(own->clips.size());

				// On a model of the same build a clip is what it is there; on this one bones keep their length.
				float turned = 0.0f, stretched = 0.0f;
				for (const AnimClip& clip : from->clips)
				{
					const int here = both->FindClip(clip.name + "_mobster"), there = from->FindClip(clip.name);
					const Pose a = both->Sample(here, clip.length * 0.4f, false), b = from->Sample(there, clip.length * 0.4f, false);
					for (int bone = 0; bone < both->BoneCount(); ++bone)
					{
						const int match = from->FindBone(both->names[bone]);
						if (match < 0) continue;
						turned = std::max(turned, DegreesBetween(a.local[bone].rotation, b.local[match].rotation));
						const float want = glm::length(both->rest[bone].position) + glm::length(b.local[match].position - from->rest[match].position) * std::max(1.0f, glm::length(both->rest[bone].position) / std::max(1e-4f, glm::length(from->rest[match].position)));
						stretched = std::max(stretched, glm::length(a.local[bone].position) - want);
					}
				}

				json with = file;
				with.erase("functions");
				with["clipsFrom"] = { other, "GameData/models/npc/nobody.glb" };
				with["graph"] = { { "output", "clip" }, { "nodes", json::array({ { { "id", "clip" }, { "type", "PlayClip" }, { "clip", from->clips[0].name + "_mobster" } } }) } };
				const auto graph = AnimGraphAsset::Read(with, folder, "clips");
				AnimInstance anim;
				anim.Use(graph);
				anim.Update(Step);
				const bool plays = graph->mistakes.size() == 1 && graph->mistakes[0].field == "clipsFrom" && anim.GetPose().Empty() == false && anim.ClipLength(from->clips[0].name + "_mobster") > 0.0f;
				check(names && plays && turned < 0.1f && stretched < 0.001f, "other_clips", Text("%d clips of %s on %d bones: found by name %d, play %d, bones turn as there (%.3f degrees off), a missing file is told (%s)",
					static_cast<int>(from->clips.size()), other.c_str(), both->BoneCount(), names, plays, turned, graph->mistakes.empty() ? "no" : graph->mistakes[0].message.c_str()));
			}

			void Expressions()
			{
				const std::unique_ptr<AnimInstance> values = Make();
				Set(*values, { { "speed", 2.5 }, { "moveForward", -2.0 }, { "scared", true }, { "crouched", false }, { "weapon", "Held" }, { "aimYaw", 10.0 } });

				struct Case { const char* text; ValueKind kind; float expected; };
				const Case cases[] = {
					{ "scared and speed < 1", ValueKind::Bool, 0 }, { "not scared or speed > 1", ValueKind::Bool, 1 }, { "not (scared and crouched)", ValueKind::Bool, 1 },
					{ "weapon == Held", ValueKind::Bool, 1 }, { "weapon != Holstered", ValueKind::Float, 1 }, { "Held == weapon", ValueKind::Bool, 1 },
					{ "speed * 2 + 1", ValueKind::Float, 6 }, { "(speed + 1) * 2", ValueKind::Float, 7 }, { "7 / 2", ValueKind::Float, 3 }, { "7 / 2.0", ValueKind::Float, 3.5f },
					{ "speed - 1 - 1", ValueKind::Float, 0.5f }, { "speed - (1 - 1)", ValueKind::Float, 2.5f }, { "-moveForward", ValueKind::Float, 2 },
					{ "Abs(moveForward) > 1 ? 10 : 20.5", ValueKind::Float, 10 }, { "Clamp(speed, 0, 2)", ValueKind::Float, 2 }, { "Length(Vec2(3, 4))", ValueKind::Float, 5 },
					{ "Vec3(1, 2, 3).y", ValueKind::Float, 2 }, { "scared", ValueKind::Float, 1 }, { "Playing(\"Action\")", ValueKind::Bool, 0 }, { "not Playing(\"Action\")", ValueKind::Float, 1 },
					{ "crouched or scared and speed > 2", ValueKind::Bool, 1 }, { "(crouched or scared) and speed > 3", ValueKind::Bool, 0 },
				};

				int right = 0;
				std::string wrong;
				for (const Case& each : cases)
				{
					ExpressionMistake mistake;
					std::string written, again;
					const AnimValue value = Work(each.text, { each.kind }, *values, mistake, &written);
					const float got = each.kind == ValueKind::Bool ? static_cast<float>(value.number) : value.AsFloat();

					// Its own text means the same.
					const AnimValue second = Work(written, { each.kind }, *values, mistake, &again);
					if (mistake.message.empty() && std::abs(got - each.expected) < 1e-4f && second == value && again == written) ++right;
					else wrong += Text("; \"%s\" gave %g, not %g (%s)", each.text, got, each.expected, mistake.message.empty() ? written.c_str() : mistake.message.c_str());
				}
				check(wrong.empty(), "expressions", Text("%d of %d right, each also through its own text%s", right, static_cast<int>(std::size(cases)), wrong.c_str()));

				ExpressionMistake mistake;
				std::string chosen;
				const AnimValue clip = Work("scared ? pistol_aim : idle", { ValueKind::Clip }, *values, mistake);
				const AnimValue same = Work("scared", { ValueKind::Clip }, *values, mistake);
				const bool found = mistake.message.empty() && graph->NameOf(ValueKind::Clip, clip.number) == "pistol_aim" && graph->NameOf(ValueKind::Clip, same.number) == "scared";
				check(found, "expression_names", found ? "a clip is chosen by a rule, and \"scared\" is the clip where a clip is asked for" : "wrong clip: " + mistake.message);

				struct Bad { const char* text; ValueKind kind; const char* says; };
				const Bad bad[] = {
					{ "sped > 1", ValueKind::Bool, "no \"sped\". Did you mean \"speed\"?" }, { "scared < 1", ValueKind::Bool, "cannot compare bool with int" },
					{ "weapon == Heldd", ValueKind::Bool, "no \"Heldd\". Did you mean \"Held\"?" }, { "speed >", ValueKind::Bool, "something is missing at the end" },
					{ "speed", ValueKind::Bool, "\"speed\" is float, this needs bool" }, { "crouched = true", ValueKind::Bool, "a value cannot be set here; to compare, write ==" },
					{ "Playing(\"Acton\")", ValueKind::Bool, "no slot \"Acton\". Did you mean \"Action\"?" }, { "TimeInState() > 1", ValueKind::Bool, "TimeInState is for the rules of a state machine" },
					{ "pistol_aym", ValueKind::Clip, "no clip \"pistol_aym\". Did you mean \"pistol_aim\"?" }, { "", ValueKind::Bool, "nothing is written here" },
					{ "Mx(1, 2)", ValueKind::Float, "no \"Mx()\". Did you mean \"Max\"?" }, { "scared + 1", ValueKind::Float, "\"+\" is for numbers, not for bool" },
				};
				wrong.clear();
				for (const Bad& each : bad)
				{
					mistake = {};
					Work(each.text, { each.kind }, *values, mistake);
					if (mistake.message != each.says) wrong += Text("; \"%s\" says: %s", each.text, mistake.message.c_str());
				}
				check(wrong.empty(), "expression_mistakes", Text("%d wrong texts are explained%s", static_cast<int>(std::size(bad)), wrong.c_str()));
			}

			// A small graph: the nodes, and what comes out.
			std::shared_ptr<const AnimGraphAsset> Small(const json& nodes, const char* output) const
			{
				json small = file;
				small.erase("functions");
				small["graph"] = { { "nodes", nodes }, { "output", output } };
				return AnimGraphAsset::Read(small, folder, "small");
			}

			// What is wired and what is typed is the same expression.
			void Wires()
			{
				const auto value = [](const char* id, const char* type, json fields)
				{
					fields["id"] = id;
					fields["type"] = type;
					return fields;
				};
				const auto from = [](const char* id) { return json{ { "node", id } }; };
				const json before = json::array({
					value("speed", "Variable", { { "name", "speed" } }), value("weapon", "Variable", { { "name", "weapon" } }), value("scared", "Variable", { { "name", "scared" } }),
					value("sum", "Add", { { "a", from("speed") }, { "b", 1.5 } }), value("twice", "Multiply", { { "a", from("sum") }, { "b", from("speed") } }),
					value("range", "MapRange", { { "value", from("speed") }, { "inMax", 5 }, { "outMin", 1 }, { "outMax", 2 } }),
					value("slow", "Less", { { "a", from("speed") }, { "b", 1 } }), value("both", "And", { { "a", from("scared") }, { "b", from("slow") } }),
					value("sword", "Equal", { { "a", from("weapon") }, { "b", "Sword" } }), value("pick", "Select", { { "condition", from("sword") }, { "a", "sword_idle" }, { "b", "idle" } }),
					value("text", "Expression", { { "text", "scared ? 1 : speed * 2" } }), value("minus", "Subtract", { { "a", 10 }, { "b", from("text") } }) });

				struct { const char* pin; const char* node; const char* text; } const same[] = {
					{ "rate", "sum", "speed + 1.5" }, { "rate", "twice", "(speed + 1.5) * speed" }, { "rate", "range", "Lerp(1, 2, Clamp((speed - 0.0) / (5 - 0.0), 0, 1))" },
					{ "loop", "both", "scared and speed < 1" }, { "clip", "pick", "weapon == Sword ? sword_idle : idle" }, { "rate", "minus", "10 - (scared ? 1 : speed * 2)" } };
				int wrong = 0;
				std::string first;
				for (const auto& each : same)
				{
					json wired = before, typed = json::array({ { { "id", "clip" }, { "type", "PlayClip" }, { "clip", "idle" } } });
					typed[0][each.pin] = each.text;
					json clip = { { "id", "clip" }, { "type", "PlayClip" }, { "clip", "idle" } };
					clip[each.pin] = from(each.node);
					wired.push_back(clip);

					const auto a = Small(wired, "clip"), b = Small(typed, "clip");
					const auto textOf = [](const AnimGraphAsset& graph) { return graph.nodes.empty() || graph.nodes[0]->place.inputs.empty() ? std::string("nothing") : graph.expressions.all[graph.nodes[0]->place.inputs[0].expression].text; };
					if (a->mistakes.empty() && b->mistakes.empty() && textOf(*a) == textOf(*b)) continue;
					if (wrong++ == 0) first = std::string(each.text) + " gives " + textOf(*a) + " and " + textOf(*b) + (a->mistakes.empty() ? "" : ": " + a->mistakes[0].message);
				}
				check(wrong == 0, "wires", wrong ? Text("%d of %d differ from the typed text. %s", wrong, static_cast<int>(std::size(same)), first.c_str()) : Text("%d wired values are the same as typed ones", static_cast<int>(std::size(same))));

				// Mistakes are reported at the node that has them.
				struct { json change; const char* node; const char* message; } const broken[] = {
					{ value("speed", "Variable", { { "name", "sped" } }), "speed", "no \"sped\". Did you mean \"speed\"?" },
					{ value("sum", "Add", { { "a", from("twice") }, { "b", 1 } }), "twice", "the wire goes in a circle" },
					{ value("sum", "Add", { { "a", from("weapon") }, { "b", 1 } }), "sum", "\"+\" is for numbers, not for enum" },
					{ value("sum", "Add", { { "a", from("nothing") }, { "b", 1 } }), "sum", "the wire leads nowhere" } };
				wrong = 0;
				for (const auto& each : broken)
				{
					json nodes = before;
					for (json& node : nodes) if (node["id"] == each.change["id"]) node = each.change;
					nodes.push_back({ { "id", "clip" }, { "type", "PlayClip" }, { "clip", "idle" }, { "rate", from("twice") } });
					const auto graph = Small(nodes, "clip");
					if (graph->mistakes.size() == 1 && graph->mistakes[0].node == each.node && graph->mistakes[0].message == each.message) continue;
					if (wrong++ == 0) first = Text("wanted \"%s\" at %s, got %d", each.message, each.node, static_cast<int>(graph->mistakes.size())) + (graph->mistakes.empty() ? "" : ": " + graph->mistakes[0].message + " at " + graph->mistakes[0].node);
				}
				check(wrong == 0, "wire_mistakes", wrong ? first : "found at the node that has them");
			}

			// Layered Blend: a branch takes its bone and all that hangs on it, over as many bones as it is told.
			void Branches()
			{
				const auto run = [&](const json& branches, json more = json::object())
				{
					more["pose"] = "b";
					more["branches"] = branches;
					const auto graph = Small(json::array({ { { "id", "a" }, { "type", "PlayClip" }, { "clip", "idle" }, { "rate", 0 } }, { { "id", "b" }, { "type", "PlayClip" }, { "clip", "pistol_aim" }, { "rate", 0 } },
						{ { "id", "mix" }, { "type", "LayeredBlend" }, { "base", "a" }, { "layers", json::array({ more }) } } }), "mix");
					const auto anim = std::make_unique<AnimInstance>();
					anim->Use(graph);
					anim->Update(0.0f);
					anim->GetPose();
					for (int i = 0; i < anim->NodeCount(); ++i)
						if (const auto* mix = dynamic_cast<const LayeredBlendNode*>(anim->Node(i))) return std::make_pair(mix->layers[0].cover.Covers(), anim->GetPose());
					return std::make_pair(std::vector<float>(), Pose());
				};
				const AnimSkeleton& skeleton = *graph->skeleton;
				const auto share = [&](const std::vector<float>& shares, const char* bone) { const int at = skeleton.FindBone(bone); return at < 0 || shares.empty() ? -1.0f : shares[at]; };
				const auto near = [](float a, float b) { return std::abs(a - b) < 0.001f; };

				const auto [arm, pose] = run(json::array({ { { "bone", "clavicle_r" } } }));
				const bool whole = near(share(arm, "clavicle_r"), 1) && near(share(arm, "hand_r"), 1) && near(share(arm, "clavicle_l"), 0) && near(share(arm, "spine_03"), 0);
				const auto [slow, slowPose] = run(json::array({ { { "bone", "spine_01" }, { "depth", 4 } } }));
				const bool over = near(share(slow, "pelvis"), 0) && near(share(slow, "spine_01"), 0.25f) && near(share(slow, "spine_02"), 0.5f) && near(share(slow, "spine_03"), 0.75f) && near(share(slow, "hand_l"), 1);
				const auto [cut, cutPose] = run(json::array({ { { "bone", "spine_01" } }, { { "bone", "clavicle_l" }, { "depth", -1 } } }));
				const bool out = near(share(cut, "spine_03"), 1) && near(share(cut, "hand_r"), 1) && near(share(cut, "clavicle_l"), 0) && near(share(cut, "hand_l"), 0);
				const auto [all, allPose] = run(json::array());
				const bool every = near(share(all, "pelvis"), 1) && near(share(all, "foot_l"), 1);

				check(whole && over && out && every && pose.skeleton == graph->skeleton, "branches",
					Text("a whole arm %d, over four bones %d (spine %.2f %.2f %.2f), an arm taken out %d, no branch is every bone %d, the pose brings its skeleton %d", whole, over,
						share(slow, "spine_01"), share(slow, "spine_02"), share(slow, "spine_03"), out, every, pose.skeleton == graph->skeleton));
			}

			void Mistakes()
			{
				json broken = file;
				json& nodes = broken["graph"]["nodes"];
				nodes[0]["arrows"][0]["when"] = "scarred and speed < 1";
				nodes[0]["arrows"][1]["to"] = "Stnd";
				for (json& node : nodes)
				{
					if (node["type"] == "TurnChain") node["bones"][2]["bone"] = "hed", node["yaww"] = 1;
					if (node["type"] == "LayeredBlend") node["base"] = "n_missing";
				}
				nodes.push_back({ { "id", "n_new" }, { "type", "PlayClp" } });

				const std::shared_ptr<const AnimGraphAsset> read = AnimGraphAsset::Read(broken, folder, "broken");
				const auto anim = std::make_unique<AnimInstance>();
				anim->Use(read);
				anim->Update(Step);
				const bool shows = anim->GetPose().Empty() == false;

				std::string all;
				for (const AnimMistake& mistake : read->mistakes) all += "; " + mistake.where + ": " + mistake.message;
				check(shows && read->mistakes.size() == 6, "broken_file", Text("%d mistakes, it still shows a pose%s", static_cast<int>(read->mistakes.size()), all.c_str()));
			}

			void States()
			{
				const std::unique_ptr<AnimInstance> anim = Make();
				std::string way;
				const auto state = [&]() { const StateMachineNode* machine = Machine(*anim); return machine->states[machine->current].name; };
				const auto go = [&](const json& values)
				{
					Set(*anim, values);
					anim->Update(Step);
					anim->GetPose();
					way += (way.empty() ? "" : " ") + state();
				};

				go({ { "crouched", true } });                             // appears crouched: at once
				const bool atOnce = Machine(*anim)->Share() >= 1.0f;
				go({ { "crouched", false } });
				go({ { "scared", true }, { "speed", 0.0 } });             // two arrows are possible one after the other
				go({ { "speed", 2.0 }, { "moveForward", 2.0 } });
				go({ { "speed", 0.0 }, { "moveForward", 0.0 } });
				go({ { "crouched", true } });
				check(atOnce && way == "Crouch Stand Scared Stand Scared Crouch", "states", way + (atOnce ? "" : "; the first frame blended"));
			}

			void Slots()
			{
				const std::unique_ptr<AnimInstance> anim = Make();
				for (int i = 0; i < 30; ++i) anim->Update(Step), anim->GetPose();

				const std::string clip = "pistol_fire";
				const MontageHandle shot = anim->PlayClip(clip, { .slot = "Action", .blendIn = 0.1f, .blendOut = 0.2f });
				const float length = anim->ClipLength(clip);
				float played = 0.0f;
				for (int i = 0; i < 600 && shot.IsPlaying(); ++i)
				{
					anim->Update(Step);
					anim->GetPose();
					played += Step;
				}
				const bool ends = std::abs(played - (length - std::min(0.2f, length * 0.5f))) < 2.5f * Step;

				// The same clip again is another one: the old handle is over.
				const MontageHandle second = anim->PlayClip(clip, { .slot = "Action" });
				const MontageHandle third = anim->PlayClip(clip, { .slot = "Action" });
				const bool replaced = second.IsPlaying() == false && third.IsPlaying();
				anim->StopSlot("Action");
				const bool stopped = anim->IsSlotBusy("Action") == false;
				const bool refused = !anim->PlayClip("no_such_clip", { .slot = "Action" });
				check(ends && replaced && stopped && refused, "slots", Text("%s is %.2f s long and leaves after %.2f s; started again: %s, stopped: %s, unknown clip refused: %s",
					clip.c_str(), length, played, replaced ? "yes" : "NO", stopped ? "yes" : "NO", refused ? "yes" : "NO"));
			}

			// Standing still: the old animator and the graph show the same clips, so they must look the same.
			void SameAsBefore()
			{
				struct Case { const char* name; json values; };
				const Case cases[] = {
					{ "idle", {} }, { "scared", { { "scared", true } } }, { "crouch", { { "crouched", true } } },
					{ "gun held", { { "weapon", "Held" } } }, { "gun ready", { { "weapon", "Ready" } } }, { "gun aimed", { { "weapon", "Aimed" } } },
					{ "aimed crouching", { { "weapon", "Aimed" }, { "crouched", true } } },
					{ "sword held", { { "weapon", "SwordHeld" } } }, { "sword", { { "weapon", "Sword" } } }, { "sword blocks", { { "weapon", "Sword" }, { "blocking", true } } },
				};

				for (const Case& each : cases)
				{
					const std::unique_ptr<AnimInstance> anim = Make();
					const std::unique_ptr<PreviewRival> old = MakeOld();
					if (old == nullptr) return;
					Set(*anim, each.values);

					AnimationPose before;
					Difference least{ 1e6f, 1e6f };
					std::vector<BoneTransform> a, b;
					for (int i = 0; i < 300; ++i)
					{
						anim->Update(Step);
						anim->GetPose();
						before = old->Update(*anim, Step);
						if (i < 180) continue;

						const std::vector<BoneTransform> now = ModelBones(anim->GetPose()), then = ModelBones(*graph->skeleton, before);
						const Difference difference = Compare(now, then);
						if (difference.degrees < least.degrees) least = difference, a = now, b = then;
					}

					check(least.degrees < 1.0f, "same_as_before", Text("%s: at most %.1f degrees (%s), %.1f cm (%s)", each.name, least.degrees,
						graph->skeleton->names[least.turned].c_str(), least.metres * 100.0f, graph->skeleton->names[least.moved].c_str()));
				}
			}

			// What is asked to look or aim 30 degrees aside does that, no more and no less, and does not tilt. Yaw as in the
			// whole engine: positive is to the left.
			void Turns()
			{
				struct Case { const char* name; json still, turned; const char* bone; float yaw, pitch; };
				const Case cases[] = {
					{ "look aside", {}, { { "gazeYaw", 50.0 } }, "head", 50, 0 }, { "look down", {}, { { "gazePitch", 30.0 } }, "head", 0, 30 },
					{ "aim aside", { { "weapon", "Aimed" } }, { { "aimYaw", 25.0 } }, "weapon", 25, 0 }, { "aim down", { { "weapon", "Aimed" } }, { { "aimPitch", 30.0 } }, "weapon", 0, 30 },
					{ "aim up", { { "weapon", "Aimed" } }, { { "aimPitch", -30.0 } }, "weapon", 0, -30 },
				};
				for (const Case& each : cases)
				{
					const int bone = graph->skeleton->FindBone(each.bone);
					const auto direction = [&](const auto& pose)
					{
						const auto turn = [&](bool turned)
						{
							const std::unique_ptr<AnimInstance> anim = Make();
							const std::unique_ptr<PreviewRival> old = MakeOld();
							Set(*anim, each.still);
							if (turned) Set(*anim, each.turned);
							std::vector<BoneTransform> bones;
							for (int i = 0; i < 120; ++i) anim->Update(Step), bones = pose(*anim, old.get());
							return bones[bone].rotation;
						};
						const glm::vec3 way = turn(true) * glm::inverse(turn(false)) * MathHelper::GetForwardVector(glm::vec3(0.0f));
						return glm::vec2(glm::degrees(std::atan2(way.x, way.z)), glm::degrees(std::asin(std::clamp(-way.y, -1.0f, 1.0f))));
					};
					const glm::vec2 now = direction([&](AnimInstance& anim, PreviewRival*) { return ModelBones(anim.GetPose()); });
					const glm::vec2 then = MakeOld() ? direction([&](AnimInstance& anim, PreviewRival* old) { return ModelBones(*graph->skeleton, old->Update(anim, Step)); }) : glm::vec2(0.0f);
					check(glm::distance(now, glm::vec2(each.yaw, each.pitch)) < 1.0f, "turns", Text("%s: the %s turns %.1f aside and %.1f down, asked for %.0f and %.0f; before %.1f and %.1f", each.name, each.bone, now.x, now.y, each.yaw, each.pitch, then.x, then.y));
				}
			}

			struct Slide { float mean = 0.0f, worst = 0.0f; };

			// How fast a foot that is on the ground moves over it, while the character walks as asked.
			template<class Bones> Slide Measure(float speed, float angle, const Bones& bones) const
			{
				std::vector<int> feet;
				for (int i = 0; i < graph->skeleton->BoneCount(); ++i)
					if (RoleOfBone(graph->skeleton->names[i]) == BoneRole::Foot) feet.push_back(i);

				const float a = glm::radians(angle);
				const glm::vec3 velocity = MathHelper::GetForwardVector(glm::vec3(0.0f)) * (speed * std::cos(a)) + MathHelper::GetRightVector(glm::vec3(0.0f)) * (speed * std::sin(a));
				const int count = 240;

				std::vector<std::vector<glm::vec3>> places(feet.size());
				for (int i = 0; i < 60 + count; ++i)
				{
					const std::vector<BoneTransform> now = bones();
					if (i < 60) continue;
					for (size_t f = 0; f < feet.size(); ++f) places[f].push_back(now[feet[f]].position + velocity * (Step * i));
				}

				Slide slide;
				int samples = 0;
				for (const std::vector<glm::vec3>& path : places)
				{
					float low = 1e6f;
					for (const glm::vec3& point : path) low = std::min(low, point.y);

					// The middle of a contact: while the foot rolls on and off, its bone moves in the clips too.
					for (size_t i = 2; i + 2 < path.size(); ++i)
					{
						if (path[i - 2].y > low + 0.02f || path[i + 2].y > low + 0.02f || path[i].y > low + 0.02f) continue;
						const glm::vec3 moved = path[i + 1] - path[i - 1];
						const float now = glm::length(glm::vec2(moved.x, moved.z)) / (2.0f * Step);
						slide.mean += now;
						slide.worst = std::max(slide.worst, now);
						++samples;
					}
				}
				if (samples) slide.mean /= samples;
				return slide;
			}

			void Feet()
			{
				struct Case { const char* name; float speed, angle; };
				const Case cases[] = {
					{ "routine walk", 1.9f, 0 }, { "slow walk", 0.8f, 0 }, { "chase", 4.5f, 0 }, { "run", 5.0f, 0 }, { "between walk and run", 2.6f, 0 },
					{ "aside", 1.8f, 90 }, { "aside to the left", 1.8f, -90 }, { "diagonal", 1.8f, 45 }, { "backs off", 2.2f, 180 }, { "back and aside", 2.2f, 135 }, { "to a post", 2.8f, 60 },
				};

				float graphs = 0.0f, olds = 0.0f;
				for (const Case& each : cases)
				{
					const std::unique_ptr<AnimInstance> anim = Make();
					Set(*anim, Walk(each.speed, each.angle));
					const Slide now = Measure(each.speed, each.angle, [&]() { anim->Update(Step); return ModelBones(anim->GetPose()); });

					Slide then;
					const std::unique_ptr<PreviewRival> old = MakeOld();
					if (old) then = Measure(each.speed, each.angle, [&]() { return ModelBones(*graph->skeleton, old->Update(*anim, Step)); });

					graphs += now.mean;
					olds += then.mean;
					// The run clip itself slides at 0.58 at its own speed; between clips that stand on their feet for different times it is more.
					check(now.mean < 0.35f || (old && now.mean < then.mean * 0.85f), "feet", Text("%s, %.1f m/s at %.0f degrees: a planted foot slides at %.2f m/s, before %.2f", each.name, each.speed, each.angle, now.mean, then.mean));
				}
				const int count = static_cast<int>(std::size(cases));
				check(graphs < olds, "feet_all", Text("on average %.2f m/s, before %.2f", graphs / count, olds / count));
			}

			// A minute of a guard's life: how suddenly the bones change what they do, against the old animator.
			void Smoothness()
			{
				const std::unique_ptr<AnimInstance> anim = Make();
				const std::unique_ptr<PreviewRival> old = MakeOld();

				struct Moment { float at; json values; const char* clip; };
				const std::vector<Moment> life = {
					{ 0.0f, Walk(0, 0), nullptr }, { 1.0f, Walk(1.9f, 0), nullptr }, { 3.0f, { { "weapon", "Held" } }, nullptr }, { 4.0f, { { "weapon", "Ready" } }, nullptr },
					{ 5.0f, Walk(2.8f, 60), nullptr }, { 6.0f, { { "weapon", "Aimed" }, { "aimYaw", 20.0 }, { "aimPitch", 5.0 } }, nullptr }, { 6.8f, json::object(), "pistol_fire" }, { 7.2f, json::object(), "pistol_fire" },
					{ 8.0f, Walk(2.2f, 180), nullptr }, { 9.0f, { { "crouched", true } }, nullptr }, { 9.1f, Walk(0, 0), nullptr }, { 10.0f, { { "crouched", false }, { "weapon", "Sword" }, { "aimYaw", 0.0 }, { "aimPitch", 0.0 } }, nullptr },
					{ 11.0f, { { "blocking", true } }, nullptr }, { 11.2f, { { "blocking", false } }, nullptr }, { 11.4f, { { "blocking", true } }, nullptr }, { 12.0f, Walk(1.8f, 90), nullptr }, { 13.0f, Walk(1.8f, -90), nullptr },
					{ 14.0f, { { "weapon", "Holstered" }, { "blocking", false } }, nullptr }, { 15.0f, Walk(5.0f, 0), nullptr }, { 17.0f, Walk(0, 0), nullptr }, { 18.0f, { { "scared", true } }, nullptr }, { 19.0f, Walk(5.5f, 0), nullptr }, { 21.0f, Walk(0, 0), nullptr },
				};

				struct Watch
				{
					std::vector<BoneTransform> last, before;
					float jerk = 0.0f, at = 0.0f;
					int bone = 0;

					// The change of a bone's turning from one frame to the next, degrees per frame.
					void See(const std::vector<BoneTransform>& now, float time)
					{
						if (before.size() == now.size())
							for (size_t i = 0; i < now.size(); ++i)
							{
								const glm::quat a = last[i].rotation * glm::inverse(before[i].rotation), b = now[i].rotation * glm::inverse(last[i].rotation);
								const float change = DegreesBetween(a, b);
								if (change > jerk) jerk = change, at = time, bone = static_cast<int>(i);
							}
						before = std::move(last);
						last = now;
					}
				};

				Watch now, then;
				size_t next = 0;
				for (int i = 0; i < 1380; ++i)
				{
					const float time = i * Step;
					while (next < life.size() && life[next].at <= time)
					{
						Set(*anim, life[next].values);
						if (life[next].clip)
						{
							anim->PlayClip(life[next].clip, { .slot = "Arms" });
							if (old) old->Play("Arms", life[next].clip, false, 0.1f, 0.3f);
						}
						++next;
					}
					anim->Update(Step);
					now.See(ModelBones(anim->GetPose()), time);
					if (old) then.See(ModelBones(*graph->skeleton, old->Update(*anim, Step)), time);
				}

				const auto& names = graph->skeleton->names;
				check(old == nullptr || now.jerk <= then.jerk, "smoothness", Text("23 seconds of a guard: the most sudden change is %.1f degrees from one frame to the next (%s at %.2f s), before %.1f (%s at %.2f s)",
					now.jerk, names[now.bone].c_str(), now.at, then.jerk, old ? names[then.bone].c_str() : "-", then.at));
			}

			// A changed graph takes over from the running one.
			void Exchange()
			{
				const std::unique_ptr<AnimInstance> anim = Make();
				Set(*anim, { { "crouched", true } });
				Set(*anim, Walk(1.1f, 0));
				for (int i = 0; i < 90; ++i) anim->Update(Step), anim->GetPose();
				const std::vector<BoneTransform> before = ModelBones(anim->GetPose());

				anim->Use(AnimGraphAsset::Read(file, folder, "again"));
				anim->Update(0.0f);
				const Difference difference = Compare(before, ModelBones(anim->GetPose()));
				check(difference.degrees < 0.1f && Machine(*anim)->inState > 1.0f, "exchange", Text("the same graph loaded again in the middle of a step: %.3f degrees off, %.1f s in its state", difference.degrees, Machine(*anim)->inState));
			}

			void Anything()
			{
				const std::unique_ptr<AnimInstance> anim = Make();
				std::mt19937 random(7);
				const auto between = [&random](float from, float to) { return std::uniform_real_distribution<float>(from, to)(random); };
				const auto& clips = graph->skeleton->clips;
				int bad = 0;
				float farthest = 0.0f;

				for (int i = 0; i < 20000; ++i)
				{
					if (random() % 20 == 0)
						for (const AnimVariable& variable : graph->variables.all)
						{
							if (random() % 3) continue;
							if (variable.type.kind == ValueKind::Float) anim->Set(variable.name, between(variable.range.x * 2.0f, variable.range.y * 2.0f));
							else if (variable.type.kind == ValueKind::Enum) anim->Set(variable.name, variable.type.of->entries[random() % variable.type.of->entries.size()]);
							else anim->Set(variable.name, random() % 2 == 0);
						}
					if (random() % 50 == 0) anim->PlayClip(clips[random() % clips.size()].name, { .slot = graph->slots[random() % graph->slots.size()], .speed = between(0.2f, 3.0f), .loop = random() % 4 == 0 });
					if (random() % 200 == 0) anim->StopSlot(graph->slots[random() % graph->slots.size()]);

					anim->Update(random() % 30 == 0 ? 0.0f : between(0.002f, 0.1f));
					if (random() % 10 == 0) continue;   // off screen
					for (const BoneTransform& bone : ModelBones(anim->GetPose()))
					{
						const float length = glm::length(bone.position);
						if (std::isfinite(length) == false || std::abs(glm::length(bone.rotation) - 1.0f) > 0.01f) ++bad;
						else farthest = std::max(farthest, length);
					}
				}
				check(bad == 0 && farthest < 6.0f, "anything", Text("20000 frames with random values, clips and frame times: %d broken bones, the farthest %.1f m away", bad, farthest));
			}

			void Cost()
			{
				const std::unique_ptr<AnimInstance> anim = Make();
				const std::unique_ptr<PreviewRival> old = MakeOld();
				Set(*anim, Walk(2.8f, 60));
				Set(*anim, { { "weapon", "Aimed" }, { "aimYaw", 10.0 }, { "gazeYaw", 10.0 } });

				const auto time = [](const auto& run)
				{
					for (int i = 0; i < 60; ++i) run();
					const auto from = std::chrono::steady_clock::now();
					for (int i = 0; i < 2000; ++i) run();
					return std::chrono::duration<float, std::micro>(std::chrono::steady_clock::now() - from).count() / 2000.0f;
				};
				const float update = time([&]() { anim->Update(Step); });
				const float pose = time([&]() { anim->Update(Step); anim->GetPose(); }) - update;
				const float convert = time([&]() { anim->GetPose().ToAnimationPose(); });
				const float before = old ? time([&]() { old->Update(*anim, Step); }) : 0.0f;
				check(old == nullptr || update + pose + convert < before, "cost", Text("a walking guard that aims: %.1f us a frame, %.1f for its pose, %.1f to hand it over; before %.1f", update, pose, convert, before));
			}
		};
	}

	void RunGraphTest(const std::string& graphPath, const CheckFunction& check)
	{
		Test(graphPath, check).Run();
		RunPoseTest(graphPath, check);
		RunNotifyTest(graphPath, check);
		RunRootMotionTest(graphPath, check);
		RunSaveTest(graphPath, check);
		RunChildTest(graphPath, check);
	}
}
