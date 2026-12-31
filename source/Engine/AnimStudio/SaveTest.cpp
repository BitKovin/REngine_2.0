#include "GraphTest.h"

#include <memory>
#include <random>

#include "../AnimGraph/AnimInstance.h"
#include "../AnimGraph/StateMachine.h"
#include "GraphTestTools.h"

using nlohmann::json;

namespace AnimStudio
{
	namespace
	{
		constexpr float Step = 1.0f / 60.0f;

		// A character that is saved and loaded has to go on as if nothing had happened.
		class SaveTest
		{
		public:

			SaveTest(const std::string& path, const CheckFunction& to) : check(to), graph(AnimGraphAsset::Load(path)) {}

			void Run()
			{
				if (graph == nullptr || graph->slots.empty()) return check(false, "save", "the graph does not load, or has no slot");

				GoesOn();
				ShowsAtOnce();
				Notifies();
				Handles();
				ChangedGraph();
			}

		private:

			const CheckFunction& check;
			std::shared_ptr<const AnimGraphAsset> graph;

			std::unique_ptr<AnimInstance> Make() const
			{
				auto anim = std::make_unique<AnimInstance>();
				anim->Use(graph);
				return anim;
			}

			// What a game does: a new character, its state from the text of the file, and the variables from its own code.
			std::unique_ptr<AnimInstance> Loaded(const AnimInstance& from) const
			{
				auto anim = Make();
				anim->Restore(json::parse(from.Save().dump(), nullptr, false));
				for (const AnimVariable& variable : graph->variables.all) anim->SetJson(variable.name, from.GetJson(variable.name));
				return anim;
			}

			static std::string StatesOf(const AnimInstance& anim)
			{
				std::string states;
				for (int i = 0; i < anim.NodeCount(); ++i)
					if (const auto* machine = dynamic_cast<const StateMachineNode*>(anim.Node(i)); machine && machine->current >= 0)
						states += machine->states[machine->current].name + Text(" %.2f ", machine->inState);
				return states;
			}

			static std::string SlotsOf(const AnimInstance& anim)
			{
				std::string plays;
				for (int i = 0; i < anim.SlotCount(); ++i)
					if (const AnimInstance::SlotPlay& play = anim.Slot(i); play.over == false) plays += play.montage->name + Text(" %.2f ", play.time);
				return plays;
			}

			void SetAnything(AnimInstance& anim, std::mt19937& random) const
			{
				for (const AnimVariable& variable : graph->variables.all)
				{
					if (variable.type.kind == ValueKind::Bool) anim.Set(variable.name, random() % 2 == 0);
					else if (variable.type.kind == ValueKind::Enum) anim.Set(variable.name, variable.type.of->entries[random() % variable.type.of->entries.size()]);
					else if (variable.type.kind == ValueKind::Float) anim.Set(variable.name, std::uniform_real_distribution<float>(-3.0f, 3.0f)(random));
				}
			}

			// Saved in the middle of anything. The blends that ran then are over after a while, and from there on both are the same.
			void GoesOn()
			{
				std::mt19937 random(7);
				const std::vector<AnimClip>& clips = graph->skeleton->clips;
				int runs = 0, wrong = 0;
				Difference most;
				std::string first;

				for (; runs < 60; ++runs)
				{
					const std::unique_ptr<AnimInstance> played = Make();
					for (int i = 0, count = 30 + random() % 200; i < count; ++i)
					{
						if (i % 40 == 0) SetAnything(*played, random);
						if (random() % 60 == 0)
							played->PlayClip(clips[random() % clips.size()].name, { .slot = graph->slots[random() % graph->slots.size()], .speed = 0.5f + random() % 3, .loop = random() % 3 == 0, .hold = random() % 3 == 0 });
						played->Update(Step);
						if (random() % 4) played->GetPose();   // off screen now and then
					}

					const std::unique_ptr<AnimInstance> loaded = Loaded(*played);
					for (int i = 0; i < 120; ++i)
						for (AnimInstance* each : { played.get(), loaded.get() }) each->Update(Step), each->GetPose();

					const Difference difference = Compare(ModelBones(played->GetPose()), ModelBones(loaded->GetPose()));
					if (difference.degrees > most.degrees) most = difference;
					const std::string before = StatesOf(*played) + "/ " + SlotsOf(*played), after = StatesOf(*loaded) + "/ " + SlotsOf(*loaded);
					if (before == after && difference.degrees < 0.5f) continue;
					if (++wrong == 1) first = Text("; run %d: %s, loaded %s, %.1f degrees", runs, before.c_str(), after.c_str(), difference.degrees);
				}
				check(wrong == 0, "save_goes_on", Text("%d of %d characters go on another way after loading, at most %.2f degrees apart%s", wrong, runs, most.degrees, first.c_str()));
			}

			// No blend is running: the first pose after loading is the one that came next anyway, also with a clip that covers all.
			void ShowsAtOnce()
			{
				float most = 0.0f;
				for (const std::string& slot : graph->slots)
				{
					const std::unique_ptr<AnimInstance> played = Make();
					std::mt19937 random(3);
					SetAnything(*played, random);
					for (int i = 0; i < 180; ++i)
					{
						if (i == 60) played->PlayClip(graph->skeleton->clips.front().name, { .slot = slot, .loop = true });
						played->Update(Step);
						played->GetPose();
					}
					const std::unique_ptr<AnimInstance> loaded = Loaded(*played);
					for (AnimInstance* each : { played.get(), loaded.get() }) each->Update(Step);
					most = std::max(most, Compare(ModelBones(played->GetPose()), ModelBones(loaded->GetPose())).degrees);
				}
				check(most < 0.5f, "save_at_once", Text("the first pose after loading is %.2f degrees from the one that would have come", most));
			}

