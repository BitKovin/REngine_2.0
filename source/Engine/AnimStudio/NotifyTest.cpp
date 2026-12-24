#include "GraphTest.h"

#include <filesystem>
#include <fstream>
#include <functional>

#include "../AnimGraph/AnimInstance.h"
#include "../FileSystem/FileSystem.h"
#include "../SkeletalMesh.hpp"
#include "GraphTestTools.h"

using nlohmann::json;

namespace AnimStudio
{
	namespace
	{
		constexpr float Step = 1.0f / 60.0f;

		// Notifies and montages. The clips of the model get events of their own for it, as the editor hands them over.
		class NotifyTest
		{
		public:

			NotifyTest(const std::string& path, const CheckFunction& to) : check(to)
			{
				folder = path.substr(0, path.find_last_of('/') + 1);
				file = json::parse(FileSystemEngine::ReadFile(path), nullptr, false);
				if (file.is_object() == false) return;
				file.erase("functions");
				model = file.value("model", std::string());
				before = json::parse(FileSystemEngine::ReadFile(model + ".skmm"), nullptr, false);
				skeleton = AnimSkeleton::Of(model);
			}

			void Run()
			{
				if (skeleton == nullptr || before.is_object() == false) return check(false, "notifies", "the model does not load");
				walk = skeleton->clips[skeleton->FindClip("walk")].length;
				run = skeleton->clips[skeleton->FindClip("run")].length;

				meta = before;
				Give(meta, "walk", { Event("begins", 0.0f), Event("foot_l", 0.1f), Event("foot_r", walk * 0.5f), Event("ends", walk) }, { Range("cut", 0.2f, 0.4f), Range("whole", 0.0f, walk) });
				Give(meta, "run", { Event("foot_l", 0.05f), Event("foot_r", run * 0.6f) }, { Range("cut", 0.0f, 0.2f) });
				AnimSkeleton::UseMeta(model, meta);

				LongAndShortFrames();
				Weights();
				EndsAlwaysCome();
				OtherSide();
				States();
				Montages();
				MontageEnds();
				MontageControl();
				MontagePose();
				Mistakes();
				Listeners();

				AnimSkeleton::UseMeta(model, before);
				Shared();
				OldEditor();
			}

		private:

			const CheckFunction& check;
			std::string folder, model;
			json file, before, meta;
			std::shared_ptr<const AnimSkeleton> skeleton;
			float walk = 0.0f, run = 0.0f;

			static json Event(const char* name, float time) { return { { "eventName", name }, { "time", time }, { "userData1", "x" } }; }
			static json Range(const char* name, float start, float end) { return { { "name", name }, { "start", start }, { "end", end } }; }
			static void Give(json& meta, const std::string& clip, const json& events, const json& ranges)
			{
				json* entry = nullptr;
				for (json& each : meta["animations"]) if (each.value("animationName", std::string()) == clip) entry = &each;
				if (entry == nullptr) entry = &meta["animations"].emplace_back(json{ { "animationName", clip } });
				(*entry)["animationEvents"] = events;
				(*entry)["ranges"] = ranges;
			}
			static json Node(const char* id, const char* type, json fields = json::object())
			{
				fields["id"] = id;
				fields["type"] = type;
				return fields;
			}

			struct Shown
			{
				std::shared_ptr<const AnimGraphAsset> graph;
				std::unique_ptr<AnimInstance> anim = std::make_unique<AnimInstance>();
				std::string log;                    // "foot_l +cut -cut", with the ends of montages as "(name reason)"

