#include "SelfTest.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>

#include "../FileSystem/FileSystem.h"
#include "../MathHelper.hpp"
#include "../Physics.h"
#include "BodyBuilder.h"
#include "BodyMistakes.h"
#include "FootContacts.h"
#include "GraphTest.h"
#include "JointLimits.h"
#include "MetaDocument.h"
#include "RagdollTest.h"

using nlohmann::json;
namespace fs = std::filesystem;

namespace AnimStudio
{
	namespace
	{
		std::string g_log;
		int g_failed = 0;
		int g_passed = 0;

		void Line(const char* format, ...)
		{
			char buffer[2048];
			va_list args;
			va_start(args, format);
			std::vsnprintf(buffer, sizeof(buffer), format, args);
			va_end(args);

			std::printf("[anim] %s\n", buffer);
			std::fflush(stdout);
			g_log += buffer;
			g_log += '\n';
		}

		void Check(bool passed, const char* name, const std::string& measured)
		{
			passed ? ++g_passed : ++g_failed;
			Line("%s %s: %s", passed ? "PASS" : "FAIL", name, measured.c_str());
		}

		std::string Text(const char* format, ...)
		{
			char buffer[2048];
			va_list args;
			va_start(args, format);
			std::vsnprintf(buffer, sizeof(buffer), format, args);
			va_end(args);
			return buffer;
		}

		std::vector<std::string> FindMetaFiles(const std::string& folder)
		{
			std::vector<std::string> files;
			std::error_code error;

			for (auto it = fs::recursive_directory_iterator(folder, error); !error && it != fs::recursive_directory_iterator(); it.increment(error))
				if (it->is_regular_file(error) && it->path().extension() == ".skmm")
					files.push_back(it->path().generic_string());

			std::sort(files.begin(), files.end());
			return files;
		}

		std::vector<std::string> FindGameMetaFiles(const std::string& gamesFolder)
		{
			std::vector<std::string> files;
			std::error_code error;

			for (const auto& game : fs::directory_iterator(gamesFolder, error))
				for (const std::string& file : FindMetaFiles((game.path() / "GameData").generic_string()))
					files.push_back(file);

			std::sort(files.begin(), files.end());
			return files;
		}

		std::string ShortName(const std::string& path)
		{
			const size_t games = path.find("../");
			std::string name = games == std::string::npos ? path : path.substr(games + 3);
			if (name.size() > 5 && name.compare(name.size() - 5, 5, ".skmm") == 0) name.erase(name.size() - 5);
			return name;
		}

		std::string ModelPathOf(const std::string& metaFile)
		{
			return metaFile.substr(0, metaFile.size() - 5);
		}

		// Puts every typed value through the document and back.
		void Rewrite(MetaDocument& document)
		{
			for (const std::string& clip : document.ClipNames())
				document.SetClip(document.GetClip(clip));

			document.SetParts(document.GetParts());
		}

		bool EngineReads(const std::string& text)
		{
			try
			{
				json::parse(text).get<SkeletalMeshMetaData>();
				return true;
			}
			catch (const std::exception&)
			{
				return false;
			}
		}

		// ---------------------------------------------------------------------------------------------------------

		void CheckFiles(const SelfTestConfig& config)
		{
			const std::vector<std::string> files = FindGameMetaFiles(config.gamesFolder);

			std::error_code error;
			const fs::path temp = fs::temp_directory_path(error) / "anim_selftest";
			fs::remove_all(temp, error);

			int same = 0;
			int bytes = 0;
			int engine = 0;
			int withoutHitboxes = 0;

			for (size_t i = 0; i < files.size(); ++i)
			{
				const std::string original = FileSystemEngine::ReadFile(files[i]);
				const std::string copy = (temp / (std::to_string(i) + ".skmm")).generic_string();
				FileSystemEngine::WriteFile(copy, original);

				MetaDocument document;
				if (document.Load(copy) == false)
				{
					Line("    does not load: %s", files[i].c_str());
					continue;
				}

				Rewrite(document);
				document.Save(copy);

				const std::string saved = FileSystemEngine::ReadFile(copy);
				const bool equal = json::parse(saved, nullptr, false) == json::parse(original, nullptr, false);

				same += equal;
				bytes += saved == original;
				engine += EngineReads(saved);
				withoutHitboxes += document.Json().contains("hitboxes") == false;

				if (equal == false) Line("    changed in meaning: %s", files[i].c_str());
				else if (saved != original) Line("    same meaning, other bytes: %s", files[i].c_str());
			}

			fs::remove_all(temp, error);

			const int count = static_cast<int>(files.size());
			Check(count > 0 && same == count && engine == count, "files_round_trip",
				Text("%d files, %d same meaning, %d byte for byte, %d read by the engine, %d without a hitboxes key", count, same, bytes, engine, withoutHitboxes));
		}