			// An event before the save does not come again, one after it still comes, at the same time.
			void Notifies()
			{
				const AnimClip* clip = nullptr;
				for (const AnimClip& each : graph->skeleton->clips)
					if (each.marks && each.marks->size() == 1 && each.marks->front().lasts == false && each.marks->front().start > 0.2f && each.length > each.marks->front().start + 0.7f) clip = &each;
				if (clip == nullptr) return;

				const float at = clip->marks->front().start;
				for (const float saved : { at - 0.1f, at + 0.1f })
				{
					const std::unique_ptr<AnimInstance> played = Make();
					played->PlayClip(clip->name, { .slot = graph->slots.front() });
					int before = 0, after = 0;
					float time = 0.0f, came = -1.0f;
					for (; time < saved; time += Step) played->Update(Step), before += static_cast<int>(played->Came().size());

					const std::unique_ptr<AnimInstance> loaded = Loaded(*played);
					const float expected = loaded->PlayingIn(graph->slots.front()).TimeOf(clip->marks->front().name);
					for (; time < clip->length; time += Step)
					{
						loaded->Update(Step);
						if (loaded->Came().empty() == false) came = time;
						after += static_cast<int>(loaded->Came().size());
					}
					check(before + after == 1 && (after == 0 ? expected < 0.0f : std::abs(came - at) < 0.05f), "save_notifies",
						Text("%s has \"%s\" at %.2f s, saved at %.2f s: it came %d times before and %d times after loading", clip->name.c_str(), clip->marks->front().name.c_str(), at, saved, before, after));
				}
			}

			// What the game had told a montage still holds.
			void Handles()
			{
				const std::unique_ptr<AnimInstance> played = Make();
				const std::string clip = graph->skeleton->clips.front().name;
				const MontageHandle handle = played->PlayClip(clip, { .slot = graph->slots.front(), .speed = 0.5f, .hold = true });
				played->Update(Step);
				MontageHandle(handle).Pause();
				played->Update(Step);

				const std::unique_ptr<AnimInstance> loaded = Loaded(*played);
				MontageHandle again = loaded->PlayingIn(graph->slots.front());
				const float before = again.Time();
				loaded->Update(Step);
				const bool waits = again.IsPlaying() && again.Time() == before && again.Id() == handle.Id();
				again.Resume();
				for (int i = 0; i < 600; ++i) loaded->Update(Step);
				const bool holds = again.IsPlaying();
				const MontageHandle next = loaded->PlayClip(clip, { .slot = graph->slots.front() });
				check(waits && holds && next.Id() > handle.Id(), "save_handles", Text("paused after loading: %s, holds its last frame: %s, the next one has a number of its own: %s", waits ? "yes" : "NO", holds ? "yes" : "NO", next.Id() > handle.Id() ? "yes" : "NO"));
			}

			// The graph was changed since the game was saved, or the file is broken: what is unknown is left out.
			void ChangedGraph()
			{
				const std::unique_ptr<AnimInstance> played = Make();
				for (int i = 0; i < 60; ++i) played->Update(Step);
				played->PlayClip(graph->skeleton->clips.front().name, { .slot = graph->slots.front(), .loop = true });
				played->SavePose("kept");
				played->Update(Step);
				const json good = played->Save();

				json gone = good;
				for (auto& [id, node] : gone["nodes"].items())
					if (node["state"].contains("current")) node["state"]["current"] = "a state that is gone";
				gone["nodes"]["n_gone"] = { { "shows", true }, { "state", { { "time", 1.0 } } } };
				gone["slots"][graph->slots.front()]["name"] = "a clip that is gone";
				gone["slots"]["a slot that is gone"] = good["slots"][graph->slots.front()];
				gone["poses"]["kept"]["a bone that is gone"] = { 0, 0, 0, 1, 0, 0, 0, 1, 1, 1 };

				json broken = good;
				for (auto& [id, node] : broken["nodes"].items())
					for (auto& [field, value] : node["state"].items()) value = "nonsense";
				broken["slots"][graph->slots.front()]["time"] = nullptr;
				broken["poses"]["kept"] = json::array({ 1, 2 });

				int bad = 0;
				for (const json& each : { gone, broken, json(), json(5), json::array(), json{ { "nodes", 1 }, { "slots", "x" } } })
				{
					const std::unique_ptr<AnimInstance> loaded = Make();
					loaded->Restore(each);
					loaded->GetPose();
					for (int i = 0; i < 90; ++i) loaded->Update(Step);
					for (const BoneTransform& bone : ModelBones(loaded->GetPose()))
						if (std::isfinite(glm::length(bone.position)) == false || std::abs(glm::length(bone.rotation) - 1.0f) > 0.01f) ++bad;
				}
				check(bad == 0, "save_changed_graph", Text("6 files with unknown names and wrong values: %d broken bones", bad));
			}
		};
	}

	void RunSaveTest(const std::string& graphPath, const CheckFunction& check)
	{
		SaveTest(graphPath, check).Run();
	}
}