				void Listen()
				{
					anim->OnNotify("", [this](const AnimNotify& n) { log += (log.empty() ? "" : " ") + std::string(n.kind == AnimNotify::Kind::Begin ? "+" : "") + n.name; });
					anim->OnNotifyRange("", nullptr, [this](const AnimNotify& n) { log += " -" + n.name + (n.cut ? "!" : ""); });
					anim->OnMontageEnd([this](const MontageEnd& end)
					{
						const char* const reasons[] = { "finished", "stopped", "replaced", "not started" };
						log += " (" + end.name + " " + reasons[static_cast<int>(end.reason)] + ")";
					});
				}
				void Run(float seconds, float step = Step, bool shows = false)
				{
					for (int i = 0, count = static_cast<int>(std::round(seconds / step)); i < count; ++i)
					{
						anim->Update(step);
						if (shows) anim->GetPose();
					}
				}
				std::string Take() { return std::exchange(log, {}); }
			};

			std::unique_ptr<Shown> Show(const json& nodes, const char* output, const json& montages = json::object(), const json& variables = json::array()) const
			{
				json small = file;
				small["graph"] = { { "nodes", nodes }, { "output", output } };
				small["variables"] = variables;
				small["montages"] = montages;
				auto shown = std::make_unique<Shown>();
				shown->graph = AnimGraphAsset::Read(small, folder, "small");
				shown->anim->Use(shown->graph);
				shown->Listen();
				return shown;
			}
			std::unique_ptr<Shown> InSlot(const json& montages) const
			{
				return Show(json::array({ Node("under", "RestPose"), Node("slot", "Slot", { { "pose", "under" }, { "name", "Action" }, { "blendIn", 0.0f }, { "blendOut", 0.0f } }) }), "slot", montages);
			}

			static int Count(const std::string& log, const std::string& word)
			{
				int count = 0;
				const std::string all = " " + log + " ", asked = " " + word + " ";
				for (size_t at = all.find(asked); at != std::string::npos; at = all.find(asked, at + 1)) ++count;
				return count;
			}

			// ------------------------------------------------------------------------------------------------------------