		void CheckUnknownFields()
		{
			const std::string text = R"({
	"future": { "version": 2, "list": [1, 2, 3] },
	"hitboxes": [
		{ "boneName": "a", "mass": 4.5, "note": "keep a", "size": { "x": 0.2, "y": 0.3, "z": 0.4, "w": 1 } },
		{ "boneName": "b", "parentBone": "a", "note": "keep b" }
	],
	"animations": [
		{ "animationName": "walk", "tint": "red", "animationEvents": [ { "eventName": "step", "time": 0.25, "volume": 0.5 } ] }
	]
})";

			MetaDocument document;
			bool ok = document.Parse(text);
			const json original = document.Json();

			Rewrite(document);
			const bool untouched = document.Json() == original;

			DocumentClip clip = document.GetClip("walk");
			clip.ranges.push_back({ ClipRange{ "damage", 0.2f, 0.6f, "one", "two", "three" } });
			clip.curves.push_back({ FloatCurve{ "glow", { { 0.0f, 0.0f, CurveMode::Step }, { 1.0f, 1.0f, CurveMode::Linear }, { 2.0f, 3.0f, CurveMode::Smooth }, { 3.0f, 5.0f, CurveMode::Linear } } } });
			clip.contacts.push_back({ FootContact{ "foot_l", 0.9f, 0.2f } });
			document.SetClip(clip);

			std::vector<BodyPart> parts = document.GetParts();
			parts[0].data.size.x = 0.5f;
			parts[0].kind = JointKind::Stiff;
			document.SetParts(parts);

			MetaDocument again;
			ok = ok && again.Parse(document.ToText());

			const DocumentClip read = again.GetClip("walk");
			const std::vector<BodyPart> readParts = again.GetParts();
			const json& root = again.Json();

			const bool unknown = root.value("future", json()) == original["future"]
				&& root["animations"][0].value("tint", "") == "red"
				&& root["animations"][0]["animationEvents"][0].value("volume", 0.0) == 0.5
				&& root["hitboxes"][0].value("note", "") == "keep a"
				&& root["hitboxes"][0]["size"].value("w", 0) == 1
				&& root["hitboxes"][1].value("note", "") == "keep b";

			const bool typed = read.ranges.size() == 1 && read.curves.size() == 1 && read.contacts.size() == 1
				&& read.ranges[0].value.name == "damage" && read.ranges[0].value.end == 0.6f && read.ranges[0].value.userData3 == "three"
				&& read.curves[0].value.keys.size() == 4 && read.curves[0].value.keys[2].mode == CurveMode::Smooth
				&& read.contacts[0].value.start == 0.9f && read.contacts[0].value.end == 0.2f
				&& readParts.size() == 2 && readParts[0].data.size.x == 0.5f && readParts[0].kind == JointKind::Stiff;

			// A part taken away takes only its own unknown fields with it.
			parts = readParts;
			parts.erase(parts.begin());
			again.SetParts(parts);
			const bool removed = again.Json()["hitboxes"].size() == 1 && again.Json()["hitboxes"][0].value("note", "") == "keep b";

			Check(ok && untouched && unknown && typed && removed, "files_unknown_fields",
				Text("untouched rewrite equal %d, unknown fields kept %d, ranges/curves/contacts read back %d, after removing a part %d", untouched, unknown, typed, removed));