			// The same time in frames of any length tells the same, in the same order, and as often as there is.
			void LongAndShortFrames()
			{
				const json space = json::parse(R"({ "x": { "min": 0, "max": 1 }, "points": [ { "clip": "walk", "at": [0, 0] }, { "clip": "run", "at": [1, 0] } ] })");
				struct Case { std::string name; json node; float rate; bool counts; };
				const Case cases[] = {
					{ "forwards", Node("c", "PlayClip", { { "clip", "walk" }, { "rate", 1.0f } }), 1.0f, true },
					{ "faster", Node("c", "PlayClip", { { "clip", "walk" }, { "rate", 2.3f } }), 2.3f, true },
					{ "backwards", Node("c", "PlayClip", { { "clip", "walk" }, { "rate", -1.0f } }), 1.0f, false },
					{ "once", Node("c", "PlayClip", { { "clip", "walk" }, { "loop", false } }), 1.0f, false },
					{ "random clips", Node("c", "RandomClips", { { "clips", { { { "clip", "walk" }, { "least", 3 }, { "most", 3 } } } }, { "change", 0.0f } }), 1.0f, false } };

				std::string wrong;
				const float seconds = 6.0f;
				for (const Case& each : cases)
				{
					std::string first;
					for (const float step : { 1.0f / 200.0f, 1.0f / 60.0f, 0.1f, 0.5f, 3.0f })
					{
						auto shown = Show(json::array({ each.node }), "c");
						shown->anim->Update(0.0f);
						shown->Run(seconds, step);
						const std::string log = shown->Take();
						if (first.empty()) first = log;
						else if (log != first) wrong += Text("; %s at %.3f s: %s | %s", each.name.c_str(), step, log.c_str(), first.c_str());
					}
					if (each.counts == false) continue;
					const auto often = [&](float at) { return static_cast<int>(std::floor((seconds * each.rate - at) / walk)) + 1; };
					if (Count(first, "foot_l") != often(0.1f) || Count(first, "foot_r") != often(walk * 0.5f) || Count(first, "begins") != often(0.0f) || Count(first, "ends") != often(walk)
						|| Count(first, "+cut") != often(0.2f) || Count(first, "-cut") != often(0.4f) || Count(first, "+whole") != 1 || Count(first, "-whole") != 0)
						wrong += "; " + each.name + ": " + first;
				}

				// Of a blend space only the heaviest clip is heard, and its feet not twice when that changes.
				json content = file;
				content["blendSpaces"] = { { "both", space } };
				content["variables"] = json::array({ { { "name", "x" }, { "type", "float" } } });
				content["graph"] = { { "nodes", json::array({ Node("c", "BlendSpace", { { "space", "both" }, { "x", "x" } }) }) }, { "output", "c" } };
				std::string spaces;

				// The events of the steps are where the feet land in each clip.
				json steps = before;
				if (const auto graph = AnimGraphAsset::Read(content, folder, "small"); graph->blendSpaces.empty() == false)
					for (const BlendSpace::Point& point : graph->blendSpaces[0]->points)
					{
						json events = json::array();
						for (const auto& landing : point.steps.landings) events.push_back(Event(landing.foot == 0 ? "foot_l" : "foot_r", landing.time));
						Give(steps, point.clipName.c_str(), events, json::array());
					}
				AnimSkeleton::UseMeta(model, steps);

				for (const float step : { 1.0f / 200.0f, 0.1f })
				{
					Shown shown;
					shown.graph = AnimGraphAsset::Read(content, folder, "small");
					shown.anim->Use(shown.graph);
					shown.Listen();
					float at = 0.0f;
					for (; at < seconds; at += step) shown.anim->Set("x", at / seconds), shown.anim->Update(step);
					std::string feet;
					for (size_t i = 0; i < shown.log.size(); ++i) if (shown.log.compare(i, 5, "foot_") == 0) feet += shown.log[i + 5];
					bool inTurn = feet.size() > 8;
					for (size_t i = 1; i < feet.size(); ++i) inTurn = inTurn && feet[i] != feet[i - 1];
					if (inTurn == false) wrong += "; the blend space steps " + feet;
					if (step < 0.05f) spaces = feet;
				}
				AnimSkeleton::UseMeta(model, meta);
				check(wrong.empty(), "notify_frames", Text("%d ways to play a clip tell the same in frames of 5 ms to 3 s, none lost, none twice; feet of a walk that becomes a run: %s%s", static_cast<int>(std::size(cases)), spaces.c_str(), wrong.c_str()));
			}

			void Weights()
			{
				const auto blend = [&](float weight, float from)
				{
					auto shown = Show(json::array({ Node("a", "PlayClip", { { "clip", "walk" }, { "eventsFrom", from } }), Node("b", "PlayClip", { { "clip", "run" }, { "eventsFrom", from } }), Node("x", "Blend", { { "a", "a" }, { "b", "b" }, { "weight", weight } }) }), "x");
					shown->Run(walk * 0.4f);
					return std::pair(Count(shown->log, "begins"), Count(shown->log, "foot_l"));
				};
				const auto lighter = blend(0.3f, 0.5f), heavier = blend(0.7f, 0.5f), all = blend(0.7f, 0.0f);

				// Below a slot that covers it, the walk goes on and is not heard; a clip that is added covers nothing.
				auto covered = Show(json::array({ Node("under", "PlayClip", { { "clip", "walk" } }), Node("slot", "Slot", { { "pose", "under" }, { "name", "Action" }, { "blendIn", 0.0f }, { "blendOut", 0.0f } }) }), "slot");
				covered->Run(0.05f);
				covered->anim->PlayClip("idle", { .slot = "Action", .loop = true });
				covered->Take();
				covered->Run(walk);
				const std::string quiet = covered->Take();
				covered->anim->StopSlot("Action");
				covered->Run(walk * 1.05f);
				const std::string again = covered->Take();

				const bool isRight = lighter == std::pair(1, 1) && heavier == std::pair(0, 1) && all.first == 1 && all.second == 2 && quiet == " -whole!" && Count(again, "foot_l") == 1 && Count(again, "+whole") == 1;
				check(isRight, "notify_weights", Text("mixed 30:70 only the heavier clip is heard (%d %d, %d %d, from 0 on %d %d); a walk that is covered is silent (\"%s\") and heard again after", lighter.first, lighter.second, heavier.first, heavier.second, all.first, all.second, quiet.c_str())
					+ (isRight ? "" : "; after: " + again));
			}

			void EndsAlwaysCome()
			{
				std::string wrong;
				const auto expect = [&](const char* what, const std::string& log, const std::string& should) { if (log != should) wrong += Text("; %s: \"%s\", not \"%s\"", what, log.c_str(), should.c_str()); };

				const json two = json::array({ Node("a", "PlayClip", { { "clip", "walk" } }), Node("b", "PlayClip", { { "clip", "idle" } }), Node("x", "BlendByBool", { { "whenTrue", "a" }, { "whenFalse", "b" }, { "value", "on" } }) });
				const json on = json::array({ { { "name", "on" }, { "type", "bool" }, { "default", true } } });
				auto shown = Show(two, "x", json::object(), on);
				shown->Run(0.3f);
				shown->Take();
				shown->anim->Set("on", false);
				shown->Run(0.1f);
				expect("the branch is left", shown->Take(), " -whole! -cut!");
				shown->anim->Set("on", true);
				shown->Run(0.3f);
				expect("it is shown again", shown->Take(), "+whole begins foot_l +cut");
				shown->anim->Use(Show(json::array({ Node("b", "PlayClip", { { "clip", "idle" } }) }), "b")->graph);
				shown->Run(0.05f);
				expect("another graph", shown->Take(), " -whole! -cut!");

				auto slot = InSlot(json::object());
				slot->anim->PlayClip("walk");
				slot->Run(0.3f);
				slot->Take();
				slot->anim->PlayClip("walk");
				slot->Run(0.05f);
				expect("replaced by the same clip", slot->Take(), " -whole! -cut! (walk replaced) +whole begins");
				slot->anim->StopSlot("Action");
				slot->Run(0.05f);
				expect("stopped", slot->Take(), " -whole! (walk stopped)");

				check(wrong.empty(), "notify_ends", "a range that is open ends when its branch is left, another graph comes, its clip is replaced or stopped" + wrong);
			}

			void OtherSide()
			{
				auto shown = Show(json::array({ Node("c", "PlayClip", { { "clip", "walk" } }), Node("m", "Mirror", { { "pose", "c" } }), Node("slot", "Slot", { { "pose", "under" }, { "name", "Action" } }), Node("under", "RestPose") }), "m");
				shown->Run(0.15f);
				const std::string mirrored = shown->Take();
				auto slot = InSlot(json::object());
				slot->anim->PlayClip("walk", { .mirrored = true });
				slot->Run(0.15f);
				const std::string played = slot->Take();
				check(mirrored == "+whole begins foot_r" && played == mirrored, "notify_mirror", "below a Mirror, and in a clip that is played mirrored, foot_l is told as foot_r: \"" + mirrored + "\", \"" + played + "\"");
			}