			bool engineOk = false;
			float values[5] = {};
			try
			{
				const SkeletalMeshMetaData meta = json::parse(document.ToText()).get<SkeletalMeshMetaData>();
				const AnimationData& data = meta.animations.at(0);
				engineOk = data.ranges.size() == 1 && data.curves.size() == 1 && data.contacts.size() == 1 && data.animationEvents.size() == 1;

				const FloatCurve& curve = data.curves.at(0);
				const float times[5] = { 0.5f, 1.5f, 2.25f, -1.0f, 9.0f };
				for (int i = 0; i < 5; ++i) values[i] = SampleCurve(curve, times[i]);

				engineOk = engineOk && values[0] == 0.0f && std::abs(values[1] - 2.0f) < 0.001f && std::abs(values[2] - 3.3125f) < 0.001f
					&& values[3] == 0.0f && values[4] == 5.0f && IsInContact(data.contacts[0], 0.95f) && IsInContact(data.contacts[0], 0.1f)
					&& IsInContact(data.contacts[0], 0.5f) == false;

				// The engine writes the new lists only where they hold something.
				const json written = json(AnimationData{ "plain" });
				engineOk = engineOk && written.size() == 2;
			}
			catch (const std::exception& error)
			{
				Line("    %s", error.what());
			}

			Check(engineOk, "files_engine_load", Text("step %.3f, linear %.3f, smooth %.4f, before %.3f, after %.3f; wrapped contact read",
				values[0], values[1], values[2], values[3], values[4]));
		}

		// ---------------------------------------------------------------------------------------------------------

		void CheckContacts(const SelfTestConfig& config, AnimModel& model)
		{
			const auto describe = [&model](const std::string& clip, const ClipFeet& feet)
			{
				std::string text = Text("%.2f s, own speed %.3f m/s, down", model.ClipDuration(clip), feet.ownSpeed);
				for (const auto& [foot, share] : feet.downShare)
					text += Text(" %s %.1f%%", foot.c_str(), share * 100.0f);
				text += ", contacts";
				for (const FootContact& contact : feet.contacts)
					text += Text(" %s %.2f-%.2f", contact.foot.c_str(), contact.start, contact.end);
				return text;
			};

			const ClipFeet idle = FindFootContacts(model, "idle");
			bool both = idle.downShare.size() == 2;
			for (const auto& [foot, share] : idle.downShare)
				both = both && share >= 0.99999f;

			Check(both, "contacts_idle", describe("idle", idle));

			const ClipFeet walk = FindFootContacts(model, "walk");
			Check(std::abs(walk.ownSpeed - config.walkSpeed) <= 0.15f, "speed_walk", describe("walk", walk));

			const ClipFeet run = FindFootContacts(model, "run");
			Check(std::abs(run.ownSpeed - config.runSpeed) <= 0.3f, "speed_run", describe("run", run));
		}

		// ---------------------------------------------------------------------------------------------------------

		bool SameBox(const PartBox& a, const PartBox& b, float tolerance)
		{
			// The same points, whatever way the sides are listed.
			for (int corner = 0; corner < 8; ++corner)
			{
				const glm::vec3 sign(corner & 1 ? 0.5f : -0.5f, corner & 2 ? 0.5f : -0.5f, corner & 4 ? 0.5f : -0.5f);
				const glm::vec3 point = a.centre + a.rotation * (a.size * sign);

				float nearest = 1000.0f;
				for (int other = 0; other < 8; ++other)
				{
					const glm::vec3 otherSign(other & 1 ? 0.5f : -0.5f, other & 2 ? 0.5f : -0.5f, other & 4 ? 0.5f : -0.5f);
					nearest = std::min(nearest, glm::distance(point, b.centre + b.rotation * (b.size * otherSign)));
				}

				if (nearest > tolerance) return false;
			}

			return true;
		}

		// The number of left parts whose mirror image is not their right part.
		int CountSidesUnlike(const AnimModel& model, const std::vector<BodyPart>& parts, int& pairs)
		{
			int unlike = 0;
			pairs = 0;

			for (const BodyPart& left : parts)
			{
				const int other = FindPart(parts, OtherSideName(left.data.boneName));
				if (IsLeftName(left.data.boneName) == false || other < 0) continue;

				const BodyPart& right = parts[other];
				++pairs;

				PartBox leftBox, rightBox;
				GetPartBox(model, left, leftBox);
				GetPartBox(model, right, rightBox);

				glm::vec3 leftTwist, rightTwist, leftPlane, rightPlane;
				GetJointAxes(model.bones[model.FindBone(left.data.boneName)], left, leftTwist, leftPlane);
				GetJointAxes(model.bones[model.FindBone(right.data.boneName)], right, rightTwist, rightPlane);

				const bool alike = SameBox(MirrorBox(model, leftBox), rightBox, 0.005f)
					&& glm::distance(left.data.twistParameters, right.data.twistParameters) < 0.01f
					&& left.data.mass == right.data.mass
					&& glm::distance(rightTwist, -model.MirrorDirection(leftTwist)) < 0.01f;

				if (alike == false)
				{
					++unlike;
					Line("    sides unlike: %s", left.data.boneName.c_str());
				}
			}

			return unlike;
		}

		void CheckBody(const SelfTestConfig& config, AnimModel& model, const std::vector<BodyPart>& handMade)
		{
			const std::vector<BodyPart> built = BuildBody(model);

			std::map<std::string, std::string> wanted;
			std::map<std::string, std::string> got;
			for (const BodyPart& part : handMade) wanted[part.data.boneName] = part.data.parentBone;
			for (const BodyPart& part : built) got[part.data.boneName] = part.data.parentBone;

			for (const auto& [bone, parent] : wanted)
				if (got.count(bone) == 0) Line("    missing part: %s", bone.c_str());
				else if (got[bone] != parent) Line("    %s hangs on %s, by hand on %s", bone.c_str(), got[bone].c_str(), parent.c_str());
			for (const auto& [bone, parent] : got)
				if (wanted.count(bone) == 0) Line("    extra part: %s", bone.c_str());

			Check(wanted == got, "body_parts", Text("%d parts built, %d by hand, same names and parents %d",
				static_cast<int>(built.size()), static_cast<int>(handMade.size()), wanted == got));

			float farthest = 0.0f;
			int outside = 0;
			int compared = 0;
			for (const BodyPart& hand : handMade)
			{
				const int index = FindPart(built, hand.data.boneName);
				if (index < 0) continue;

				PartBox a, b;
				GetPartBox(model, hand, a);
				GetPartBox(model, built[index], b);

				const float distance = glm::distance(a.centre, b.centre);
				const glm::vec3 offset = b.centre - a.centre;
				farthest = std::max(farthest, distance);
				outside += distance > 0.08f;
				++compared;

				Line("    %-11s centre %4.1f cm off (model x %+.1f y %+.1f z %+.1f), size %.2f %.2f %.2f, by hand %.2f %.2f %.2f%s",
					hand.data.boneName.c_str(), distance * 100.0f, offset.x * 100.0f, offset.y * 100.0f, offset.z * 100.0f,
					built[index].data.size.x, built[index].data.size.y, built[index].data.size.z,
					hand.data.size.x, hand.data.size.y, hand.data.size.z, distance > 0.08f ? "  <-- over 8 cm" : "");
			}

			Check(outside == 0 && compared == static_cast<int>(handMade.size()), "body_centres",
				Text("%d compared, farthest %.1f cm, %d over 8 cm", compared, farthest * 100.0f, outside));

			float total = 0.0f;
			int heavier = 0;
			std::string masses;
			for (const BodyPart& part : built)
			{
				total += part.data.mass;
				masses += Text(" %s %.1f", part.data.boneName.c_str(), part.data.mass);

				const int parent = FindPart(built, part.data.parentBone);
				const BoneRole role = model.bones[model.FindBone(part.data.boneName)].role;
				const bool limb = role == BoneRole::UpperArm || role == BoneRole::LowerArm || role == BoneRole::Thigh || role == BoneRole::Calf;
				if (limb && parent >= 0 && part.data.mass > built[parent].data.mass) ++heavier;
			}

			Line("    masses:%s", masses.c_str());
			Check(std::abs(total - 75.0f) < 0.05f && heavier == 0, "body_mass",
				Text("total %.2f kg, %d limb parts heavier than their parent", total, heavier));

			int pairs = 0;
			const int unlike = CountSidesUnlike(model, built, pairs);
			Check(pairs > 0 && unlike == 0, "body_sides", Text("%d left/right pairs, %d unlike after mirroring", pairs, unlike));

			std::string found;
			MistakeOptions options;
			options.checkClips = false;
			const std::vector<Mistake> mistakes = FindMistakes(built, &model, options);
			for (const Mistake& mistake : mistakes)
				Line("    built body: %s: %s: %s", mistake.part.c_str(), MistakeKindName(mistake.kind), mistake.message.c_str());

			Check(mistakes.empty(), "body_clean", Text("%d mistakes in the built body (clip limits aside)", static_cast<int>(mistakes.size())));
		}

		void CheckBodyEdits(const SelfTestConfig& config, AnimModel& model)
		{
			std::vector<BodyPart> parts = BuildBody(model);

			const int left = FindPart(parts, "upperarm_l");
			const int right = FindPart(parts, "upperarm_r");
			if (left < 0 || right < 0)
			{
				Check(false, "body_edit", "no upper arms built");
				return;
			}

			const HitboxData built = parts[left].data;

			parts[left].data.size = glm::vec3(0.5f, 0.2f, 0.25f);
			parts[left].data.position += glm::vec3(0.03f, 0.02f, 0.01f);
			parts[left].data.rotation = glm::vec3(10.0f, 20.0f, 30.0f);
			parts[left].data.twistParameters = glm::vec3(-10.0f, 50.0f, 40.0f);
			parts[left].data.constraintRotation = glm::vec3(15.0f, -40.0f, 70.0f);

			const bool mirrored = MirrorPart(model, parts, "upperarm_l");
			int pairs = 0;
			const int unlike = CountSidesUnlike(model, parts, pairs);

			const bool fitted = FitPart(model, parts, left);
			const float refit = glm::distance(parts[left].data.size, built.size);

			AnimModel other;
			std::vector<std::string> dropped;
			std::vector<BodyPart> copy;
			if (other.Load(config.otherModel))
				copy = CopyBody(parts, other, &dropped);

			// A model without the forearm: its part goes and nothing is left hanging on it.
			AnimModel cut;
			cut.Load(config.humanModel);
			const int forearm = cut.FindBone("lowerarm_l");
			if (forearm >= 0) cut.bones[forearm].name = "gone";
			std::vector<std::string> droppedCut;
			const std::vector<BodyPart> less = CopyBody(parts, cut, &droppedCut);

			Check(mirrored && unlike == 0 && fitted && refit < 0.03f && copy.size() == parts.size() && less.size() == parts.size() - 1 && droppedCut.size() == 1,
				"body_edit", Text("mirror after a change: %d unlike; fit again %.1f cm from the built size; copy to another model %d of %d parts; without a forearm %d parts, %d dropped",
					unlike, refit * 100.0f, static_cast<int>(copy.size()), static_cast<int>(parts.size()), static_cast<int>(less.size()), static_cast<int>(droppedCut.size())));
		}

		// The split of a joint turn here must be what the physics constraint itself reads.
		void CheckJointMath()
		{
			const glm::vec3 frames[] = { glm::vec3(0.0f), glm::vec3(-20.0f, 90.0f, 90.0f), glm::vec3(35.0f, -60.0f, 140.0f) };
			const glm::quat turns[] = {
				glm::angleAxis(glm::radians(40.0f), glm::normalize(glm::vec3(1.0f, 0.2f, 0.1f))),
				glm::angleAxis(glm::radians(-65.0f), glm::normalize(glm::vec3(0.1f, 1.0f, -0.4f))),
				glm::angleAxis(glm::radians(100.0f), glm::normalize(glm::vec3(-0.5f, 0.3f, 1.0f))) };
			const glm::quat parentRest = glm::angleAxis(0.7f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)));
			const glm::quat childRest = glm::angleAxis(-1.1f, glm::normalize(glm::vec3(0.0f, 1.0f, 1.0f)));

			float worst = 0.0f;
			int cases = 0;

			for (const glm::vec3& constraintRotation : frames)
			{
				Body* parent = Physics::CreateHitBoxBody(nullptr, nullptr, "p", vec3(0.0f), quat(1.0f, 0.0f, 0.0f, 0.0f), vec3(0.2f), 5.0f);
				Body* child = Physics::CreateHitBoxBody(nullptr, nullptr, "c", vec3(0.0f), quat(1.0f, 0.0f, 0.0f, 0.0f), vec3(0.2f), 5.0f);
				Physics::SetBodyPositionAndRotationNoActivation(parent, vec3(0.0f, 600.0f, 0.0f), parentRest);
				Physics::SetBodyPositionAndRotationNoActivation(child, vec3(0.0f, 600.5f, 0.0f), childRest);

				TwoBodyConstraint* constraint = Physics::CreateRagdollConstraint(parent, child, -180.0f, 180.0f, 180.0f,
					ToPhysics(MathHelper::GetRotationQuaternion(constraintRotation)));

				for (const glm::quat& turn : turns)
				{
					// The child turned by `turn` in its own frame, from rest.
					Physics::SetBodyPositionAndRotationNoActivation(child, vec3(0.0f, 600.5f, 0.0f), glm::normalize(childRest * turn));

					const glm::quat read = FromPhysics(static_cast<JPH::SwingTwistConstraint*>(constraint)->GetRotationInConstraintSpace());
					const glm::quat frame = ConstraintFrame(constraintRotation);

					const SwingTwist expected = SplitSwingTwist(read);
					const SwingTwist mine = SplitSwingTwist(glm::normalize(glm::inverse(frame) * turn * frame));

					worst = std::max(worst, std::max(std::abs(expected.twist - mine.twist), std::abs(expected.swing - mine.swing)));
					++cases;
				}

				Physics::DestroyConstraint(constraint);
				Physics::DestroyBody(child);
				Physics::DestroyBody(parent);
			}

			Check(worst < 0.1f, "joint_angles", Text("%d turns, at most %.4f degrees from what the constraint reads", cases, worst));
		}

		void CheckClipLimits(AnimModel& model)
		{
			std::vector<BodyPart> parts = BuildBody(model);

			const auto countBeyond = [&model](const std::vector<BodyPart>& body)
			{
				int count = 0;
				for (const Mistake& mistake : FindMistakes(body, &model))
					count += mistake.kind == MistakeKind::ClipBeyondLimit;
				return count;
			};

			for (const Mistake& mistake : FindMistakes(parts, &model))
				if (mistake.kind == MistakeKind::ClipBeyondLimit)
					Line("    built limits: %s: %s", mistake.part.c_str(), mistake.message.c_str());

			const int before = countBeyond(parts);
			const std::vector<JointRange> ranges = MeasureJointRanges(model, parts, model.ClipNames());

			for (const JointRange& range : ranges)
				Line("    %-11s clips use twist %6.1f..%6.1f ('%s'), swing %5.1f ('%s')", range.bone.c_str(), range.twistMin, range.twistMax,
					range.twistClip.c_str(), range.swing, range.swingClip.c_str());

			ApplyLimitsFromClips(parts, ranges);

			// Knees and elbows stay hinges, with their swing widened to what the clips use and never under the default.
			int hinges = 0;
			float widest = 0.0f;
			bool kept = true;
			for (const BodyPart& part : parts)
			{
				const BoneRole role = model.bones[model.FindBone(part.data.boneName)].role;
				if (role != BoneRole::Calf && role != BoneRole::LowerArm) continue;

				++hinges;
				widest = std::max(widest, part.data.twistParameters.z);
				kept = kept && JointKindOf(part) == JointKind::Hinge && part.data.twistParameters.z >= HingeSwing;
			}

			const int after = countBeyond(parts);
			Check(after == 0 && hinges > 0 && kept, "limits_from_clips", Text("%d clips, %d joints beyond before, %d after; %d hinges stay hinges %d, widest hinge swing %.0f",
				static_cast<int>(model.ClipNames().size()), before, after, hinges, kept, widest));
		}

		// ---------------------------------------------------------------------------------------------------------

		// Both ways to have no parent, which no model of the games has.
		void CheckNoParent()
		{
			std::vector<BodyPart> parts(3);
			parts[0].data.boneName = "root";
			parts[1].data.boneName = "lost";
			parts[1].data.parentBone = "missing";
			parts[2].data.boneName = "second";

			MistakeOptions options;
			options.checkClips = false;

			std::string found;
			int count = 0;
			for (const Mistake& mistake : FindMistakes(parts, nullptr, options))
			{
				if (mistake.kind != MistakeKind::NoParent) continue;
				++count;
				found += " " + mistake.part + " (" + mistake.message + ")";
			}

			Check(count == 2 && found.find("lost (") != std::string::npos && found.find("second (") != std::string::npos, "mistakes_no_parent",
				Text("%d of 2 found:%s", count, found.c_str()));
		}

		// A body built again keeps what the model cannot say.
		void CheckRebuild(AnimModel& model)
		{
			std::vector<BodyPart> old = BuildBody(model);
			if (old.size() < 2)
			{
				Check(false, "body_rebuild", "no body built");
				return;
			}

			old[1].data.damageMultiplier = 2.5f;
			old[1].original = nlohmann::json{ { "boneName", old[1].data.boneName }, { "editorNote", "kept" } };

			const std::vector<BodyPart> again = BuildBody(model, {}, old);
			MetaDocument document;
			document.SetParts(again);

			const int index = FindPart(again, old[1].data.boneName);
			const bool kept = index >= 0 && again[index].data.damageMultiplier == 2.5f;
			const bool unknown = document.ToText().find("\"editorNote\": \"kept\"") != std::string::npos;

			int others = 0;
			for (const BodyPart& part : BuildBody(model))
				others += part.data.damageMultiplier != 1.0f;

			Check(kept && unknown && others == 0, "body_rebuild", Text("multiplier kept %d, unknown field kept %d, parts of a new body without 1: %d", kept, unknown, others));
		}

		std::string Describe(const RagdollResult& result)
		{
			return Text("%s, apart %4.1f cm (%s at %.2f s, %.1f cm at the end), end %.2f m/s %.2f rad/s, %s", result.finite ? "finite" : "NOT FINITE",
				result.separation * 100.0f, result.worstJoint.c_str(), result.worstTime, result.finalSeparation * 100.0f, result.finalSpeed, result.finalSpin, result.restTime < 0.0f ? "never rests" : Text("rests after %.1f s", result.restTime).c_str());
		}

		bool Good(const RagdollResult& result)
		{
			return result.ran && result.finite && result.separation <= 0.10f && result.finalSeparation <= 0.05f && result.restTime >= 0.0f;
		}

		void CheckRagdolls(const SelfTestConfig& config)
		{
			for (const std::string& file : FindMetaFiles(config.gameData))
			{
				MetaDocument document;
				if (document.Load(file) == false) continue;

				const std::vector<BodyPart> handMade = document.GetParts();
				if (handMade.empty()) continue;

				const std::string name = "ragdoll " + fs::path(ModelPathOf(file)).filename().string();

				AnimModel model;
				if (model.Load(ModelPathOf(file)) == false)
				{
					Check(false, name.c_str(), "model does not load");
					continue;
				}

				const std::vector<BodyPart> built = BuildBody(model);

				MistakeOptions quick;
				quick.checkClips = false;
				for (const Mistake& mistake : FindMistakes(built, &model, quick))
					Line("    built body of %s: %s: %s: %s", name.c_str(), mistake.part.c_str(), MistakeKindName(mistake.kind), mistake.message.c_str());

				RagdollOptions own;
				RagdollOptions ten;
				ten.fixedMass = 10.0f;   // what the engine gives every hitbox today

				const RagdollResult builtOwn = RunRagdollTest(model, built, own);
				const RagdollResult builtTen = RunRagdollTest(model, built, ten);

				Line("    built   %2d parts, its masses: %s", static_cast<int>(built.size()), Describe(builtOwn).c_str());
				Line("    built   %2d parts, 10 kg each: %s", static_cast<int>(built.size()), Describe(builtTen).c_str());
				Line("    by hand %2d parts, its masses: %s", static_cast<int>(handMade.size()), Describe(RunRagdollTest(model, handMade, own)).c_str());
				Line("    by hand %2d parts, 10 kg each: %s", static_cast<int>(handMade.size()), Describe(RunRagdollTest(model, handMade, ten)).c_str());

				Check(Good(builtOwn) && Good(builtTen), name.c_str(), Text("built body: apart %.1f / %.1f cm, rest after %.1f / %.1f s (own masses / 10 kg)",
					builtOwn.separation * 100.0f, builtTen.separation * 100.0f, builtOwn.restTime, builtTen.restTime));
			}
		}

		void CheckMistakes(const SelfTestConfig& config)
		{
			int models = 0;
			int heavy = 0;
			int sides = 0;
			int sidesNamedLR = 0;
			std::map<std::string, int> kinds;

			for (const std::string& file : FindGameMetaFiles(config.gamesFolder))
			{
				MetaDocument document;
				if (document.Load(file) == false) continue;

				const std::vector<BodyPart> parts = document.GetParts();
				if (parts.empty()) continue;

				++models;

				AnimModel model;
				const bool loaded = model.Load(ModelPathOf(file));
				const std::vector<Mistake> mistakes = FindMistakes(parts, loaded ? &model : nullptr);

				std::set<std::string> heavyParts;
				std::set<std::string> sideParts;
				std::map<std::string, int> here;
				for (const Mistake& mistake : mistakes)
				{
					++here[MistakeKindName(mistake.kind)];
					if (mistake.kind == MistakeKind::HeavierThanParent) heavyParts.insert(mistake.part);
					if (mistake.kind == MistakeKind::SidesDiffer) sideParts.insert(mistake.part + " (" + mistake.message + ")");
				}

				heavy += heavyParts.empty() == false;
				sides += sideParts.empty() == false;

				bool named = false;
				for (const std::string& part : sideParts)
					named = named || part.find("_fl ") != std::string::npos || part.find("_bl ") != std::string::npos;
				sidesNamedLR += sideParts.empty() == false && named == false;

				std::string summary = ShortName(file) + (loaded ? ":" : " (model not loaded):");
				for (const auto& [kind, count] : here)
				{
					summary += Text(" %s %d,", kind.c_str(), count);
					kinds[kind] += count;
				}
				Line("    %s", summary.c_str());
				for (const std::string& part : sideParts)
					Line("        %s", part.c_str());
			}

			std::string totals;
			for (const auto& [kind, count] : kinds)
				totals += Text(" %s %d,", kind.c_str(), count);
			Line("    all mistakes:%s", totals.c_str());

			Check(heavy == 21, "mistakes_heavy", Text("%d of %d models with hitboxes have a part over 1.5 times its parent (expected 21)", heavy, models));
			Check(sides == 10, "mistakes_sides", Text("%d models differ left to right (expected 10); %d of them without the four-legged pairs",
				sides, sidesNamedLR));
		}
	}

	bool RunSelfTest(const SelfTestConfig& config)
	{
		g_log.clear();
		g_passed = 0;
		g_failed = 0;

		if (config.graph.empty() == false) RunGraphTest(config.graph, Check);

		if (config.graphOnly == false)
		{
			CheckFiles(config);
			CheckUnknownFields();

			AnimModel model;
			MetaDocument handMade;

			if (model.Load(config.humanModel) && handMade.Load(config.humanModel + ".skmm"))
			{
				CheckContacts(config, model);
				CheckBody(config, model, handMade.GetParts());
				CheckBodyEdits(config, model);
				CheckJointMath();
				CheckClipLimits(model);
				CheckRebuild(model);
			}
			else
			{
				Check(false, "human_model", "does not load: " + config.humanModel);
			}

			CheckRagdolls(config);
			CheckMistakes(config);
			CheckNoParent();
		}

		Line("anim_selftest: %d passed, %d failed", g_passed, g_failed);
		FileSystemEngine::WriteFile("SaveData/anim_selftest.log", g_log);

		return g_failed == 0;
	}
}