			void States()
			{
				const json nodes = json::array({ Node("m", "StateMachine", { { "start", "Stand" },
					{ "states", json::array({
						{ { "name", "Stand" }, { "pose", { { "output", "a" }, { "nodes", json::array({ Node("a", "PlayClip", { { "clip", "idle" } }) }) } } }, { "onEnter", "stands" }, { "onLeave", "no_stand" } },
						{ { "name", "Walk" }, { "pose", { { "output", "a" }, { "nodes", json::array({ Node("a", "PlayClip", { { "clip", "walk" } }) }) } } }, { "onEnter", "walks" }, { "onShown", "walks_now" } } }) },
					{ "arrows", json::array({
						{ { "from", { "Stand" } }, { "to", "Walk" }, { "when", "go" }, { "time", 0.2f }, { "onTaken", "goes" } },
						{ { "from", { "Walk" } }, { "to", "Stand" }, { "when", "Fired(\"foot_r\") and InRange(\"whole\")" }, { "time", 0.2f } } }) } }) });
				auto shown = Show(nodes, "m", json::object(), json::array({ { { "name", "go" }, { "type", "bool" } } }));
				shown->Run(0.1f);
				const std::string first = shown->Take();
				shown->anim->Set("go", true);
				shown->Run(0.05f);
				const std::string entered = shown->Take();
				shown->Run(0.2f);
				const std::string there = shown->Take();
				shown->anim->Set("go", false);
				shown->Run(walk * 0.5f - 0.25f + 3.0f * Step);
				const std::string back = shown->Take();
				std::string mistakes;
				for (const AnimMistake& mistake : shown->graph->mistakes) mistakes += "; " + mistake.where + ": " + mistake.message;

				const bool isRight = first == "stands" && entered == "no_stand goes walks +whole begins" && Count(there, "walks_now") == 1 && Count(there, "foot_l") == 1 && back.find("foot_r no_stand") == std::string::npos && Count(back, "stands") == 1 && back.find("foot_r") < back.find("stands") && mistakes.empty();
				check(isRight, "notify_states", "a machine tells \"" + first + "\", then \"" + entered + "\", then \"" + there + "\"; a rule that waits for a notify of the clip takes it back: \"" + back + "\"" + mistakes);
			}

			// ------------------------------------------------------------------------------------------------------------

			// Two clips, three sections; the middle one goes round until it is let go.
			json Hold() const
			{
				return { { "hold", { { "slot", "Action" }, { "blendIn", 0.0f }, { "blendOut", 0.1f }, { "change", 0.1f },
					{ "clips", json::array({ { { "clip", "walk" }, { "from", 0.0f }, { "to", 0.5f } }, { { "clip", "run" }, { "rate", 0.5f } } }) },
					{ "sections", json::array({ { { "name", "draw" }, { "at", 0.0f } }, { { "name", "hold" }, { "at", 0.3f }, { "next", "hold" } }, { { "name", "release" }, { "at", 0.5f } } }) },
					{ "animationEvents", json::array({ Event("held", 0.3f), Event("let_go", 0.5f) }) },
					{ "ranges", json::array({ Range("damage", 0.55f, 0.65f) }) } } } };
			}

			void Montages()
			{
				std::string first, wrong;
				for (const float step : { 1.0f / 200.0f, 1.0f / 50.0f, 0.1f })
				{
					auto shown = InSlot(Hold());
					const MontageHandle handle = shown->anim->Play("hold");
					shown->Run(1.0f, step);                               // draw 0.3, then round and round every 0.2
					const bool waits = handle.IsPlaying() && handle.Section() == "hold" && handle.RemainingTime() > 1000.0f;
					MontageHandle(handle).GoOnWith("release");
					shown->Run(0.1f + run * 2.0f, step);
					const std::string log = shown->Take();
					if (waits == false || handle.IsPlaying()) wrong += "; it does not wait, or does not end";
					if (first.empty()) first = log;
					else if (log != first) wrong += Text("; at %.3f s: %s", step, log.c_str());
				}
				if (Count(first, "held") < 4 || Count(first, "let_go") != 1 || Count(first, "+damage") != 1 || Count(first, "-damage") != 1 || first.rfind(" (hold finished)") != first.size() - 16) wrong += "; wrong";
				check(wrong.empty(), "montage_sections", "a section goes round until it is let go, the same in frames of 5 to 100 ms: " + first + wrong);
			}

			void MontageEnds()
			{
				auto shown = InSlot(Hold());
				shown->anim->Play("hold");
				shown->anim->Play("hold", { .section = "release" });
				shown->anim->Play("nothing");
				shown->Run(0.2f + run * 2.0f, Step, true);
				const std::string log = shown->Take();
				shown->anim->Play("hold").Stop();
				shown->Run(0.1f);
				const std::string stopped = shown->Take();
				const bool isRight = Count(log, "replaced)") == 1 && Count(log, "started)") == 1 && Count(log, "finished)") == 1 && stopped == " (hold stopped)";
				check(isRight, "montage_ends", "every Play has one end: " + log + " |" + stopped);
			}

			void MontageControl()
			{
				std::string wrong;
				const auto near = [&](const char* what, float value, float should, float by = 0.02f) { if (std::abs(value - should) > by) wrong += Text("; %s: %.3f, not %.3f", what, value, should); };

				// What is asked in advance is what comes.
				auto shown = InSlot(Hold());
				MontageHandle handle = shown->anim->Play("hold", { .section = "release", .speed = 1.5f });
				const float expected = handle.TimeOf("damage"), remaining = handle.RemainingTime();
				float came = -1.0f, ended = -1.0f;
				for (float at = Step; at < 5.0f && ended < 0.0f; at += Step)
				{
					shown->anim->Update(Step);
					if (came < 0.0f && shown->anim->InRange("damage")) came = at;
					if (handle.IsPlaying() == false) ended = at;
				}
				near("the damage comes", came, expected);
				near("the end comes", ended, remaining);
				near("it has no such notify", handle.TimeOf("nothing"), -1.0f);
				near("a walk in it", shown->anim->Play("hold").TimeOf("foot_l"), 0.1f, 0.001f);

				// The game's own clock, forwards, still and past the end.
				handle = shown->anim->Play("hold");
				shown->Take();
				handle.FollowClock(0.25f);
				shown->Run(0.5f);
				near("it stays where the clock is", handle.Time(), 0.25f, 0.001f);
				handle.FollowClock(0.58f);
				shown->Run(Step);
				const std::string followed = shown->Take();
				if (Count(followed, "foot_l") != 1 || Count(followed, "held") != 1 || Count(followed, "+damage") != 1) wrong += "; the clock: " + followed;
				handle.FollowClock(100.0f);
				shown->Run(Step);
				if (handle.IsPlaying()) wrong += "; the clock does not end it";

				// Pause, jump, hold, backwards.
				handle = shown->anim->Play("hold");
				shown->Run(0.1f);
				handle.Pause();
				shown->Run(0.5f);
				near("paused", handle.Time(), 0.1f, 0.005f);
				handle.Resume();
				handle.JumpTo("release");
				shown->Take();
				shown->Run(Step);
				if (Count(shown->Take(), "let_go") != 1 || handle.Section() != "release") wrong += "; the jump";
				handle = shown->anim->PlayClip("run", { .hold = true });
				shown->Run(run + 1.0f);
				near("it holds its last frame", handle.Time(), run, 0.001f);
				if (handle.IsPlaying() == false) wrong += "; it does not hold";
				shown->Take();
				handle = shown->anim->PlayClip("run", { .speed = -1.0f });
				shown->Run(run + 0.1f);
				const std::string back = shown->Take();
				if (back.find("foot_r") > back.find("foot_l") || handle.IsPlaying()) wrong += "; backwards: " + back;

				// Its character is gone.
				handle = shown->anim->Play("hold");
				shown.reset();
				handle.Stop();
				if (handle.IsPlaying()) wrong += "; it plays without a character";

				check(wrong.empty(), "montage_control", Text("the damage was asked for in advance: in %.3f s, it came after %.3f; a clock of the game, pause, jump, hold and backwards do as they say", expected, came) + wrong);
			}

			// What it shows is the right moment of the right clip, and nothing jumps where the clips meet.
			void MontagePose()
			{
				auto shown = InSlot(Hold());
				shown->anim->Play("hold", { .blendIn = 0.0f });
				float at = 0.0f, most = 0.0f, biggest = 0.0f, jump = 0.0f;
				std::string where;
				std::vector<BoneTransform> last;
				const auto now = shown->graph->skeleton;
				for (; at < 0.29f; at += Step)
				{
					shown->Run(Step, Step, true);
					most = std::max(most, Compare(ModelBones(shown->anim->GetPose()), ModelBones(now->Play(now->FindClip("walk"), at + Step, false))).degrees);
				}
				for (int i = 0; i < 90; ++i)
				{
					if (i == 20) shown->anim->PlayingIn("Action").GoOnWith("release");
					shown->Run(Step, Step, true);
					if (shown->anim->IsPlaying("hold") == false) break;
					const auto bones = ModelBones(shown->anim->GetPose());
					if (const float turned = last.empty() ? 0.0f : Compare(last, bones).degrees; turned > biggest)
						biggest = turned, where = Text("%s after %d frames", now->names[Compare(last, bones).turned].c_str(), i);
					last = bones;
				}
				const auto raw = [&](const char* clip, float time) { return ModelBones(now->Play(now->FindClip(clip), time, false)); };
				jump = std::max(Compare(raw("walk", 0.5f), raw("walk", 0.3f)).degrees, Compare(raw("walk", 0.5f), raw("run", 0.0f)).degrees);
				check(most < 0.1f && biggest < jump * 0.45f, "montage_pose", Text("it shows its clip as it is (%.3f degrees off); a cut of %.0f degrees is gone over by %.1f a frame at most (%s)", most, jump, biggest, where.c_str()));
			}

			void Mistakes()
			{
				struct { json montage; const char* message; } const cases[] = {
					{ { { "clips", json::array() } }, "it has no clips" },
					{ { { "clips", json::array({ { { "clip", "wallk" } } }) } }, "Did you mean \"walk\"" },
					{ { { "clips", json::array({ { { "clip", "walk" } } }) }, { "sections", json::array({ { { "name", "a" }, { "at", 0 }, { "next", "bb" } } }) } }, "no section \"bb\"" },
					{ { { "clips", json::array({ { { "clip", "walk" } } }) }, { "sections", json::array({ { { "name", "a" }, { "at", 0 } }, { { "name", "a" }, { "at", 0.2 } } }) } }, "two sections are called" },
					{ { { "clips", json::array({ { { "clip", "walk" } } }) }, { "sections", json::array({ { { "name", "a" }, { "at", 90 } } }) } }, "is after the end" } };
				std::string wrong;
				for (const auto& each : cases)
				{
					auto shown = InSlot({ { "bad", each.montage } });
					bool found = false;
					for (const AnimMistake& mistake : shown->graph->mistakes) found = found || mistake.message.find(each.message) != std::string::npos;
					if (found == false) wrong += Text("; \"%s\" is not told", each.message);
					shown->anim->Play("bad");
					shown->Run(0.5f, Step, true);
				}
				auto rule = Show(json::array({ Node("c", "PlayClip", { { "clip", "walk" }, { "loop", "Fired(\"foot_x\")" } }) }), "c");
				if (rule->graph->mistakes.size() != 1 || rule->graph->mistakes[0].message.find("Did you mean \"foot_") == std::string::npos) wrong += "; a rule that waits for a notify nobody sends is not told";
				check(wrong.empty(), "montage_mistakes", Text("%d mistakes in montages and one in a rule are explained, and it still runs%s", static_cast<int>(std::size(cases)), wrong.c_str()));
			}

			// Slots and montages are the model's: any graph on it has them, and one on another model that takes clips from it.
			void Shared()
			{
				const std::string other = "GameData/models/npc/mobster.glb";
				const json others = json::parse(FileSystemEngine::ReadFile(other + ".skmm"), nullptr, false);
				const json graph = { { "nodes", json::array({ Node("under", "RestPose"), Node("slot", "Slot", { { "pose", "under" }, { "name", "Action" } }) }) }, { "output", "slot" } };
				const auto read = [&](const json& of) { return AnimGraphAsset::Read(of, "GameData/animations/", "small"); };
				const auto length = [](const AnimGraphAsset& of) { const int number = of.FindMontage("sword_combo"); return number >= 0 ? of.montages[number]->length : -1.0f; };

				const auto same = read({ { "model", model }, { "graph", graph } }), takes = read({ { "model", other }, { "clipsFrom", json::array({ model }) }, { "graph", graph } }), none = read({ { "model", other }, { "graph", graph } });
				json own = others;
				own["slots"] = { "Face", "Action" };
				own["montages"] = json::array({ { { "name", "sword_combo" }, { "slot", "Action" }, { "clips", json::array({ { { "clip", "walk" } } }) } } });
				AnimSkeleton::UseMeta(other, own);
				const auto nearest = read({ { "model", other }, { "clipsFrom", json::array({ model }) }, { "graph", graph } });
				AnimSkeleton::UseMeta(other, others);

				const bool shared = same && takes && same->mistakes.empty() && takes->mistakes.empty() && length(*same) > 1.0f && std::abs(length(*takes) - length(*same)) < 0.001f && takes->definedSlots == same->definedSlots;
				const bool told = none && none->montages.empty() && none->mistakes.size() == 1 && none->mistakes[0].message.find("no slot \"Action\"") != std::string::npos;
				const bool first = nearest && nearest->mistakes.empty() && length(*nearest) > 0.0f && length(*nearest) < length(*same) && nearest->definedSlots == std::vector<std::string>{ "Face", "Action", "Arms", "Task" };
				check(shared && told && first, "montage_shared", Text("two graphs on two models have sword_combo of the one that keeps it: %d; without it a slot is a mistake: %d; the nearest model counts, and the slots of both are there: %d", shared, told, first));
			}

			// The old editor writes the whole file from what it knows.
			void OldEditor()
			{
				const std::string copy = "SaveData/anim_graph_test";
				std::ofstream(copy + ".skmm", std::ios::binary) << before.dump(4);
				SkeletalMesh mesh(nullptr);
				mesh.LoadFromFile(model);
				mesh.filePath = copy;
				mesh.SaveMetaToFile();
				const json after = json::parse(std::ifstream(copy + ".skmm", std::ios::binary), nullptr, false);
				std::error_code ignored;
				std::filesystem::remove(copy + ".skmm", ignored);
				const bool kept = after.is_object() && before.contains("slots") && after.value("slots", json()) == before["slots"] && after.value("montages", json()) == before["montages"] && after["hitboxes"].size() == before["hitboxes"].size();
				check(kept, "montage_old_editor", Text("saving in the old editor keeps slots and montages: %d", kept));
			}

			// A listener may do whatever a game does there.
			void Listeners()
			{
				auto shown = InSlot(Hold());
				int combo = 0, texts = 0;
				shown->anim->OnNotify("foot_l", [&](const AnimNotify& n)
				{
					texts += n.data == "x" && n.from == "walk";
					if (++combo < 4) shown->anim->PlayClip("walk");
					shown->anim->OnNotify("foot_r", [&](const AnimNotify&) { ++texts; });
				});
				shown->anim->OnMontageEnd([&](const MontageEnd& end) { if (end.reason == MontageEndReason::Finished && combo == 4) shown->anim->Use(shown->graph), combo = 5; });
				shown->anim->PlayClip("walk");
				shown->Run(2.0f + walk, Step, true);
				check(combo == 5 && texts > 4, "notify_listeners", Text("a listener plays the next clip of a combo, adds a listener and loads a graph: %d steps, %d texts", combo, texts));
			}
		};
	}

	void RunNotifyTest(const std::string& graphPath, const CheckFunction& check)
	{
		NotifyTest(graphPath, check).Run();
	}
}
