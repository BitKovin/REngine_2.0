// Tier "reaction" (Engine/BodyReaction/BODY_REACTION_DESIGN.md): the hitbox rig of the human NPCs, their ragdolls and, later, how
// their bodies react to hits.

#include "../AiTest.h"

#ifndef DISTRIBUTION

#include "../AiTestFilm.h"
#include "../../ReactionDebugKeys.h"
#include "../../../Entities/Npc/NpcBase.h"
#include "../../../Entities/Npc/Combat/CombatRanged.h"
#include "../../../Entities/Player/Player.hpp"
#include "../../../Entities/Player/Weapons/Projectiles/Bullet.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <RandomHelper.h>
#include <BodyReaction/ReactiveBody.h>
#include <Animation.h>
#include <Level.hpp>
#include <Input.h>
#include <SDL2/SDL.h>
#include <StaticMesh.h>
#include <Character/CharacterController.h>
#include <EngineMain.h>

namespace AiTest
{
	namespace
	{
		// ── The stage ─────────────────────────────────────────────────────────────────────────────────────────────────

		namespace Kit
		{
			const glm::vec3 FarAway(300.0f, 100.0f, 300.0f);
			const glm::vec3 CentreOffset(0.0f, 1.4f, 0.0f);   // from the floor to the point the world helpers hand out

			glm::vec3 FloorOf(const glm::vec3& centre) { return centre - CentreOffset; }
			float Flat(const glm::vec3& a, const glm::vec3& b) { return glm::length(MathHelper::XZ(a - b)); }
			float Yaw(const glm::vec3& from, const glm::vec3& to) { return World::YawDegrees(MathHelper::XZ(to - from)); }

			// An empty level with the puppet unarmed and far away. Returns the floor where it started.
			glm::vec3 Room(Ctx& ctx)
			{
				const glm::vec3 start = ctx.puppet.Position();
				ctx.world.RemoveNpcs();

				glm::vec3 floor;
				if (ctx.world.SnapToFloor(start, floor) == false)
					ctx.Abort("the start position has no navigation grid cell");

				ctx.puppet.SetLoadout(Loadout::Unarmed);
				ctx.puppet.Park(floor + FarAway);
				ctx.puppet.GetPlayer()->Teleport(floor + FarAway);
				ctx.Step();   // the frame after a scene must not draw the removed NPCs
				return floor;
			}

			// `task` is the task point the NPC starts on.
			NpcBase& SpawnGuard(Ctx& ctx, const char* name, const glm::vec3& floor, float yaw, const std::string& task = "", const char* className = "npc_guard")
			{
				std::map<std::string, std::string> keys;
				if (task.empty() == false)
					keys["target"] = task;

				NpcBase* npc = ctx.world.SpawnNpc(className, name, floor + CentreOffset, yaw, keys);
				if (npc == nullptr)
					ctx.Abort("could not spawn the npc %s", name);
				return *npc;
			}

			// Walk there, wait, then go to `next`.
			void SpawnTaskPoint(Ctx& ctx, const char* name, const glm::vec3& floor, const std::string& next, float waitTime = 0.0f)
			{
				if (ctx.world.SpawnEntity("nav_point", name, floor + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, { { "waitTime", std::to_string(waitTime) }, { "target", next } }) == nullptr)
					ctx.Abort("could not spawn the task point %s", name);
			}

			// The puppet looks from `from` toward `to`.
			void Aim(Ctx& ctx, const glm::vec3& from, const glm::vec3& to)
			{
				ctx.puppet.GetPlayer()->cameraRotation.y = Yaw(from, to);
			}
		}

		// What the scenes look at inside an NPC.
		struct NpcAccess : NpcBase
		{
			using NpcBase::combat;
			using NpcBase::dead;
			using NpcBase::returningFromRagdoll;
			using NpcBase::speed;
			using NpcBase::stunnedRagdollDelay;
		};

		bool GetsUp(const NpcBase& npc) { return npc.*(&NpcAccess::returningFromRagdoll); }

		// A ragdoll that does not get up while the scene lasts.
		void KnockOut(NpcBase& npc)
		{
			npc.StartStunnedRagdoll();
			(npc.*(&NpcAccess::stunnedRagdollDelay)).AddDelay(600.0f);
		}

		// Stays ducked, as behind a low cover between two bursts.
		class DuckedCombat : public CombatRanged
		{
		public:
			using CombatRanged::CombatRanged;
			bool IsDucking() override { return true; }
		};

		void MakeDuck(NpcBase& npc) { npc.*(&NpcAccess::combat) = std::make_shared<DuckedCombat>(&npc); }

		// While this exists a hit does not make him look for the shooter: he goes on with what he did.
		struct GoesOn
		{
			NpcBase& npc;
			std::shared_ptr<InvestigationBase> investigation = npc.currentInvestigation;

			explicit GoesOn(NpcBase& npc) : npc(npc) {}
			~GoesOn() { npc.currentInvestigation = investigation; }
		};

		// Lets a guard run to a place: there was an explosion.
		void MakeRunTo(NpcBase& npc, const glm::vec3& place) { npc.TryStartInvestigation(InvestigationReason::Explosion, place, ""); }

		// The hitboxes of the human NPC models (the .skmm files next to them).
		const std::vector<std::string> HitboxNames = {
			"pelvis", "spine_01", "spine_02", "neck_01", "head",
			"upperarm_l", "upperarm_r", "lowerarm_l", "lowerarm_r", "hand_l", "hand_r",
			"thigh_l", "thigh_r", "calf_l", "calf_r", "foot_l", "foot_r"
		};

		std::vector<Body*> spawnedBoxes;
		std::unique_ptr<Entity> boxOwner;   // traces only report bodies that belong to an entity, as level geometry does
		std::unique_ptr<Entity> bulletStandIn;

		// A static box a scenario puts in the way (a wall, a railing).
		Body* SpawnStaticBox(const glm::vec3& centre, const glm::vec3& size)
		{
			if (boxOwner == nullptr)
				boxOwner = std::make_unique<Entity>();

			Body* box = Physics::CreateBoxBody(boxOwner.get(), centre, size, 0.0f, true, BodyType::WorldOpaque, BodyType::GroupCollisionTest);
			spawnedBoxes.push_back(box);
			return box;
		}

		// Destroys the boxes of a scenario when it ends, also when it is stopped early.
		struct BoxScope
		{
			~BoxScope()
			{
				for (Body* box : spawnedBoxes)
					Physics::DestroyBody(box);
				spawnedBoxes.clear();
				boxOwner.reset();
				bulletStandIn.reset();
			}
		};

		// How far apart the two halves of the most open joint are, in metres, over the enabled joints where one of `bones` is the
		// child. `joints` gets how many were measured.
		float MaxJointGap(SkeletalMesh& mesh, const std::vector<std::string>& bones, int* joints = nullptr)
		{
			float largest = 0.0f;
			int measured = 0;

			for (const std::string& bone : bones)
			{
				auto* constraint = mesh.GetConstraintByHitboxName(bone);
				if (constraint == nullptr || constraint->GetEnabled() == false) continue;
				if (constraint->GetSubType() != JPH::EConstraintSubType::SwingTwist) continue;

				const auto* joint = static_cast<const JPH::SwingTwistConstraint*>(constraint);
				const JPH::RVec3 onParent = joint->GetBody1()->GetCenterOfMassTransform() * joint->GetLocalSpacePosition1();
				const JPH::RVec3 onChild = joint->GetBody2()->GetCenterOfMassTransform() * joint->GetLocalSpacePosition2();

				largest = std::max(largest, static_cast<float>((onParent - onChild).Length()));
				++measured;
			}

			if (joints != nullptr)
				*joints = measured;
			return largest;
		}

		bool Finite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// Every hitbox body has a finite position and finite velocities.
		bool AllFinite(SkeletalMesh& mesh)
		{
			for (Body* body : mesh.hitboxBodies)
			{
				if (Finite(FromPhysics(body->GetPosition())) == false) return false;
				if (Finite(FromPhysics(body->GetLinearVelocity())) == false) return false;
				if (Finite(FromPhysics(body->GetAngularVelocity())) == false) return false;
			}
			return mesh.hitboxBodies.empty() == false;
		}

		// Every bone of the drawn pose is finite.
		bool PoseFinite(SkeletalMesh& mesh)
		{
			for (const auto& [bone, transform] : mesh.GetAnimationPoseRef().boneTransforms)
			{
				for (int column = 0; column < 4; ++column)
				{
					if (Finite(glm::vec3(transform[column])) == false) return false;
				}
			}
			return true;
		}

		void Smoke(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			ctx.Wait(2.0f);

			ctx.Check(AllFinite(*guard.mesh), "every hitbox body of the guard is finite");
		}

		// A guard on its post and the player, unarmed, looking at it from `watchYaw` (0: in front of it): a mesh the camera sees is
		// posed by the anim graph every frame, as in the game (one out of sight keeps the pose it had).
		NpcBase& SpawnWatchedGuard(Ctx& ctx, float watchYaw = 0.0f)
		{
			const glm::vec3 floor = Kit::Room(ctx);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 4.0f, watchYaw, 45.0f, spot) == false
				&& ctx.world.FindClearSpot(floor, 4.0f, watchYaw, 180.0f, spot) == false)
				ctx.Abort("no open ground 4 m from the guard to watch it from");

			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);
			ctx.Wait(2.0f);

			ctx.Check(guard.mesh->WasRended, "the camera sees the guard");
			return guard;
		}

		// All the bodies of the rig exist, and the added ones (head, hands, feet) lie where those parts of the body are.
		void RigBodies(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;

			for (const std::string& name : HitboxNames)
				ctx.Check(mesh.FindHitboxByName(name) != nullptr, "the guard has a hitbox %s", name.c_str());
			ctx.Check(mesh.hitboxBodies.size() == HitboxNames.size(), "it has %d bodies (%d)", static_cast<int>(HitboxNames.size()), static_cast<int>(mesh.hitboxBodies.size()));

			const auto bone = [&](const std::string& name) { return glm::vec3(mesh.GetBoneMatrixWorld(name)[3]); };
			const auto centre = [&](Body* body) { return glm::vec3(FromPhysics(body->GetCenterOfMassPosition())); };

			// The idle pose holds the hands lower than the rest pose does (1.12 m).
			ctx.Info("hand_l bone %.2f m above the feet", bone("hand_l").y - mesh.Position.y);

			for (const std::string side : { "l", "r" })
			{
				const std::string hand = "hand_" + side;
				if (Body* body = mesh.FindHitboxByName(hand))
				{
					const glm::vec3 com = centre(body);
					const float distance = glm::distance(com, bone(hand));
					const float past = glm::dot(com - bone(hand), bone(hand) - bone("lowerarm_" + side));

					ctx.Metric(hand + "_from_bone_cm", distance * 100.0f);
					ctx.Check(distance > 0.03f && distance < 0.15f, "%s is 3 to 15 cm from its bone (%.1f cm)", hand.c_str(), distance * 100.0f);
					ctx.Check(past > 0.0f, "%s is past the wrist", hand.c_str());
				}

				const std::string foot = "foot_" + side;
				if (Body* body = mesh.FindHitboxByName(foot))
				{
					const glm::vec3 com = centre(body);
					const glm::vec3 ankle = bone(foot);
					const auto floorHit = Physics::LineTrace(ankle + glm::vec3(0.0f, 0.2f, 0.0f), ankle - glm::vec3(0.0f, 1.0f, 0.0f), BodyType::World);
					const float height = floorHit.hasHit ? com.y - floorHit.position.y : -1.0f;

					ctx.Metric(foot + "_above_floor_cm", height * 100.0f);
					ctx.Check(com.y < ankle.y, "%s is lower than its bone", foot.c_str());
					ctx.Check(floorHit.hasHit && height < 0.12f, "%s is less than 12 cm above the floor (%.1f cm)", foot.c_str(), height * 100.0f);
					ctx.Check(glm::dot(com - ankle, MathHelper::GetForwardVector(mesh.Rotation)) > 0.0f, "%s is in front of the ankle", foot.c_str());
				}
			}

			if (Body* body = mesh.FindHitboxByName("head"))
			{
				const glm::vec3 com = centre(body);
				const float distance = glm::distance(com, bone("head"));

				ctx.Metric("head_from_bone_cm", distance * 100.0f);
				ctx.Check(com.y > bone("neck_01").y, "head is higher than the neck");
				ctx.Check(distance < 0.2f, "head is within 20 cm of its bone (%.1f cm)", distance * 100.0f);
			}
		}

		// A knocked out guard on a flat floor lies still with its joints together.
		void RagdollRest(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);

			KnockOut(guard);
			ctx.Wait(3.0f);

			int joints = 0;
			const float gap = MaxJointGap(*guard.mesh, HitboxNames, &joints);
			const int expected = static_cast<int>(guard.mesh->hitboxBodies.size()) - 1;

			ctx.Metric("max_gap", gap);
			ctx.Check(guard.mesh->InRagdoll, "the guard lies as a ragdoll");
			ctx.Check(joints == expected, "every body but the pelvis hangs on its joint (%d of %d)", joints, expected);
			ctx.Check(AllFinite(*guard.mesh), "every hitbox body is finite");
			ctx.Check(gap < 0.05f, "no joint is 5 cm or more apart (%.3f m)", gap);
			ctx.Check(PoseFinite(*guard.mesh), "every bone of the drawn pose is finite");
		}

		// Hits on the parts that got their own body go through the damage and gore path.
		void HitNewBones(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			const glm::vec3 direction = -glm::normalize(MathHelper::XZ(MathHelper::GetForwardVector(guard.mesh->Rotation)));

			for (const char* bone : { "head", "hand_l", "hand_r", "foot_l", "foot_r" })
			{
				Body* body = guard.mesh->FindHitboxByName(bone);
				ctx.Check(body != nullptr, "the guard has a hitbox %s", bone);

				const glm::vec3 point = body != nullptr ? glm::vec3(FromPhysics(body->GetCenterOfMassPosition())) : glm::vec3(guard.mesh->GetBoneMatrixWorld(bone)[3]);
				guard.OnPointDamage(5.0f, point, direction, bone, nullptr, nullptr);
				ctx.Wait(0.5f);

				ctx.Check(guard.Health > 0.0f, "the guard lives after a hit on %s", bone);
				ctx.Check(AllFinite(*guard.mesh), "its hitboxes are finite after a hit on %s", bone);
				ctx.Check(PoseFinite(*guard.mesh), "its pose is finite after a hit on %s", bone);

				ctx.Check(guard.IsOnTheGround() == false, "the hit on %s does not knock down the guard", bone);
			}

			ctx.Metric("health_after", guard.Health);
		}

		// What a ragdoll did over a stretch of frames.
		struct RagdollPeaks
		{
			float speed = 0.0f;          // m/s, the fastest body
			float angularSpeed = 0.0f;   // rad/s
			float gap = 0.0f;            // m, the most open joint
		};

		void Sample(SkeletalMesh& mesh, RagdollPeaks& peaks)
		{
			for (Body* body : mesh.hitboxBodies)
			{
				peaks.speed = std::max(peaks.speed, glm::length(FromPhysics(body->GetLinearVelocity())));
				peaks.angularSpeed = std::max(peaks.angularSpeed, glm::length(FromPhysics(body->GetAngularVelocity())));
			}
			peaks.gap = std::max(peaks.gap, MaxJointGap(mesh, HitboxNames));
		}

		// Steps the game for `seconds`, looking at the ragdoll after every frame.
		void Watch(Ctx& ctx, SkeletalMesh& mesh, float seconds, RagdollPeaks& peaks)
		{
			for (float passed = 0.0f; passed < seconds; passed += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				Sample(mesh, peaks);
			}
		}

		void PeakMetrics(Ctx& ctx, const RagdollPeaks& peaks)
		{
			ctx.Metric("peak_speed", peaks.speed);
			ctx.Metric("peak_angular_speed", peaks.angularSpeed);
			ctx.Metric("peak_gap", peaks.gap);
		}

		// A guard knocked down towards a thin wall, and its right arm thrown at it.
		void WallStretch(Ctx& ctx, bool corrected)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx, 180.0f);
			SkeletalMesh& mesh = *guard.mesh;
			mesh.RagdollCorrection.enabled = corrected;

			const glm::vec3 floor = mesh.Position;
			const glm::vec3 forward = glm::normalize(MathHelper::XZ(MathHelper::GetForwardVector(mesh.Rotation)));
			ctx.Check(forward.z > 0.99f, "the guard faces along +Z, so the wall can be an axis aligned box");

			const glm::vec3 face = floor + forward * 0.4f;
			const glm::vec3 normal = -forward;
			SpawnStaticBox(face + forward * 0.05f + glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(3.0f, 3.0f, 0.1f));

			KnockOut(guard);
			ctx.Wait(0.2f);
			ctx.Check(mesh.WasRended, "the camera still sees the guard");

			Body* lowerarm = mesh.FindHitboxByName("lowerarm_r");
			Body* hand = mesh.FindHitboxByName("hand_r");
			if (lowerarm == nullptr || hand == nullptr)
				ctx.Abort("the guard has no right arm hitboxes");

			RagdollPeaks peaks;
			Physics::AddImpulse(lowerarm, forward * 300.0f);
			Physics::AddImpulse(hand, forward * 150.0f);
			Sample(mesh, peaks);
			Watch(ctx, mesh, 2.0f, peaks);

			const float gap = MaxJointGap(mesh, HitboxNames);
			int beyond = 0;
			float deepest = 1000.0f;   // how far in front of the wall face the body that is furthest through it lies
			for (Body* body : mesh.hitboxBodies)
			{
				const float side = glm::dot(FromPhysics(body->GetCenterOfMassPosition()) - face, normal);
				deepest = std::min(deepest, side);
				if (side <= -0.05f)
					++beyond;
			}

			ctx.Metric("max_gap", gap);
			ctx.Metric("bodies_beyond_wall", beyond);
			ctx.Metric("nearest_side_of_wall_m", deepest);
			PeakMetrics(ctx, peaks);

			ctx.Check(mesh.InRagdoll, "the guard lies as a ragdoll");
			ctx.Check(AllFinite(mesh), "every hitbox body is finite");
			if (corrected)
			{
				// The correction leaves a gap up to its tolerance alone, so a wedged limb rests at exactly that; the
				// millimetre on top is for rounding.
				const float allowed = mesh.RagdollCorrection.jointGapTolerance + 0.001f;
				ctx.Check(gap <= allowed, "the joints end at most %.3f m apart (%.4f m)", allowed, gap);
				ctx.Check(beyond == 0, "no body is on the far side of the wall (%d are)", beyond);
			}
		}

		void RagdollWallStretch(Ctx& ctx)
		{
			WallStretch(ctx, true);
		}

		// The same without the correction: only the numbers, to show what it does.
		void RagdollWallStretchOff(Ctx& ctx)
		{
			WallStretch(ctx, false);
		}

		// Ten hard impulses on random parts of a knocked out guard: it comes to no harm.
		void RagdollImpulseStorm(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;

			KnockOut(guard);
			ctx.Wait(1.0f);

			RagdollPeaks peaks;
			for (int i = 0; i < 10; ++i)
			{
				Body* body = mesh.hitboxBodies[RandomHelper::RandomInt() % mesh.hitboxBodies.size()];
				const glm::vec3 direction = glm::normalize(RandomHelper::RandomPosition(1.0f) + glm::vec3(0.0f, 0.001f, 0.0f));

				Physics::AddImpulse(body, direction * 400.0f);
				Sample(mesh, peaks);
				Watch(ctx, mesh, 0.1f, peaks);
			}
			Watch(ctx, mesh, 2.0f, peaks);

			const float gap = MaxJointGap(mesh, HitboxNames);
			ctx.Metric("max_gap", gap);
			PeakMetrics(ctx, peaks);

			ctx.Check(AllFinite(mesh), "every hitbox body is finite");
			ctx.Check(gap < 0.05f, "no joint is 5 cm or more apart (%.3f m)", gap);
		}

		// Bullets in the light parts (a hand, the head) of a knocked out guard. The speeds are reported, never limited.
		void RagdollBulletHand(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;

			KnockOut(guard);
			ctx.Wait(1.0f);

			Body* hand = mesh.FindHitboxByName("hand_r");
			Body* head = mesh.FindHitboxByName("head");
			if (hand == nullptr || head == nullptr)
				ctx.Abort("the guard has no hand or head hitbox");

			const glm::vec3 direction = glm::normalize(MathHelper::XZ(MathHelper::GetForwardVector(mesh.Rotation)));
			RagdollPeaks peaks;
			float handSpeed = 0.0f;
			float headSpeed = 0.0f;

			const auto look = [&]()
			{
				handSpeed = std::max(handSpeed, glm::length(FromPhysics(hand->GetLinearVelocity())));
				headSpeed = std::max(headSpeed, glm::length(FromPhysics(head->GetLinearVelocity())));
				Sample(mesh, peaks);
			};
			int openFrames = 0;   // frames with a joint more than 25 cm apart: a limb caught on the floor is left to stretch
			const auto watch = [&](float seconds)
			{
				for (float passed = 0.0f; passed < seconds; passed += Time::DeltaTimeF)
				{
					ctx.Wait(0.001f);
					look();
					if (MaxJointGap(mesh, HitboxNames) > 0.25f)
						++openFrames;
				}
			};

			// 130 N*s: what Bullet.cpp gives a hit of 10 damage.
			for (int i = 0; i < 5; ++i)
			{
				for (Body* body : { hand, head })
					Physics::AddImpulseAtLocation(body, direction * 130.0f, FromPhysics(body->GetCenterOfMassPosition()));
				look();
				watch(0.1f);
			}
			watch(2.0f);

			const float gap = MaxJointGap(mesh, HitboxNames);
			ctx.Metric("max_gap", gap);
			ctx.Metric("peak_speed_hand_r", handSpeed);
			ctx.Metric("peak_speed_head", headSpeed);
			ctx.Metric("frames_gap_over_25cm", openFrames);
			PeakMetrics(ctx, peaks);

			ctx.Check(AllFinite(mesh), "every hitbox body is finite");
			ctx.Check(gap < 0.05f, "no joint is 5 cm or more apart (%.3f m)", gap);
		}

		void RestPose(const roj::BoneNode& node, AnimationPose& pose)
		{
			pose.boneTransforms[node.name] = node.transform;
			for (const roj::BoneNode& child : node.children)
				RestPose(child, pose);
		}

		// The largest change of any bone's distance to its parent between two poses of the skeleton.
		float LargestLengthChange(const roj::BoneNode& node, const std::unordered_map<hashed_string, glm::mat4>& before,
			const std::unordered_map<hashed_string, glm::mat4>& after)
		{
			float largest = 0.0f;
			for (const roj::BoneNode& child : node.children)
			{
				const float was = glm::distance(glm::vec3(before.at(child.name)[3]), glm::vec3(before.at(node.name)[3]));
				const float is = glm::distance(glm::vec3(after.at(child.name)[3]), glm::vec3(after.at(node.name)[3]));

				largest = std::max(largest, std::abs(is - was));
				largest = std::max(largest, LargestLengthChange(child, before, after));
			}
			return largest;
		}

		float DegreesBetween(const glm::mat4& a, const glm::mat4& b)
		{
			const float cosHalf = std::abs(glm::dot(AnimationPose::DecomposeBone(a).rotation, AnimationPose::DecomposeBone(b).rotation));
			return glm::degrees(2.0f * std::acos(std::min(cosHalf, 1.0f)));
		}

		// The pose edits the reactions are built from, on the guard's rest pose.
		void PoseMath(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			roj::BoneNode* root = guard.mesh->GetRootNode();

			AnimationPose rest;
			RestPose(*root, rest);

			std::unordered_map<hashed_string, glm::mat4> before;
			AnimationPose::GetModelSpaceTransforms(root, rest, before);

			const auto position = [](const std::unordered_map<hashed_string, glm::mat4>& model, const char* bone)
			{
				return glm::vec3(model.at(bone)[3]);
			};

			for (const char* bone : { "pelvis", "spine_02", "head", "hand_l", "foot_r" })
			{
				ctx.Check(before.count(bone) == 1, "the pose has a model transform for %s", bone);
				if (before.count(bone) == 0) continue;

				const glm::mat4 single = AnimationPose::GetModelSpaceTransform(bone, root, rest);
				float difference = 0.0f;
				for (int column = 0; column < 4; ++column)
					for (int row = 0; row < 4; ++row)
						difference = std::max(difference, std::abs(single[column][row] - before.at(bone)[column][row]));

				ctx.Check(difference < 0.0001f, "%s: all bones at once gives what one bone gives (%f)", bone, difference);
			}

			// The left leg: the foot 10 cm up and 10 cm forward.
			{
				const glm::vec3 hip = position(before, "thigh_l");
				const glm::vec3 knee = position(before, "calf_l");
				const glm::vec3 foot = position(before, "foot_l");
				// The front of the guard in model space, where the pose is edited.
				const glm::vec3 front = MathHelper::GetForwardVector(guard.mesh->Rotation);
				const glm::vec3 forward = glm::normalize(MathHelper::XZ(glm::vec3(glm::inverse(guard.mesh->GetWorldMatrix()) * glm::vec4(front, 0.0f))));
				const glm::vec3 target = foot + glm::vec3(0.0f, 0.1f, 0.0f) + forward * 0.1f;

				AnimationPose posed = rest;
				AnimationPose::ApplyTwoBoneIKInPlace(root, posed, "thigh_l", "calf_l", "foot_l", target, 1.0f);

				std::unordered_map<hashed_string, glm::mat4> after;
				AnimationPose::GetModelSpaceTransforms(root, posed, after);

				const glm::vec3 newKnee = position(after, "calf_l");
				const glm::vec3 newFoot = position(after, "foot_l");
				const float miss = glm::distance(newFoot, target);
				const float thighChange = std::abs(glm::distance(hip, newKnee) - glm::distance(hip, knee));
				const float calfChange = std::abs(glm::distance(newKnee, newFoot) - glm::distance(knee, foot));

				const auto bend = [](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
				{
					const glm::vec3 line = glm::normalize(c - a);
					return (b - a) - glm::dot(b - a, line) * line;
				};
				const float side = glm::dot(glm::normalize(bend(hip, knee, foot)), glm::normalize(bend(hip, newKnee, newFoot)));
				const float footTurn = DegreesBetween(before.at("foot_l"), after.at("foot_l"));

				ctx.Metric("ik_thigh_length_m", glm::distance(hip, knee));
				ctx.Metric("ik_miss_mm", miss * 1000.0f);
				ctx.Metric("ik_knee_side", side);
				ctx.Metric("ik_foot_turn_deg", footTurn);

				ctx.Check(miss < 0.005f, "the foot is within 5 mm of the target (%.1f mm)", miss * 1000.0f);
				ctx.Check(thighChange < 0.001f && calfChange < 0.001f, "thigh and calf keep their length (%.2f, %.2f mm)", thighChange * 1000.0f, calfChange * 1000.0f);
				ctx.Check(side > 0.0f, "the knee bends to the same side as before");
				ctx.Check(footTurn < 0.5f, "the foot keeps its angle (%.2f deg)", footTurn);
			}

			// A 30 degree turn of the left upper arm, without stretching anything.
			{
				const glm::quat turned = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f))
					* AnimationPose::DecomposeBone(before.at("upperarm_l")).rotation;

				AnimationPose posed = rest;
				AnimationPose::SetModelRotationsInPlace(root, posed, { { "upperarm_l", turned } }, {}, hashed_string(), glm::mat4(1.0f));

				std::unordered_map<hashed_string, glm::mat4> after;
				AnimationPose::GetModelSpaceTransforms(root, posed, after);

				const float turn = DegreesBetween(before.at("upperarm_l"), after.at("upperarm_l"));
				const float change = LargestLengthChange(*root, before, after);

				ctx.Check(std::abs(turn - 30.0f) < 0.2f, "the upper arm turned by 30 degrees (%.2f)", turn);
				ctx.Check(change < 0.001f, "no bone changed its length (%.3f mm)", change * 1000.0f);
			}

			// The root bone takes a whole transform, the rest follows without stretching.
			{
				const glm::mat4 moved = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.5f, 0.2f)) * before.at("pelvis");

				AnimationPose posed = rest;
				AnimationPose::SetModelRotationsInPlace(root, posed, {}, {}, "pelvis", moved);

				std::unordered_map<hashed_string, glm::mat4> after;
				AnimationPose::GetModelSpaceTransforms(root, posed, after);

				const float miss = glm::distance(position(after, "pelvis"), glm::vec3(moved[3]));
				ctx.Check(miss < 0.001f, "the root bone is where it was put (%.3f mm)", miss * 1000.0f);

				const float thigh = std::abs(glm::distance(position(after, "thigh_l"), position(after, "calf_l"))
					- glm::distance(position(before, "thigh_l"), position(before, "calf_l")));
				ctx.Check(thigh < 0.001f, "the legs keep their length under it (%.3f mm)", thigh * 1000.0f);
			}
		}

		// ── Hitbox modes and motors ─────────────────────────────────────────────────────────────────────────────────

		float DegreesBetweenRotations(const glm::quat& a, const glm::quat& b)
		{
			return glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(glm::dot(a, b)))));
		}

		// The left arm of a guard: powered bodies whose motors follow the animated pose.
		struct PoweredArm
		{
			SkeletalMesh& mesh;
			const std::vector<std::string> bones = { "upperarm_l", "lowerarm_l", "hand_l" };
			const std::vector<float> torques = { 120.0f, 70.0f, 20.0f };

			void SetMode(HitboxMode mode)
			{
				for (const std::string& bone : bones)
					mesh.SetHitboxMode(bone, mode);
			}

			void Drive()
			{
				for (size_t i = 0; i < bones.size(); ++i)
				{
					for (const HitboxData& data : mesh.metaData.hitboxes)
					{
						if (data.boneName != bones[i]) continue;

						const glm::quat parent = AnimationPose::DecomposeBone(mesh.GetBoneMatrix(data.parentBone)).rotation;
						const glm::quat child = AnimationPose::DecomposeBone(mesh.GetBoneMatrix(bones[i])).rotation;
						mesh.SetHitboxMotor(data.boneName, glm::inverse(parent) * child, torques[i]);
					}
				}
			}

			// How far the worst arm body is turned from the animated bone, in degrees.
			float Angle()
			{
				float largest = 0.0f;
				for (const std::string& bone : bones)
				{
					Body* body = mesh.FindHitboxByName(bone);
					if (body == nullptr) continue;

					const glm::quat animated = AnimationPose::DecomposeBone(mesh.GetBoneMatrixWorld(bone)).rotation;
					largest = std::max(largest, DegreesBetweenRotations(animated, FromPhysics(body->GetRotation())));
				}
				return largest;
			}
		};

		void PoweredArmHit(Ctx& ctx, bool walking)
		{
			const BoxScope boxes;
			NpcBase* guard = nullptr;

			if (walking == false)
			{
				guard = &SpawnWatchedGuard(ctx);
			}
			else
			{
				const glm::vec3 floor = Kit::Room(ctx);

				glm::vec3 far;
				if (ctx.world.FindClearSpot(floor, 10.0f, 0.0f, 180.0f, far) == false)
					ctx.Abort("no open ground 10 m away to walk to");
				far = Kit::FloorOf(far);

				glm::vec3 watch;
				const glm::vec3 middle = (floor + far) * 0.5f;
				if (ctx.world.FindClearSpot(middle, 5.0f, Kit::Yaw(floor, far) + 90.0f, 80.0f, watch) == false
					&& ctx.world.FindClearSpot(middle, 5.0f, Kit::Yaw(floor, far) - 90.0f, 80.0f, watch) == false)
					ctx.Abort("no open ground beside the walk to watch it from");

				Kit::SpawnTaskPoint(ctx, "walk_a", floor, "walk_b", 1.0f);
				Kit::SpawnTaskPoint(ctx, "walk_b", far, "walk_a");

				ctx.puppet.TeleportTo(Kit::FloorOf(watch));
				ctx.puppet.Hold(Posture::Still);
				guard = &Kit::SpawnGuard(ctx, "guard", floor, Kit::Yaw(floor, far), "walk_b");

				Kit::Aim(ctx, Kit::FloorOf(watch), middle);
				ctx.Wait(1.5f);
			}

			SkeletalMesh& mesh = *guard->mesh;
			PoweredArm arm{ mesh };

			Body* lowerarm = mesh.FindHitboxByName("lowerarm_l");
			if (lowerarm == nullptr)
				ctx.Abort("the guard has no left forearm hitbox");

			const glm::vec3 start = guard->Position;
			float gap = 0.0f;
			bool finite = true;
			bool seen = true;

			const auto frame = [&]()
			{
				arm.Drive();
				if (walking)
					Kit::Aim(ctx, ctx.puppet.Position(), mesh.Position);
				ctx.Wait(0.001f);
				gap = std::max(gap, MaxJointGap(mesh, arm.bones));
				finite = finite && AllFinite(mesh);
				seen = seen && mesh.WasRended;
			};

			arm.Drive();
			arm.SetMode(HitboxMode::Powered);
			arm.Drive();
			ctx.Check(mesh.HasSimulatedHitboxes(), "the arm bodies are simulated");

			for (float passed = 0.0f; passed < 1.0f; passed += Time::DeltaTimeF)
				frame();

			const float before = arm.Angle();
			ctx.Metric("angle_before_hit_deg", before);
			if (walking == false)
				ctx.Check(before < 10.0f, "the arm follows the animation within 10 degrees (%.1f)", before);

			const glm::vec3 forward = glm::normalize(MathHelper::XZ(MathHelper::GetForwardVector(mesh.Rotation)));
			Physics::AddImpulse(lowerarm, -forward * 20.0f);

			float peak = 0.0f;
			float after = 0.0f;       // the worst angle once the hit has settled
			float time = 0.0f;
			for (; time < 2.5f; time += Time::DeltaTimeF)   // then the walk is over
			{
				frame();
				const float angle = arm.Angle();
				if (time < 0.3f)
					peak = std::max(peak, angle);
				if (time >= 1.5f)
					after = std::max(after, angle);
			}

			ctx.Metric("peak_angle_deg", peak);
			ctx.Metric("worst_angle_after_1500ms_deg", after);
			ctx.Metric("max_gap", gap);
			ctx.Metric("walked_m", Kit::Flat(start, guard->Position));

			ctx.Check(peak > 15.0f, "the hit turns the arm more than 15 degrees within 0.3 s (%.1f)", peak);
			const float limit = walking ? 15.0f : 10.0f;
			ctx.Check(after < limit, "it is back under %.0f degrees 1.5 s after the hit (%.1f)", limit, after);
			ctx.Check(finite, "every hitbox body stayed finite");
			ctx.Check(gap < 0.05f, "no arm joint was 5 cm or more apart (%.3f m)", gap);
			ctx.Check(seen, "the camera saw the guard the whole time");
			if (walking)
				ctx.Check(Kit::Flat(start, guard->Position) > 1.0f, "the guard walked");

			arm.SetMode(HitboxMode::Kinematic);
			ctx.Wait(0.5f);

			ctx.Check(mesh.HasSimulatedHitboxes() == false, "nothing is simulated any more");
			ctx.Check(AllFinite(mesh), "every hitbox body is finite after the switch back");
			ctx.Check(guard->Health > 0.0f && mesh.InRagdoll == false, "the guard still stands");
		}

		void PoweredArmStanding(Ctx& ctx)
		{
			PoweredArmHit(ctx, false);
		}

		void PoweredArmWalking(Ctx& ctx)
		{
			PoweredArmHit(ctx, true);
		}

		// ── The reaction module, with the scenario as its owner ─────────────────────────────────────────────────────

		// What the NPC will do for its reaction, done here after the NPC's own update (BODY_REACTION_DESIGN.md 5.2).
		struct Owner
		{
			NpcBase& npc;
			ReactiveBody body;

			FallRequest fall;
			int falls = 0;
			int stumblesStarted = 0;
			int stumblesEnded = 0;
			int wallImpacts = 0;

			explicit Owner(NpcBase& npc, const BodyReactionTuning& tuning = BodyReactionTuning())
				: npc(npc), body(&npc, npc.mesh, npc.controller, BodyReactionRig(), tuning)
			{
				body.LoadAssets();
			}

			// After ctx.Wait.
			void Update()
			{
				const AnimationPose animated = npc.mesh->GetAnimationPose();
				AnimationPose out;
				if (body.Update(animated, Time::DeltaTimeF, out))
					npc.mesh->PasteAnimationPose(out);

				for (const BodyReactionEvent& event : body.TakeEvents())
				{
					switch (event.type)
					{
					case BodyReactionEventType::StumbleStarted: ++stumblesStarted; break;
					case BodyReactionEventType::StumbleEnded: ++stumblesEnded; break;
					case BodyReactionEventType::WallImpact: ++wallImpacts; break;
					case BodyReactionEventType::FallRequested:
						++falls;
						fall = event.fall;
						npc.StartStunnedRagdoll();
						body.ApplyFallKick(event.fall);
						break;
					}
				}

				CharacterController* controller = npc.controller;
				if (body.MovesOwner() && controller != nullptr)
				{
					const glm::vec3 velocity = body.BodyVelocity();
					controller->SetVelocity(glm::vec3(velocity.x, controller->GetVelocity().y, velocity.z));
				}
			}

			void Frame(Ctx& ctx)
			{
				ctx.Wait(0.001f);
				Update();
			}

			// A bullet's hit: in the middle of the body, `impulse` in N*s.
			void Hit(const char* bone, const glm::vec3& impulse)
			{
				Body* hit = npc.mesh->FindHitboxByName(bone);
				const glm::vec3 point = hit != nullptr ? glm::vec3(FromPhysics(hit->GetCenterOfMassPosition())) : npc.Position;
				body.Hit({ bone, point, impulse });
			}
		};

		glm::vec3 FlatForward(SkeletalMesh& mesh)
		{
			return glm::normalize(MathHelper::XZ(MathHelper::GetForwardVector(mesh.Rotation)));
		}

		glm::vec3 FlatRight(SkeletalMesh& mesh)
		{
			return glm::normalize(MathHelper::XZ(MathHelper::GetRightVector(mesh.Rotation)));
		}

		// 30 damage and 10 damage, at 12 + 1.1 per point of damage.
		constexpr float HardHit = 45.0f;
		constexpr float LightHit = 23.0f;

		void BodyHit(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;
			Owner owner(guard);

			// Only the trunk gives to the bullet: one in the chest has nothing to do with the legs.
			const glm::vec3 way = FlatRight(mesh);
			const auto chest = [&] { return glm::dot(glm::vec3(mesh.GetBoneMatrixWorld("spine_02")[3]), way); };
			const float before = chest();
			float moved = 0.0f;
			owner.Hit("spine_02", way * LightHit);

			bool powered = false;
			bool reacting = false;
			float gap = 0.0f;
			float time = 0.0f;
			RagdollPeaks peaks;
			for (; time < 2.0f; time += Time::DeltaTimeF)
			{
				owner.Frame(ctx);
				powered = powered || mesh.HasSimulatedHitboxes();
				reacting = reacting || time < 0.2f && owner.body.State() == BodyReactionState::Reacting;
				moved = std::max(moved, chest() - before);
				Sample(mesh, peaks);
			}
			gap = peaks.gap;
			ctx.Metric("chest_moved_m", moved);

			PeakMetrics(ctx, peaks);
			ctx.Check(reacting, "it reacts within 0.2 s of the hit");
			ctx.Check(!powered && moved > 0.008f && moved < 0.08f, "its legs stay on the animation, and the chest gives a little to the bullet (%.3f m)", moved);
			for (; time < 6.0f && owner.body.State() != BodyReactionState::Upright; time += Time::DeltaTimeF)
				owner.Frame(ctx);
			ctx.Metric("in_pain_until_s", time);
			ctx.Check(owner.body.State() == BodyReactionState::Upright, "the pain is over in some seconds, it is upright again (%.1f s)", time);
			ctx.Check(owner.falls == 0 && owner.stumblesStarted == 0, "a light hit neither staggers nor drops it");
			ctx.Check(mesh.HasSimulatedHitboxes() == false, "and nothing of it is simulated any more");
			ctx.Check(AllFinite(mesh), "every hitbox body is finite");
			ctx.Check(gap < 0.05f, "no joint is 5 cm or more apart (%.3f m)", gap);
		}

		void BodyAimDisturbed(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;
			Owner owner(guard);

			owner.Hit("upperarm_r", -FlatForward(mesh) * HardHit);

			float early = 0.0f;
			float late = 0.0f;
			for (float time = 0.0f; time < 2.0f; time += Time::DeltaTimeF)
			{
				owner.Frame(ctx);
				const float angle = DegreesBetweenRotations(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), owner.body.AimDisturbance());
				if (time < 0.2f)
					early = std::max(early, angle);
				if (time >= 1.5f)
					late = std::max(late, angle);
			}

			ctx.Metric("aim_disturbance_peak_deg", early);
			ctx.Metric("aim_disturbance_after_1500ms_deg", late);
			ctx.Check(early > 5.0f, "a hit on the gun arm turns the aim more than 5 degrees within 0.2 s (%.1f)", early);
			ctx.Check(late < 2.0f, "1.5 s later the aim is back within 2 degrees (%.2f)", late);
			ctx.Check(owner.falls == 0, "it stays on its feet");
		}

		void BodyPushRecovers(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;
			Owner owner(guard);

			const glm::vec3 start = guard.Position;
			const glm::vec3 side = FlatRight(mesh);
			owner.body.Push(side * 2.0f);

			bool stumbled = false;
			int steps = 0;
			float upright = -1.0f;
			for (float time = 0.0f; time < 3.0f; time += Time::DeltaTimeF)
			{
				owner.Frame(ctx);
				steps = std::max(steps, owner.body.Balance().stepsTaken);
				if (owner.body.State() == BodyReactionState::Stumbling)
					stumbled = true;
				else if (stumbled && upright < 0.0f && owner.body.State() == BodyReactionState::Upright)
					upright = time;
			}

			ctx.Metric("steps", steps);
			ctx.Metric("upright_after_s", upright);
			ctx.Metric("moved_sideways_m", glm::dot(guard.Position - start, side));
			ctx.Check(stumbled, "the push makes it stumble");
			ctx.Check(steps >= 1 && steps <= 3, "it catches itself in at most 3 steps (%d)", steps);
			ctx.Check(upright >= 0.0f, "it is upright within 3 s");
			ctx.Check(owner.falls == 0, "it never falls");
			ctx.Check(owner.stumblesStarted == 1 && owner.stumblesEnded == 1, "one stumble started and ended (%d, %d)", owner.stumblesStarted, owner.stumblesEnded);
			ctx.Check(glm::dot(guard.Position - start, side) > 0.2f, "the body went the way it was pushed");
		}

		void BodyShotThenPushFalls(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;
			Owner owner(guard);

			const glm::vec3 side = FlatRight(mesh);
			owner.Hit("thigh_l", -FlatForward(mesh) * HardHit);
			owner.Hit("thigh_l", -FlatForward(mesh) * HardHit);

			for (float time = 0.0f; time < 0.2f; time += Time::DeltaTimeF)
				owner.Frame(ctx);

			ctx.Metric("stability_after_two_leg_shots", owner.body.Balance().stability);
			owner.body.Push(side * 2.0f);

			float fellAfter = -1.0f;
			RagdollPeaks peaks;
			for (float time = 0.0f; time < 2.0f; time += Time::DeltaTimeF)
			{
				owner.Frame(ctx);
				if (owner.falls > 0 && fellAfter < 0.0f)
					fellAfter = time;
				if (mesh.InRagdoll)
					Sample(mesh, peaks);
			}

			ctx.Metric("fell_after_s", fellAfter);
			PeakMetrics(ctx, peaks);
			ctx.Check(fellAfter >= 0.0f, "it falls within 2 s of the push");
			ctx.Check(owner.falls == 1 && owner.fall.kind == FallKind::BalanceLost, "one fall, because the balance was lost (%d)", owner.falls);
			ctx.Check(owner.body.State() == BodyReactionState::Fallen, "the module knows it is down");
			ctx.Check(AllFinite(mesh), "every hitbox body is finite");
		}

		void BodyCrouchedFalls(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;
			Owner owner(guard);

			owner.body.SetCrouched(true);
			owner.Frame(ctx);
			ctx.Check(owner.falls == 0 && owner.body.IsBalancing() == false, "crouching alone does nothing");

			owner.body.Push(FlatRight(mesh) * 1.0f);
			owner.Frame(ctx);
			owner.Frame(ctx);

			ctx.Check(owner.falls == 1 && owner.fall.kind == FallKind::BalanceLost, "crouched, a 1 m/s push drops it at once (%d)", owner.falls);
			ctx.Check(owner.stumblesStarted <= 1, "it does not stumble on");
		}

		// A guard 0.6 m in front of an obstacle, pushed at it. With `platform` the guard stands 3 m up, and the obstacle is the
		// railing at the edge.
		struct PushOutcome
		{
			int falls = 0;
			FallRequest fall;
			int wallImpacts = 0;
			float furthest = -1000.0f;      // m the pelvis got past the obstacle's near face
			float lowestPast = 1000.0f;     // m above the guard's floor, while at least 0.3 m past it
		};

		// With `own` the guard's own reaction is pushed; otherwise one the scenario drives.
		PushOutcome PushAt(Ctx& ctx, float obstacleHeight, float obstacleDepth, float obstacleWidth, bool platform, float speed, bool own = false)
		{
			glm::vec3 floor = Kit::Room(ctx);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 6.0f, 90.0f, 180.0f, spot) == false)
				ctx.Abort("no open ground 6 m away to watch from");
			const glm::vec3 watch = Kit::FloorOf(spot);
			const glm::vec3 base = floor;

			const glm::vec3 forward(0.0f, 0.0f, 1.0f);   // yaw 0
			if (platform)
			{
				const auto ceiling = Physics::LineTrace(floor + glm::vec3(0.0f, 0.5f, 0.0f), floor + glm::vec3(0.0f, 5.5f, 0.0f), BodyType::World);
				if (ceiling.hasHit)
					ctx.Abort("no room for a 3 m platform here");

				SpawnStaticBox(floor + glm::vec3(0.0f, 1.5f, 0.0f) - forward * 0.8f, glm::vec3(3.0f, 3.0f, 3.0f));
				floor.y += 3.0f;
			}

			ctx.puppet.TeleportTo(watch);
			ctx.puppet.Hold(Posture::Still);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			Kit::Aim(ctx, watch, base);
			ctx.Wait(2.0f);

			SkeletalMesh& mesh = *guard.mesh;
			ctx.Check(mesh.WasRended, "the camera sees the guard");
			ctx.Check(FlatForward(mesh).z > 0.99f, "the guard faces along +Z, so the obstacle can be an axis aligned box");
			ctx.Metric("guard_height_above_start_m", mesh.Position.y - base.y);

			const glm::vec3 face(mesh.Position.x, floor.y, mesh.Position.z + 0.6f);
			SpawnStaticBox(face + glm::vec3(0.0f, obstacleHeight * 0.5f, obstacleDepth * 0.5f), glm::vec3(obstacleWidth, obstacleHeight, obstacleDepth));

			std::unique_ptr<Owner> owner;
			if (own)
				guard.PushBody(forward * speed);
			else
			{
				owner = std::make_unique<Owner>(guard);
				owner->body.Push(forward * speed);
			}

			PushOutcome outcome;
			RagdollPeaks peaks;
			Body* pelvis = mesh.FindHitboxByName("pelvis");
			if (pelvis == nullptr)
				ctx.Abort("the guard has no pelvis hitbox");

			for (float time = 0.0f; time < 3.0f; time += Time::DeltaTimeF)
			{
				if (owner)
					owner->Frame(ctx);
				else
				{
					ctx.Wait(0.001f);
					if (outcome.falls == 0 && guard.GetReaction() != nullptr && guard.GetReaction()->State() == BodyReactionState::Fallen)
					{
						outcome.falls = 1;
						outcome.fall = guard.GetReaction()->LastFall();
					}
				}

				// Only what the push and the fall do counts: a get-up moves the body by itself.
				if (GetsUp(guard) == false)
				{
					const glm::vec3 position = FromPhysics(pelvis->GetPosition());
					const float past = glm::dot(position - face, forward);
					outcome.furthest = std::max(outcome.furthest, past);
					if (past > 0.3f)
						outcome.lowestPast = std::min(outcome.lowestPast, position.y - floor.y);
				}
				if (mesh.InRagdoll)
					Sample(mesh, peaks);
			}

			if (owner)
			{
				outcome.falls = owner->falls;
				outcome.fall = owner->fall;
				outcome.wallImpacts = owner->wallImpacts;
			}

			ctx.Metric("falls", outcome.falls);
			ctx.Metric("fall_kind", outcome.falls > 0 ? static_cast<int>(outcome.fall.kind) : -1);
			ctx.Metric("wall_impacts", outcome.wallImpacts);
			ctx.Metric("furthest_past_face_m", outcome.furthest);
			PeakMetrics(ctx, peaks);
			ctx.Check(AllFinite(mesh), "every hitbox body is finite");
			return outcome;
		}

		void BodyRailingOver(Ctx& ctx)
		{
			const BoxScope boxes;
			const PushOutcome outcome = PushAt(ctx, 1.0f, 0.1f, 4.0f, true, 3.0f);

			ctx.Metric("lowest_past_railing_m", outcome.lowestPast);
			ctx.Check(outcome.falls == 1 && outcome.fall.kind == FallKind::Over, "it goes over the railing (%d)", outcome.falls);
			ctx.Check(outcome.fall.hasDrop, "the drop behind the railing is seen");
			ctx.Check(outcome.furthest > 0.3f, "the pelvis gets past the railing (%.2f m)", outcome.furthest);
			ctx.Check(outcome.lowestPast < 0.0f, "and below the platform (%.2f m)", outcome.lowestPast);
		}

		void BodyRailingTooHigh(Ctx& ctx)
		{
			const BoxScope boxes;
			const PushOutcome outcome = PushAt(ctx, 1.6f, 0.1f, 4.0f, true, 3.0f);

			ctx.Check(outcome.falls == 0 || outcome.fall.kind == FallKind::BalanceLost, "no fall over a railing above mid-spine");
			ctx.Check(outcome.wallImpacts > 0, "the railing counts as a wall");
			ctx.Check(outcome.furthest < 0.1f, "the pelvis stays on the near side (%.2f m)", outcome.furthest);
		}

		void BodyTrip(Ctx& ctx)
		{
			const BoxScope boxes;
			const PushOutcome outcome = PushAt(ctx, 0.4f, 0.3f, 2.0f, false, 2.5f);

			ctx.Check(outcome.falls == 1 && outcome.fall.kind == FallKind::Trip, "it trips over the box (%d)", outcome.falls);
		}

		// ── Tunnelling and level geometry ───────────────────────────────────────────────────────────────────────────

		// A knocked out guard 1 m from a 5 cm wall, thrown at it at 350 m/s: the whole ragdoll, or only its right hand. At 30 frames a
		// second that is 11 m in one step, far past the wall.
		void Tunnel(Ctx& ctx, bool corrected, bool wholeBody)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx, 180.0f);
			SkeletalMesh& mesh = *guard.mesh;
			mesh.RagdollCorrection.enabled = corrected;

			const glm::vec3 forward = glm::normalize(MathHelper::XZ(MathHelper::GetForwardVector(mesh.Rotation)));
			ctx.Check(forward.z > 0.99f, "the guard faces along +Z, so the wall can be an axis aligned box");

			const glm::vec3 face = mesh.Position + forward * 1.0f;
			SpawnStaticBox(face + forward * 0.025f + glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(4.0f, 3.0f, 0.05f));

			KnockOut(guard);
			ctx.Wait(0.1f);

			Body* hand = mesh.FindHitboxByName("hand_r");
			if (hand == nullptr)
				ctx.Abort("the guard has no right hand hitbox");

			RagdollPeaks peaks;
			for (Body* body : mesh.hitboxBodies)
			{
				if (wholeBody || body == hand)
					Physics::SetLinearVelocity(body, forward * 350.0f);
			}
			Sample(mesh, peaks);
			Watch(ctx, mesh, 3.0f, peaks);

			int beyond = 0;
			float furthest = -1000.0f;
			for (Body* body : mesh.hitboxBodies)
			{
				const float past = glm::dot(FromPhysics(body->GetCenterOfMassPosition()) - face, forward);
				furthest = std::max(furthest, past);
				if (past > 0.05f)
					++beyond;
			}

			ctx.Metric("bodies_beyond_wall", beyond);
			ctx.Metric("furthest_past_wall_m", furthest);
			ctx.Metric("max_gap", MaxJointGap(mesh, HitboxNames));
			PeakMetrics(ctx, peaks);
			ctx.Check(mesh.InRagdoll, "the guard lies as a ragdoll");
			ctx.Check(AllFinite(mesh), "every hitbox body is finite");
		}

		void RagdollTunnel(Ctx& ctx) { Tunnel(ctx, true, true); }
		void RagdollTunnelOff(Ctx& ctx) { Tunnel(ctx, false, true); }
		void RagdollTunnelHand(Ctx& ctx) { Tunnel(ctx, true, false); }
		void RagdollTunnelHandOff(Ctx& ctx) { Tunnel(ctx, false, false); }

		// The ragdoll correction and the probes find walls with traces, which only report bodies that belong to an entity: every
		// static world body of the level has to have one.
		void LevelGeometry(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);

			int world = 0;
			int ownerless = 0;
			JPH::BodyIDVector ids;
			Physics::physics_system->GetBodies(ids);
			for (const JPH::BodyID& id : ids)
			{
				const JPH::BodyLockRead lock(Physics::physics_system->GetBodyLockInterface(), id);
				if (!lock.Succeeded() || !lock.GetBody().IsStatic()) continue;

				const BodyData* data = Physics::GetBodyData(&lock.GetBody());
				if (data == nullptr || (data->group & BodyType::World) == static_cast<BodyType>(0)) continue;

				++world;
				if (data->OwnerEntity == nullptr)
					++ownerless;
			}

			const auto ground = Physics::LineTrace(floor + glm::vec3(0.0f, 1.0f, 0.0f), floor - glm::vec3(0.0f, 1.0f, 0.0f), BodyType::World);

			int walls = 0;
			for (int i = 0; i < 8; ++i)
			{
				const float angle = glm::radians(45.0f * static_cast<float>(i));
				const glm::vec3 from = floor + glm::vec3(0.0f, 1.0f, 0.0f);
				const glm::vec3 to = from + glm::vec3(std::sin(angle), 0.0f, std::cos(angle)) * 60.0f;
				const auto line = Physics::LineTrace(from, to, BodyType::World);
				const auto sphere = Physics::SphereTrace(from, to, 0.12f, BodyType::World);
				if (line.hasHit && sphere.hasHit)
					++walls;
			}

			ctx.Metric("static_world_bodies", world);
			ctx.Metric("without_owner", ownerless);
			ctx.Metric("directions_with_a_wall", walls);
			ctx.Check(world > 0 && ownerless == 0, "every static world body of the level has an owner entity (%d of %d have none)", ownerless, world);
			ctx.Check(ground.hasHit, "a ray down finds the floor of the level");
			ctx.Check(walls > 0, "rays and sphere casts find walls of the level");
		}

		// ── The simulated stumble ────────────────────────────────────────────────────────────────────────────────────

		// Pushed every way, also between the four main ones: it catches itself with steps, and a foot on the ground stays there.
		template <int Start>
		void StumbleDirections(Ctx& ctx)
		{
			const BoxScope boxes;
			const char* feet[2] = { "foot_l", "foot_r" };
			float worstSlide = 0.0f, worstGap = 0.0f;

			for (int angle = Start; angle < 360; angle += 90)
			{
				NpcBase& guard = SpawnWatchedGuard(ctx);
				SkeletalMesh& mesh = *guard.mesh;
				Owner owner(guard);

				const float radians = glm::radians(static_cast<float>(angle));
				const glm::vec3 way = FlatForward(mesh) * std::cos(radians) + FlatRight(mesh) * std::sin(radians);
				const glm::vec3 start = guard.Position;

				// The corners of both soles, on the feet as they stand flat now. A foot may roll over its heel, toes or edge: what
				// must not slide is the corner it stands on.
				glm::vec3 corners[2][4];
				for (int foot = 0; foot < 2; ++foot)
				{
					const glm::mat4 bone = mesh.GetBoneMatrixWorld(feet[foot]);
					int corner = 0;
					for (const float length : { -0.05f, 0.14f })
						for (const float width : { -0.04f, 0.04f })
						{
							glm::vec3 point = glm::vec3(bone[3]) + FlatForward(mesh) * length + FlatRight(mesh) * width;
							point.y = mesh.Position.y;
							corners[foot][corner++] = glm::vec3(glm::inverse(bone) * glm::vec4(point, 1.0f));
						}
				}
				owner.body.Push(way * 2.0f);

				glm::mat4 before[2] = {};
				glm::vec3 slid[2] = {};
				bool held[2] = { false, false };
				float slide = 0.0f, gap = 0.0f;
				int steps = 0, heldFrames = 0;
				for (float time = 0.0f; time < 4.0f && owner.stumblesEnded == 0 && owner.falls == 0; time += Time::DeltaTimeF)
				{
					owner.Frame(ctx);
					steps = std::max(steps, owner.body.Balance().stepsTaken);
					gap = std::max(gap, MaxJointGap(mesh, HitboxNames));

					for (int foot = 0; foot < 2; ++foot)
					{
						if (owner.body.FootPlanted(foot) == false || owner.body.Recovering())
						{
							held[foot] = false;
							continue;
						}
						const glm::mat4 bone = mesh.GetBoneMatrixWorld(feet[foot]);
						if (held[foot])
						{
							const auto corner = [&](const glm::mat4& at, int i) { return glm::vec3(at * glm::vec4(corners[foot][i], 1.0f)); };
							int lowest = 0;
							for (int i = 1; i < 4; ++i)
								if (corner(before[foot], i).y < corner(before[foot], lowest).y)
									lowest = i;
							slid[foot] += MathHelper::XZ(corner(bone, lowest) - corner(before[foot], lowest));
							slide = std::max(slide, glm::length(slid[foot]));
							++heldFrames;
						}
						else
							slid[foot] = glm::vec3(0.0f);
						before[foot] = bone;
						held[foot] = true;
					}
				}

				worstSlide = std::max(worstSlide, slide);
				worstGap = std::max(worstGap, gap);
				const std::string name = "way_" + std::to_string(angle);
				const float travel = glm::dot(guard.Position - start, way);
				ctx.Metric(name + "_steps", steps);
				ctx.Metric(name + "_travel_m", travel);
				ctx.Check(owner.stumblesStarted == 1 && owner.stumblesEnded == 1 && owner.falls == 0, "%s: it stumbles and catches itself (%d falls)", name.c_str(), owner.falls);
				ctx.Check(steps >= 1 && heldFrames > 0, "%s: it takes steps (%d)", name.c_str(), steps);
				ctx.Check(travel > 0.15f, "%s: it goes the way it was pushed (%.2f m)", name.c_str(), travel);
				ctx.Check(slide < 0.02f, "%s: a foot on the ground moves less than 2 cm (%.1f cm)", name.c_str(), slide * 100.0f);
				ctx.Check(gap < 0.05f, "%s: no joint is 5 cm or more apart (%.3f m)", name.c_str(), gap);
				ctx.Check(AllFinite(mesh), "%s: every hitbox body is finite", name.c_str());
				guard.Destroy();
			}

			ctx.Metric("worst_foot_slide_cm", worstSlide * 100.0f);
			ctx.Metric("worst_joint_gap_m", worstGap);
		}

		void PushMidStumble(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			SkeletalMesh& mesh = *guard.mesh;
			Owner owner(guard);

			const glm::vec3 side = FlatRight(mesh);
			owner.body.Push(side * 2.0f);
			for (float time = 0.0f; time < 0.2f; time += Time::DeltaTimeF)
				owner.Frame(ctx);
			ctx.Check(owner.body.State() == BodyReactionState::Stumbling && owner.falls == 0, "it stumbles");

			owner.body.Push(side * 4.5f);
			owner.Frame(ctx);
			ctx.Check(owner.falls == 1 && owner.fall.kind == FallKind::BalanceLost, "a push past what it can step to drops it at once (%d)", owner.falls);
		}

		// ── Phase F: the NPC's own reaction ──────────────────────────────────────────────────────────────────────────

		// A plain entity that says it is a bullet: the class name is all the NPC reads of the weapon.
		Entity* BulletStandIn()
		{
			if (bulletStandIn == nullptr)
			{
				bulletStandIn = std::make_unique<Entity>();
				bulletStandIn->ClassName = "bullet";
			}
			return bulletStandIn.get();
		}

		void ShootAt(NpcBase& npc, const char* bone, const glm::vec3& direction, float damage)
		{
			Body* body = npc.mesh->FindHitboxByName(bone);
			const glm::vec3 point = body != nullptr ? glm::vec3(FromPhysics(body->GetCenterOfMassPosition())) : npc.Position;
			npc.OnPointDamage(damage, point, direction, bone, nullptr, BulletStandIn());
		}

		// The same where the bullet meets the skin, `across` metres to the NPC's right of the middle of the part.
		void ShootSkin(NpcBase& npc, const char* bone, const glm::vec3& direction, float damage, float across = 0.0f)
		{
			Body* body = npc.mesh->FindHitboxByName(bone);
			if (body == nullptr) return;

			const glm::vec3 middle = glm::vec3(FromPhysics(body->GetCenterOfMassPosition())) + FlatRight(*npc.mesh) * across;
			const glm::vec3 from = middle - direction * 0.6f;
			std::vector<Body*> others;
			for (Body* other : npc.mesh->hitboxBodies)
				if (other != body) others.push_back(other);
			const auto hit = Physics::LineTrace(from, middle, BodyType::HitBox, others);
			npc.OnPointDamage(damage, hit.hasHit ? hit.position : middle, direction, bone, nullptr, BulletStandIn());
		}

		// A bullet that flies and hits by itself, as the player's guns make them: from `from` metres in front of the part.
		void FireAt(Ctx& ctx, NpcBase& npc, const char* bone, const glm::vec3& direction, float damage, float from = 0.8f)
		{
			const Body* part = npc.mesh->FindHitboxByName(bone);
			if (part == nullptr) ctx.Abort("the NPC has no such part");
			Bullet* bullet = static_cast<Bullet*>(Entity::Spawn("bullet"));
			bullet->LoadAssets();
			bullet->OwnerTag = "player";
			bullet->Position = glm::vec3(FromPhysics(part->GetCenterOfMassPosition())) - direction * from;
			bullet->Rotation = MathHelper::FindLookAtRotation(glm::vec3(0.0f), direction);
			bullet->Start();
			bullet->Damage = damage;
			bullet->damageCauser = Player::Instance;
		}

		// How fast and how far the body goes the way of the bullet.
		struct Shoved { float atOnce = 0.0f, speed = 0.0f, part = 0.0f, trunk = 0.0f, hips = 0.0f; bool ragdoll = false; };

		glm::vec3 BodyVelocity(SkeletalMesh& mesh)
		{
			glm::vec3 sum(0.0f);
			float mass = 0.0f;
			for (const Body* body : mesh.hitboxBodies)
			{
				sum += glm::vec3(FromPhysics(body->GetLinearVelocity())) * Physics::BodyMass(body);
				mass += Physics::BodyMass(body);
			}
			return sum / std::max(mass, 0.001f);
		}

		Shoved WatchShove(Ctx& ctx, NpcBase& guard, const char* bone, const glm::vec3& way, float seconds)
		{
			SkeletalMesh& mesh = *guard.mesh;
			const auto along = [&](const char* name) { return glm::dot(glm::vec3(mesh.GetBoneMatrixWorld(name)[3]), way); };
			const float trunk = along("spine_02"), hips = along("pelvis");
			Shoved result;
			for (float time = 0.0f; time < seconds; time += Time::DeltaTimeF)
			{
				ctx.Step();
				result.ragdoll = result.ragdoll || mesh.InRagdoll;
				if (mesh.InRagdoll || mesh.HasSimulatedHitboxes())
				{
					result.speed = std::max(result.speed, glm::dot(BodyVelocity(mesh), way));
					if (time < 0.15f) result.atOnce = result.speed;   // before its own steps come into it
					result.part = std::max(result.part, glm::dot(glm::vec3(FromPhysics(mesh.FindHitboxByName(bone)->GetLinearVelocity())), way));
				}
				result.trunk = std::max(result.trunk, along("spine_02") - trunk);
				result.hips = std::max(result.hips, along("pelvis") - hips);
			}
			return result;
		}

		void BulletShove(Ctx& ctx)
		{
			const BoxScope boxes;
			struct Case { const char* name; const char* bone; float damage; bool kills; };
			const Case cases[] = { { "chest", "spine_02", 25.0f, false }, { "arm", "upperarm_l", 25.0f, false }, { "thigh", "thigh_r", 25.0f, false },
				{ "calf", "calf_r", 25.0f, false }, { "chest_70", "spine_02", 70.0f, false }, { "dead_25", "spine_02", 25.0f, true }, { "dead_70", "spine_02", 70.0f, true } };
			for (const Case& item : cases)
			{
				ctx.world.RemoveNpcs();
				NpcBase& guard = SpawnWatchedGuard(ctx);
				const glm::vec3 way = -FlatForward(*guard.mesh);
				guard.Health = item.kills ? 1.0f : 1000.0f;
				FireAt(ctx, guard, item.bone, way, item.damage);
				const Shoved shoved = WatchShove(ctx, guard, item.bone, way, 0.8f);
				ctx.Metric((std::string(item.name) + "_at_once_ms").c_str(), shoved.atOnce);
				ctx.Metric((std::string(item.name) + "_body_ms").c_str(), shoved.speed);
				ctx.Metric((std::string(item.name) + "_part_ms").c_str(), shoved.part);
				ctx.Metric((std::string(item.name) + "_trunk_cm").c_str(), shoved.trunk * 100.0f);
				ctx.Metric((std::string(item.name) + "_hips_cm").c_str(), shoved.hips * 100.0f);
				ctx.Metric((std::string(item.name) + "_ragdoll").c_str(), shoved.ragdoll ? 1.0f : 0.0f);
				ctx.Check(guard.Health < (item.kills ? 1.0f : 1000.0f), "the bullet hits (%s)", item.name);
				if (shoved.ragdoll)
					ctx.Check(shoved.speed < 2.0f, "it goes down without flying off (%s, %.1f m/s)", item.name, shoved.speed);
				else
					ctx.Check(shoved.atOnce < 0.35f, "it is hardly shoved (%s, %.2f m/s)", item.name, shoved.atOnce);
			}
		}

		const ReactiveBody& ReactionOf(Ctx& ctx, NpcBase& npc)
		{
			if (npc.GetReaction() == nullptr)
				ctx.Abort("the NPC has no body reaction");
			return *npc.GetReaction();
		}

		float FlatSpeed(const NpcBase& npc)
		{
			return glm::length(MathHelper::XZ(npc.controller->GetVelocity()));
		}

		struct WalkResult
		{
			float seconds = -1.0f;       // from the start to the second point
			bool reacted = false;        // within 0.2 s of the hit
			float longestSlow = 0.0f;    // s in one go under half the walk speed, after the hit
			bool fell = false;
			bool stillSimulated = true;  // 2 s after the hit
		};

		// A guard walks from one task point to the other; with `hit`, a bullet takes it in the side half way.
		WalkResult WalkBetween(Ctx& ctx, const glm::vec3& from, const glm::vec3& to, bool hit)
		{
			ctx.world.RemoveNpcs();
			NpcBase& guard = Kit::SpawnGuard(ctx, "walker", from, Kit::Yaw(from, to), "walk_a");
			const float walk = guard.*(&NpcAccess::speed);
			const ReactiveBody& reaction = ReactionOf(ctx, guard);

			WalkResult result;
			const double started = ctx.Now();
			double hitAt = -1.0;
			float slow = 0.0f;

			while (ctx.Now() - started < 20.0)
			{
				ctx.Wait(0.001f);

				if (hit && hitAt < 0.0 && Kit::Flat(guard.Position, from) > 3.0f)
				{
					const GoesOn goesOn(guard);
					ShootAt(guard, "spine_02", FlatRight(*guard.mesh), 10.0f);
					hitAt = ctx.Now();
					continue;
				}

				result.fell = result.fell || guard.IsOnTheGround() || reaction.State() == BodyReactionState::Fallen;

				if (hitAt >= 0.0)
				{
					if (ctx.Now() - hitAt <= 0.2 + 1.0e-3)
						result.reacted = result.reacted || reaction.IsActive();
					if (ctx.Now() - hitAt >= 2.0 && ctx.Now() - hitAt < 2.0 + Time::DeltaTimeF)
						result.stillSimulated = guard.mesh->HasSimulatedHitboxes();

					slow = FlatSpeed(guard) < walk * 0.5f ? slow + Time::DeltaTimeF : 0.0f;
					if (Kit::Flat(guard.Position, to) > 1.5f)   // it slows down to arrive
						result.longestSlow = std::max(result.longestSlow, slow);
				}

				if (result.seconds < 0.0f && Kit::Flat(guard.Position, to) < 0.8f)
					result.seconds = static_cast<float>(ctx.Now() - started);

				if (result.seconds >= 0.0f && (hit == false || (hitAt >= 0.0 && ctx.Now() - hitAt > 2.1)))
					break;
			}
			return result;
		}

		void LightHitKeepsWalking(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);

			glm::vec3 to, watch;
			float yaw = 0.0f;
			bool found = false;
			for (yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
				found = ctx.world.FindClearSpot(floor, 8.0f, yaw, 10.0f, to, 1.5f);
			if (found == false)
				ctx.Abort("no 8 m of open ground to walk along");
			to = Kit::FloorOf(to);

			const glm::vec3 middle = (floor + to) * 0.5f;
			if (ctx.world.FindClearSpot(middle, 6.0f, Kit::Yaw(floor, to) + 90.0f, 45.0f, watch) == false
				&& ctx.world.FindClearSpot(middle, 6.0f, Kit::Yaw(floor, to) - 90.0f, 45.0f, watch) == false)
				ctx.Abort("no place beside the path to watch from");
			ctx.puppet.TeleportTo(Kit::FloorOf(watch));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(watch), middle);

			Kit::SpawnTaskPoint(ctx, "walk_a", floor, "walk_b", 1.0f);
			Kit::SpawnTaskPoint(ctx, "walk_b", to, "walk_a", 1.0f);

			const WalkResult plain = WalkBetween(ctx, floor, to, false);
			ctx.Check(plain.seconds > 0.0f, "a guard walks the 8 m when nothing happens");
			if (plain.seconds <= 0.0f) return;

			const WalkResult hit = WalkBetween(ctx, floor, to, true);
			ctx.Metric("walk_s", plain.seconds);
			ctx.Metric("walk_with_hit_s", hit.seconds);
			ctx.Metric("longest_under_half_walk_speed_s", hit.longestSlow);
			ctx.Check(hit.reacted, "it reacts within 0.2 s of the hit");
			ctx.Check(hit.longestSlow <= 0.3f, "it is never under half its walk speed for more than 0.3 s (%.2f s)", hit.longestSlow);
			ctx.Check(hit.seconds > 0.0f && hit.seconds - plain.seconds <= 1.0f, "it arrives at most 1 s later (%.2f s against %.2f s)", hit.seconds, plain.seconds);
			ctx.Check(hit.fell == false, "a light hit does not fell it");
			ctx.Check(hit.stillSimulated == false, "nothing is physical 2 s after the hit");
		}

		void PushAloneRecovers(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			const ReactiveBody& reaction = ReactionOf(ctx, guard);

			guard.PushBody(FlatRight(*guard.mesh) * 2.0f);

			bool stumbled = false, fell = false;
			int steps = 0;
			float upright = -1.0f;
			for (float time = 0.0f; time < 3.0f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				stumbled = stumbled || reaction.State() == BodyReactionState::Stumbling;
				fell = fell || guard.IsOnTheGround() || reaction.State() == BodyReactionState::Fallen;
				steps = std::max(steps, reaction.Balance().stepsTaken);
				if (upright < 0.0f && stumbled && reaction.State() == BodyReactionState::Upright)
					upright = time;
			}

			ctx.Metric("steps", steps);
			ctx.Metric("upright_after_s", upright);
			ctx.Check(stumbled, "a 2 m/s push makes it stumble");
			ctx.Check(steps <= 3, "it catches itself in at most 3 steps (%d)", steps);
			ctx.Check(fell == false, "it never falls");
			ctx.Check(upright >= 0.0f && reaction.State() == BodyReactionState::Upright, "it is upright again within 3 s (%.2f s)", upright);
		}

		void ShotThenPushFalls(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			const ReactiveBody& reaction = ReactionOf(ctx, guard);

			ShootAt(guard, "thigh_l", -FlatForward(*guard.mesh), 30.0f);
			ShootAt(guard, "thigh_l", -FlatForward(*guard.mesh), 30.0f);
			ctx.Wait(0.2f);
			guard.PushBody(FlatRight(*guard.mesh) * 2.0f);

			const bool fell = ctx.WaitUntil([&] { return guard.IsOnTheGround(); }, 2.0f);
			ctx.Check(fell, "two hits on a thigh and a push put it down");
			ctx.Check(reaction.State() == BodyReactionState::Fallen, "the reaction says it is down");
			ctx.Check(guard.needHelpStunned, "others see that it needs help");
		}

		void PushIntoRailingOver(Ctx& ctx)
		{
			const BoxScope boxes;
			const PushOutcome outcome = PushAt(ctx, 1.0f, 0.1f, 4.0f, true, 3.0f, true);
			ctx.Check(outcome.falls == 1 && outcome.fall.kind == FallKind::Over, "it goes over the railing (%d)", outcome.falls);
			ctx.Check(outcome.furthest > 0.3f && outcome.lowestPast < 0.0f, "the pelvis ends past the railing and under the platform (%.2f m past, %.2f m)", outcome.furthest, outcome.lowestPast);
		}

		// Pushed into something from different distances, forward and backward: whoever arrives with speed goes over it and
		// ends up on the far side, and nobody is thrown up into the air by it.
		struct OverCase
		{
			float height, depth, gap, speed;
			float askew = 0.0f;   // degrees the push is off the straight way over
			float yaw = 0.0f;     // of the guard
		};

		void GoesOver(Ctx& ctx, std::initializer_list<OverCase> cases)
		{
			const glm::vec3 floor = Kit::Room(ctx);
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 6.0f, 90.0f, 180.0f, spot) == false)
				ctx.Abort("no open ground 6 m away to watch from");
			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);   // the body of an NPC nobody sees is not kept up to date

			int number = 0;
			for (const auto& test : cases)
			{
				for (const float way : { 1.0f, -1.0f })
				{
					const BoxScope boxes;
					const std::string name = "guard" + std::to_string(number++);
					NpcBase& guard = Kit::SpawnGuard(ctx, name.c_str(), floor, test.yaw);
					ctx.Wait(1.0f);

					const glm::vec3 direction(0.0f, 0.0f, way);
					const glm::vec3 feet = guard.mesh->Position;
					const glm::vec3 face = feet + direction * test.gap;
					SpawnStaticBox(face + glm::vec3(0.0f, test.height * 0.5f, 0.0f) + direction * (test.depth * 0.5f), glm::vec3(4.0f, test.height, test.depth));
					guard.PushBody(glm::angleAxis(glm::radians(test.askew), glm::vec3(0.0f, 1.0f, 0.0f)) * direction * test.speed);

					Body* pelvis = guard.mesh->FindHitboxByName("pelvis");
					const float standing = FromPhysics(pelvis->GetPosition()).y - feet.y;
					float past = -10.0f, highest = 0.0f;
					for (float time = 0.0f; time < 2.0f; time += Time::DeltaTimeF)
					{
						ctx.Wait(0.001f);
						if (GetsUp(guard)) break;
						const glm::vec3 hips = FromPhysics(pelvis->GetPosition());
						past = std::max(past, glm::dot(hips - face, direction));
						highest = std::max(highest, hips.y - feet.y);
					}
					ctx.Check(past > test.depth, "%.2f m high, %.1f m away, %.1f m/s %s, %.0f askew, guard turned %.0f: the hips get over it (%.2f m past its face)",
						test.height, test.gap, test.speed, way > 0.0f ? "ahead" : "back", test.askew, test.yaw, past);
					ctx.Check(highest < std::max(standing + 0.1f, test.height + 0.4f), "and are not thrown up (%.2f m, standing %.2f m)", highest, standing);
					guard.Destroy();
					ctx.Wait(0.1f);
				}
			}
		}

		void GoesOverObstacles(Ctx& ctx)
		{
			GoesOver(ctx, { { 1.0f, 0.1f, 0.6f, 2.0f }, { 1.0f, 0.1f, 0.6f, 4.0f }, { 1.0f, 0.1f, 1.0f, 4.0f }, { 1.0f, 0.1f, 1.4f, 4.0f },
				{ 1.2f, 0.1f, 0.8f, 4.0f }, { 0.75f, 0.1f, 1.0f, 3.0f }, { 0.75f, 0.7f, 1.0f, 4.0f }, { 0.45f, 0.3f, 0.6f, 2.5f },
				{ 0.45f, 0.3f, 1.2f, 4.0f } });
		}

		void GoesOverAskewAndSideways(Ctx& ctx)
		{
			GoesOver(ctx, { { 1.0f, 0.1f, 0.8f, 4.0f, 35.0f }, { 0.45f, 0.3f, 0.8f, 4.0f, 35.0f }, { 1.0f, 0.1f, 0.8f, 4.0f, 0.0f, 90.0f },
				{ 0.45f, 0.3f, 0.8f, 3.0f, 0.0f, 90.0f } });
		}

		// After a fall over something it gets up where it lies: it is not moved away, and does not stand inside or on top of it.
		void GetsUpBesideObstacles(Ctx& ctx)
		{
			const glm::vec3 floor = Kit::Room(ctx);
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 6.0f, 90.0f, 180.0f, spot) == false)
				ctx.Abort("no open ground 6 m away to watch from");
			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);

			const OverCase cases[] = { { 1.0f, 0.1f, 1.0f, 4.0f }, { 0.75f, 0.7f, 1.0f, 4.0f }, { 0.45f, 0.3f, 0.6f, 2.5f }, { 0.45f, 0.5f, 1.0f, 3.0f } };
			int number = 0;
			for (const auto& test : cases)
			{
				for (const float way : { 1.0f, -1.0f })
				{
					const BoxScope boxes;
					const std::string name = "guard" + std::to_string(number++);
					NpcBase& guard = Kit::SpawnGuard(ctx, name.c_str(), floor, 0.0f);
					ctx.Wait(1.0f);

					const glm::vec3 direction(0.0f, 0.0f, way);
					const glm::vec3 feet = guard.mesh->Position;
					const glm::vec3 face = feet + direction * test.gap;
					SpawnStaticBox(face + glm::vec3(0.0f, test.height * 0.5f, 0.0f) + direction * (test.depth * 0.5f), glm::vec3(4.0f, test.height, test.depth));
					guard.PushBody(direction * test.speed);

					const std::string label = std::to_string(number - 1) + (way > 0.0f ? " ahead" : " back");
					if (ctx.WaitUntil([&] { return GetsUp(guard); }, 8.0f) == false)
					{
						ctx.Check(false, "%s: it falls and gets up again", label.c_str());
						guard.Destroy();
						continue;
					}

					const glm::vec3 lay = FromPhysics(guard.mesh->FindHitboxByName("pelvis")->GetPosition());
					glm::vec3 last = glm::vec3(guard.mesh->GetBoneMatrixWorld("pelvis")[3]);
					ctx.Info("%s: lies %.2f m past the face, %.2f m up, gets up with its feet %.2f m past it, turned %.0f", label.c_str(), glm::dot(lay - face, direction),
						lay.y - feet.y, glm::dot(guard.mesh->Position - face, direction), guard.mesh->Rotation.y);
					float fastest = 0.0f;
					for (float time = 0.0f; time < 6.0f && GetsUp(guard); time += Time::DeltaTimeF)
					{
						ctx.Wait(0.001f);
						const glm::vec3 pelvis = glm::vec3(guard.mesh->GetBoneMatrixWorld("pelvis")[3]);
						fastest = std::max(fastest, glm::length(pelvis - last) / Time::DeltaTimeF);
						last = pelvis;
					}
					ctx.Wait(0.5f);

					const glm::vec3 stands = guard.mesh->Position;
					const float past = glm::dot(stands - face, direction);
					const float radius = 0.38f;   // a little less than the capsule's
					ctx.Check(fastest < 4.0f, "%s: nothing throws it about while it gets up (%.1f m/s)", label.c_str(), fastest);
					ctx.Check(glm::length(MathHelper::XZ(stands - lay)) < 1.6f, "%s: it stands where it lay (%.2f m away)", label.c_str(), glm::length(MathHelper::XZ(stands - lay)));
					ctx.Check(past < -radius || past > test.depth + radius, "%s: beside the obstacle, not in it (%.2f m past its face, %.2f m deep)", label.c_str(), past, test.depth);
					ctx.Check(std::abs(stands.y - feet.y) < 0.15f, "%s: and on the floor (%.2f m)", label.c_str(), stands.y - feet.y);
					guard.Destroy();
					ctx.Wait(0.1f);
				}
			}
		}

		// Put from the floor straight onto something else, a character stays there: the two bodies' origins do not matter.
		void ChangesGroundInPlace(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);

			CharacterController character;
			character.movementQuality = CharacterControllerMovementQuality::NpcGeneric;
			character.Init(nullptr, floor + glm::vec3(0.0f, 1.0f, 0.0f), 0.35f, 1.8f, 90.0f);
			const auto run = [&](float seconds, const std::function<void()>& watch)
			{
				for (float time = 0.0f; time < seconds; time += Time::DeltaTimeF)
				{
					character.Update(Time::DeltaTimeF);
					ctx.Wait(0.001f);
					watch();
				}
			};
			run(1.0f, [] {});
			ctx.Check(character.standingOnBody.IsInvalid() == false, "it stands on the floor first");

			const glm::vec3 beside = floor + glm::vec3(1.5f, 0.0f, 0.0f);
			SpawnStaticBox(beside + glm::vec3(0.0f, 0.2f, 0.0f), glm::vec3(1.5f, 0.4f, 1.5f));
			character.SetPosition(beside + glm::vec3(0.0f, 0.4f + character.height * 0.5f, 0.0f));
			float away = 0.0f;
			run(1.0f, [&] { away = std::max(away, glm::length(MathHelper::XZ(character.GetPosition() - beside))); });
			ctx.Check(away < 0.1f, "it stays on the box it was put on (%.2f m away at most)", away);
		}

		void RailingTooHigh(Ctx& ctx)
		{
			const BoxScope boxes;
			const PushOutcome outcome = PushAt(ctx, 1.6f, 0.1f, 4.0f, true, 3.0f, true);
			ctx.Check(outcome.falls == 0 || outcome.fall.kind != FallKind::Over, "no fall over a railing above mid-spine");
			ctx.Check(outcome.furthest < 0.0f, "the pelvis stays on the near side (%.2f m)", outcome.furthest);
		}

		void TripOverBox(Ctx& ctx)
		{
			const BoxScope boxes;
			const PushOutcome outcome = PushAt(ctx, 0.4f, 0.3f, 2.0f, false, 2.5f, true);
			ctx.Check(outcome.falls == 1 && outcome.fall.kind == FallKind::Trip, "it trips over the box (%d)", outcome.falls);
		}

		// Where the drawn bones are, in the space of the NPC: x to its right, y up from its feet, z ahead.
		glm::vec3 DrawnBone(const NpcBase& npc, const char* bone)
		{
			const glm::vec3 to = glm::vec3(npc.mesh->GetBoneMatrixWorld(bone)[3]) - npc.mesh->Position;
			return glm::vec3(glm::dot(to, FlatRight(*npc.mesh)), to.y, glm::dot(to, FlatForward(*npc.mesh)));
		}

		// Shot in the belly it folds over it, holds it, and is as it was after some seconds.
		void HoldsTheWound(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);

			const float headBefore = DrawnBone(guard, "head").y;
			const auto handToBelly = [&] { return glm::distance(DrawnBone(guard, "hand_l"), DrawnBone(guard, "spine_01")); };
			const float before = handToBelly();

			ShootSkin(guard, "spine_01", -FlatForward(*guard.mesh), 25.0f);

			float lowest = headBefore, nearest = before, longest = 0.0f;
			for (float time = 0.0f; time < 2.5f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				lowest = std::min(lowest, DrawnBone(guard, "head").y);
				nearest = std::min(nearest, handToBelly());
				if (handToBelly() < 0.3f) longest += Time::DeltaTimeF;
			}
			ctx.Metric("head_down_m", headBefore - lowest);
			ctx.Metric("hand_to_belly_m", nearest);
			ctx.Check(headBefore - lowest > 0.08f, "it folds over the wound (the head comes down %.2f m)", headBefore - lowest);
			ctx.Check(nearest < 0.28f && longest > 0.8f, "its free hand holds it (%.2f m from the spine, before %.2f m, for %.1f s)", nearest, before, longest);

			const bool over = ctx.WaitUntil([&] { return !ReactionOf(ctx, guard).IsActive(); }, 6.0f);
			ctx.Check(over && !guard.mesh->InRagdoll, "and it is over after some seconds, on its feet");
		}

		// Shot in the back it arches first.
		void ArchesFromBehind(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);

			const auto lean = [&] { return DrawnBone(guard, "neck_01").z - DrawnBone(guard, "spine_01").z; };
			const float before = lean();
			ShootSkin(guard, "spine_02", FlatForward(*guard.mesh), 25.0f);

			float back = 0.0f, apart = 0.0f;
			for (float time = 0.0f; time < 0.8f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				back = std::max(back, before - lean());
				apart = std::max(apart, -DrawnBone(guard, "hand_l").x);
			}
			ctx.Metric("arch_back_m", back);
			ctx.Check(back > 0.04f, "it arches (the neck goes %.2f m back over the hips)", back);
			ctx.Check(apart > 0.45f, "with the free arm flung out (%.2f m)", apart);
		}

		// Shot in the shin where it stands, the leg gives way: that foot leaves the ground, the hips drop, it keeps up on the other leg and
		// rests its weight there until the pain is over. No ragdoll.
		void LegHit(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			const ReactiveBody& reaction = ReactionOf(ctx, guard);
			const float height = DrawnBone(guard, "pelvis").y;

			ShootSkin(guard, "calf_l", -FlatForward(*guard.mesh), 25.0f);

			bool lifted = false, fell = false, limped = false;
			float lowest = height, share = 0.0f, over = -1.0f;
			int frames = 0;
			for (float time = 0.0f; time < 10.0f && over < 0.0f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				lifted = lifted || time < 0.3f && reaction.FootPlanted(0) == false;
				fell = fell || guard.IsOnTheGround();
				limped = limped || reaction.Limps();
				lowest = std::min(lowest, DrawnBone(guard, "pelvis").y);
				if (time > 1.0f && time < 4.0f)
				{
					// 0: the hips are over the hurt foot, 1: over the good one.
					const glm::vec3 hurt = DrawnBone(guard, "foot_l"), good = DrawnBone(guard, "foot_r");
					const glm::vec3 between = MathHelper::XZ(good - hurt);
					share += glm::dot(MathHelper::XZ(DrawnBone(guard, "pelvis") - hurt), between) / std::max(0.001f, glm::dot(between, between));
					++frames;
				}
				if (time > 1.0f && reaction.State() == BodyReactionState::Upright)
					over = time;
			}
			share /= static_cast<float>(std::max(1, frames));
			ctx.Metric("hips_dropped_m", height - lowest);
			ctx.Metric("weight_on_good_leg", share);
			ctx.Metric("over_after_s", over);
			ctx.Check(lifted && limped, "the hit foot leaves the ground and the leg is hurt");
			ctx.Check(fell == false, "it keeps on its feet (%s)", fell ? reaction.WhyItFell() : "");
			ctx.Check(height - lowest > 0.04f, "the hips drop (%.2f m)", height - lowest);
			ctx.Check(share > 0.55f, "it stands on the good leg (%.2f of the way over to it)", share);
			ctx.Check(over > 3.0f, "for some seconds, then it is over (%.1f s)", over);
		}

		// Hits in the legs add up when they come one after the other; after a while they are forgotten.
		void BothLegsHit(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			ShootSkin(guard, "calf_l", -FlatForward(*guard.mesh), 25.0f);
			ctx.Wait(1.0f);
			ctx.Check(guard.IsOnTheGround() == false, "one hit does not bring it down");
			ctx.Wait(1.5f);
			for (const char* bone : { "calf_r", "calf_l", "thigh_r" })
			{
				guard.Health = 100.0f;   // it shall fall, not die
				ctx.Check(guard.IsOnTheGround() == false, "nor the next ones, until");
				ShootSkin(guard, bone, -FlatForward(*guard.mesh), 25.0f);
				ctx.Wait(0.3f);
				if (guard.IsOnTheGround()) break;
			}
			ctx.Check(ctx.WaitUntil([&] { return guard.IsOnTheGround(); }, 1.0f), "three in a row do");
		}

		// Shot in the shin on its way, it limps on: slower, but it goes on.
		void LegHitLimps(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			glm::vec3 to, watch;
			bool found = false;
			float yaw = 0.0f;
			for (; yaw < 360.0f && found == false; yaw += 30.0f)
				found = ctx.world.FindClearSpot(floor, 8.0f, yaw, 10.0f, to, 1.5f);
			if (found == false)
				ctx.Abort("no 8 m of open ground to walk along");
			to = Kit::FloorOf(to);
			const glm::vec3 middle = (floor + to) * 0.5f;
			if (ctx.world.FindClearSpot(middle, 6.0f, Kit::Yaw(floor, to) + 90.0f, 45.0f, watch) == false
				&& ctx.world.FindClearSpot(middle, 6.0f, Kit::Yaw(floor, to) - 90.0f, 45.0f, watch) == false)
				ctx.Abort("no place beside the path to watch from");
			ctx.puppet.TeleportTo(Kit::FloorOf(watch));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(watch), middle);

			Kit::SpawnTaskPoint(ctx, "walk_a", floor, "walk_b", 1.0f);
			Kit::SpawnTaskPoint(ctx, "walk_b", to, "walk_a", 1.0f);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, Kit::Yaw(floor, to), "walk_a");
			if (ctx.WaitUntil([&] { return Kit::Flat(guard.Position, floor) > 2.0f; }, 20.0f) == false)
				ctx.Abort("it does not walk");

			const float before = FlatSpeed(guard);
			{
				const GoesOn goesOn(guard);
				ShootSkin(guard, "calf_l", -FlatForward(*guard.mesh), 25.0f);
			}
			bool fell = false;
			ctx.Wait(1.0f);
			const glm::vec3 from = guard.Position;
			for (float time = 0.0f; time < 2.0f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				fell = fell || guard.IsOnTheGround();
			}
			const float limping = Kit::Flat(guard.Position, from) / 2.0f;
			ctx.Metric("walk_mps", before);
			ctx.Metric("limp_mps", limping);
			ctx.Check(fell == false, "it keeps on its feet");
			ctx.Check(limping < before * 0.75f && limping > before * 0.15f, "it limps on (%.2f m/s against %.2f)", limping, before);
		}

		struct AimWatch
		{
			float worst = 0.0f, mean = 0.0f;   // degrees the gun points beside the player
			int swings = 0;                    // how often the head turns round over the hips once the last jolt is over
		};

		// It flinches under several shots, and the gun stays on the player all the same.
		void SteadyAim(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 8.0f, 0.0f, 45.0f, spot) == false)
				ctx.Abort("no open ground 8 m in front of the guard");
			ctx.Wait(2.0f);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);

			// The player keeps looking at him: a guard nobody sees keeps the pose he was last drawn in. He may lower the gun to
			// run to another place: it is up once he has aimed for a while without a break.
			float aimsFor = 0.0f;
			const auto gunIsUp = [&]
			{
				Kit::Aim(ctx, ctx.puppet.Position(), guard.Position);
				aimsFor = guard.weaponPose == WeaponPose::Aimed ? aimsFor + Time::DeltaTimeF : 0.0f;
				return aimsFor > 0.6f;
			};
			if (ctx.WaitUntil(gunIsUp, 20.0f) == false)
				ctx.Abort("the guard does not aim");

			// The way the hand points at him now is what it is held against.
			const auto hand = [&] { return MathHelper::DecomposeMatrix(guard.mesh->GetBoneMatrixWorld("hand_r")); };
			const auto toPlayer = [&](const glm::vec3& from) { return glm::normalize(ctx.puppet.Position() - from); };
			const auto before = hand();
			const glm::vec3 barrel = glm::inverse(before.RotationQuaternion) * toPlayer(before.Position);

			const auto watch = [&](float seconds, int shots)
			{
				AimWatch result;
				int fired = 0, frames = 0;
				float turnedAt = 0.0f, way = 0.0f;
				for (float time = 0.0f; time < seconds; time += Time::DeltaTimeF)
				{
					if (fired < shots && time >= 0.45f * static_cast<float>(fired))
					{
						ShootSkin(guard, "spine_02", -FlatForward(*guard.mesh), 25.0f, 0.05f);
						++fired;
					}
					ctx.Wait(0.001f);
					if (gunIsUp() == false) continue;

					const auto now = hand();
					const float cosine = glm::dot(now.RotationQuaternion * barrel, toPlayer(now.Position));
					const float off = glm::degrees(std::acos(glm::clamp(cosine, -1.0f, 1.0f)));
					result.worst = std::max(result.worst, off);
					result.mean += off;
					++frames;

					// To and fro by more than 1 cm.
					if (shots > 0 && time < 0.45f * static_cast<float>(shots - 1) + 0.45f) continue;
					const float lean = DrawnBone(guard, "head").z - DrawnBone(guard, "pelvis").z;
					if (way == 0.0f) { way = 1.0f; turnedAt = lean; }
					if ((lean - turnedAt) * way > 0.0f) turnedAt = lean;
					else if ((turnedAt - lean) * way > 0.01f) { way = -way; turnedAt = lean; ++result.swings; }
				}
				result.mean /= static_cast<float>(std::max(1, frames));
				return result;
			};

			const AimWatch calm = watch(1.6f, 0);
			AimWatch shot = watch(3.0f, 3);
			if (shot.worst == 0.0f) shot = watch(3.0f, 3);   // he lowered the gun and went off meanwhile

			ctx.Metric("aim_off_calm_deg", calm.mean);
			ctx.Metric("aim_off_calm_worst_deg", calm.worst);
			ctx.Metric("aim_off_shot_deg", shot.mean);
			ctx.Metric("aim_off_shot_worst_deg", shot.worst);
			ctx.Metric("swings_calm", static_cast<float>(calm.swings));
			ctx.Metric("swings_shot", static_cast<float>(shot.swings));
			ctx.Check(shot.worst > 0.0f && shot.worst < calm.worst + 4.0f,
				"the gun stays on the player (%.1f degrees beside him, %.1f at worst; unhurt %.1f and %.1f)", shot.mean, shot.worst, calm.mean, calm.worst);
			ctx.Check(shot.swings <= 3, "it does not swing on after the last one, it gives and straightens up (%d turns)", shot.swings);
		}

		// Shot in the chest while it aims, it holds the wound with the free hand and shoots on with the other.
		void AimsWounded(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 8.0f, 0.0f, 45.0f, spot) == false)
				ctx.Abort("no open ground 8 m in front of the guard");
			ctx.Wait(2.0f);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);
			if (ctx.WaitUntil([&] { return guard.weaponPose == WeaponPose::Aimed; }, 15.0f) == false)
				ctx.Abort("the guard does not aim");
			ctx.Wait(0.5f);

			ShootSkin(guard, "spine_02", -FlatForward(*guard.mesh), 25.0f, 0.08f);

			float held = 0.0f, aimed = 0.0f;
			for (float time = 0.0f; time < 2.5f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				const glm::vec3 chest = DrawnBone(guard, "spine_02");
				if (time < 1.0f || guard.weaponPose != WeaponPose::Aimed) continue;
				aimed += Time::DeltaTimeF;
				if (DrawnBone(guard, "hand_r").z - chest.z > 0.4f && glm::distance(DrawnBone(guard, "hand_l"), chest) < 0.35f)
					held += Time::DeltaTimeF;
			}
			ctx.Metric("aims_while_holding_s", held);
			ctx.Check(held > 0.7f, "it aims with one hand and holds the wound with the other (%.1f of %.1f s of aiming)", held, aimed);
		}

		// How well a guard who shoots at the player goes on with it while he is shot himself.
		struct Fighting
		{
			int shots = 0;
			float staggers = 0.0f;       // s in which he only catches himself
			float aims = 0.0f;           // s
			float limited = 0.0f;        // s in which he can neither run nor crouch
			float off = 0.0f, worst = 0.0f;   // degrees his bullets leave beside where he aimed
			float walked = 0.0f;         // m
			bool fell = false;
			const char* why = "";
		};

		// How often a guard fired, counted from the bullets in the level.
		struct ShotCounter
		{
			const NpcBase& npc;
			std::set<std::string> bullets;

			int Count()
			{
				for (LevelObject* object : Level::Current->LevelObjects)
				{
					const Bullet* bullet = dynamic_cast<Bullet*>(object);
					if (bullet != nullptr && bullet->owner == &npc)
						bullets.insert(bullet->Id);
				}
				return static_cast<int>(bullets.size());
			}
		};

		Fighting FightUnderFire(Ctx& ctx, const glm::vec3& floor, const glm::vec3& spot, const std::vector<const char*>& hits, float gap, float damage, float seconds = 6.0f)
		{
			ctx.world.RemoveNpcs();
			ctx.puppet.Park(floor + Kit::FarAway);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			ctx.Wait(1.0f);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);

			ShotCounter counter{ guard };
			if (ctx.WaitUntil([&] { return counter.Count() >= 1; }, 20.0f) == false)
				ctx.Abort("the guard does not shoot");
			const ReactiveBody& reaction = ReactionOf(ctx, guard);

			// Never the same moment of its step or the same spot twice.
			ctx.Wait(0.02f + RandomHelper::RandomFloat() * 0.8f);
			gap *= 0.85f + 0.3f * RandomHelper::RandomFloat();
			Fighting result;
			size_t fired = 0;
			int before = counter.Count();
			glm::vec3 last = guard.Position;
			for (float time = 0.0f; time < seconds; time += Time::DeltaTimeF)
			{
				while (fired < hits.size() && time >= gap * static_cast<float>(fired))
				{
					if (guard.IsOnTheGround()) break;
					guard.Health = 100.0f;   // what it does is asked here, not when it dies
					ShootSkin(guard, hits[fired], glm::normalize(MathHelper::XZ(guard.Position - ctx.puppet.Position())), damage, (RandomHelper::RandomFloat() - 0.5f) * 0.12f);
					++fired;
				}
				ctx.Wait(0.001f);
				if (guard.IsOnTheGround())
				{
					result.fell = true;
					result.why = reaction.WhyItFell();
					break;
				}
				const int shots = counter.Count();
				if (shots > before)
				{
					const float off = glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(reaction.AimDisturbance().w))));
					result.off += off;
					result.worst = std::max(result.worst, off);
					result.shots += shots - before;
					before = shots;
				}
				result.aims += guard.weaponPose == WeaponPose::Aimed ? Time::DeltaTimeF : 0.0f;
				result.staggers += reaction.Staggers() ? Time::DeltaTimeF : 0.0f;
				result.limited += reaction.IsBalancing() || reaction.Limps() ? Time::DeltaTimeF : 0.0f;
				result.walked += Kit::Flat(guard.Position, last);
				last = guard.Position;
			}
			result.off /= static_cast<float>(std::max(1, result.shots));
			return result;
		}

		struct FightCase
		{
			const char* name;
			std::vector<const char*> hits;
			float gap = 1.0f, damage = 25.0f;   // s, each
			int leastFalls = 0, mostFalls = 0;  // of FightRuns
			float mostStagger = 0.0f;           // s in which it cannot shoot
			float leastLimp = 0.0f, mostLimp = 10.0f;   // s in which it can neither run nor crouch
		};
		constexpr int FightRuns = 10;

		// Of 21 pellets, where a blast from up close leaves them.
		const std::vector<const char*> Blast = { "spine_02", "spine_01", "spine_02", "pelvis", "spine_02", "upperarm_l", "spine_01", "spine_02", "spine_02", "thigh_l",
			"spine_01", "spine_02", "neck_01", "spine_02", "lowerarm_r", "spine_01", "spine_02", "pelvis", "spine_02", "spine_01", "spine_02" };

		const FightCase fightCases[] = {
			{ "unhurt", {} },
			{ "chest", { "spine_02" }, 1.0f, 25.0f, 0, 1, 0.3f, 0.0f, 0.5f },
			{ "chest_x3", { "spine_02", "spine_02", "spine_02" }, 0.45f, 25.0f, 0, 1, 0.8f, 0.0f, 1.0f },
			{ "arm_belly", { "upperarm_l", "spine_01" }, 0.5f, 25.0f, 0, 1, 0.8f, 0.0f, 1.0f },
			{ "burst", { "spine_02", "spine_01", "spine_02", "spine_02", "spine_01", "spine_02", "spine_02", "spine_02" }, 0.1f, 8.0f, 0, 1, 1.5f, 0.0f, 1.8f },
			{ "half_blast", std::vector<const char*>(Blast.begin(), Blast.begin() + 10), 0.0f, 3.1f, 0, 3, 1.0f },
			{ "blast", Blast, 0.0f, 3.1f, 0, 10, 1.5f },
			{ "thigh", { "thigh_l" }, 1.0f, 25.0f, 0, 1, 1.0f, 0.5f, 2.0f },
			{ "calf", { "calf_l" }, 1.0f, 25.0f, 0, 1, 1.0f, 1.3f, 3.5f },
			{ "foot", { "foot_l" }, 1.0f, 25.0f, 0, 1, 1.0f, 4.0f, 6.0f },
			{ "leg_slow_x3", { "calf_l", "calf_l", "calf_l" }, 1.8f, 25.0f, 0, 2, 2.6f },
			{ "leg_x2", { "calf_l", "calf_l" }, 0.45f, 25.0f, 0, 8, 1.6f },
			{ "legs_x2", { "calf_l", "thigh_r" }, 0.45f, 25.0f, 0, 10, 1.6f },
			{ "leg_x3", { "calf_l", "calf_l", "calf_l" }, 0.45f, 25.0f, 8, 10, 1.6f },
		};

		template <int Index>
		void FightsOn(Ctx& ctx)
		{
			const BoxScope boxes;
			const FightCase& item = fightCases[Index];
			const glm::vec3 floor = Kit::Room(ctx);
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 8.0f, 0.0f, 45.0f, spot) == false)
				ctx.Abort("no open ground 8 m in front of the guard");
			Fighting mean;
			int falls = 0;
			constexpr int Runs = FightRuns;
			for (int run = 0; run < Runs; ++run)
			{
				const Fighting one = FightUnderFire(ctx, floor, spot, item.hits, item.gap, item.damage);
				falls += one.fell;
				if (one.fell) mean.why = one.why;
				mean.shots += one.shots;
				mean.staggers += one.staggers / Runs;
				mean.aims += one.aims / Runs;
				mean.limited += one.limited / Runs;
				mean.off += one.off / Runs;
				mean.worst = std::max(mean.worst, one.worst);
				mean.walked += one.walked / Runs;
			}
			const float shots = mean.shots / static_cast<float>(Runs);
			ctx.Info("%-12s falls %d/%d, shots %.1f, staggers %.2f s, aims %.1f s, limited %.1f s, off %.1f (worst %.1f) deg, walked %.1f m  %s", item.name, falls, Runs,
				shots, mean.staggers, mean.aims, mean.limited, mean.off, mean.worst, mean.walked, mean.why);
			ctx.Check(falls >= item.leastFalls && falls <= item.mostFalls, "it falls %d times of %d (%d to %d)", falls, Runs, item.leastFalls, item.mostFalls);
			ctx.Check(mean.staggers <= item.mostStagger + 0.01f, "it is off its feet for %.1f s (at most %.1f)", mean.staggers, item.mostStagger);
			ctx.Check(mean.limited >= item.leastLimp && mean.limited <= item.mostLimp, "it does not run or crouch for %.1f s (%.1f to %.1f)", mean.limited, item.leastLimp, item.mostLimp);
			if (falls == 0)
				ctx.Check(shots >= 5.0f, "and shoots on (%.1f shots in 6 s)", shots);
		}

		template <int... Index>
		void RegisterFights(Scenario& scenario, std::integer_sequence<int, Index...>)
		{
			const ScenarioFn runs[] = { FightsOn<Index>... };
			static std::vector<std::string> names;
			names.reserve(std::size(fightCases));
			for (size_t i = 0; i < std::size(fightCases); ++i)
			{
				names.push_back(std::string("reaction_fight_") + fightCases[i].name);
				scenario.name = names.back().c_str();
				scenario.run = runs[i];
				Register(scenario);
			}
		}

		void AimDisturbed(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 6.0f, 0.0f, 45.0f, spot) == false)
				ctx.Abort("no open ground 6 m in front of the guard");
			ctx.Wait(2.0f);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);

			const bool aiming = ctx.WaitUntil([&] { return guard.weaponPose == WeaponPose::Aimed; }, 15.0f);
			ctx.Check(aiming, "the guard aims at the armed player");
			if (aiming == false) return;

			const ReactiveBody& reaction = ReactionOf(ctx, guard);
			const auto angle = [&] { return glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(reaction.AimDisturbance().w)))); };

			ShootAt(guard, "upperarm_r", -FlatForward(*guard.mesh), 10.0f);

			float early = 0.0f;
			for (float time = 0.0f; time < 0.2f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				early = std::max(early, angle());
			}
			ctx.Wait(1.3f);
			const float late = angle();

			ctx.Metric("aim_disturbance_deg", early);
			ctx.Metric("aim_disturbance_after_deg", late);
			ctx.Check(early > 5.0f, "a hit on the gun arm throws the aim off (%.1f deg)", early);
			ctx.Check(late < 2.0f, "the aim is back after 1.5 s (%.1f deg)", late);
		}

		void NoRunWhileBalancing(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			const ReactiveBody& reaction = ReactionOf(ctx, guard);

			MakeRunTo(guard, guard.Position + FlatRight(*guard.mesh) * 20.0f);
			ctx.Wait(0.2f);
			ctx.Check(guard.*(&NpcAccess::speed) > 4.0f, "it wants to run (%.1f m/s)", guard.*(&NpcAccess::speed));

			guard.PushBody(FlatRight(*guard.mesh) * 1.5f);
			ctx.Wait(0.001f);
			MakeDuck(guard);   // and to duck, but only now: ducked it would fall

			int balancing = 0;
			bool held = true;
			for (float time = 0.0f; time < 3.0f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				if (reaction.IsBalancing() == false)
				{
					if (balancing > 0) break;
					continue;
				}

				if (++balancing > 1)   // from the frame after the push
					held = held && guard.*(&NpcAccess::speed) <= 2.0f && guard.controller->isCrouched == false;
			}

			ctx.Metric("balancing_frames", balancing);
			ctx.Check(balancing > 1 && guard.IsOnTheGround() == false, "a 1.5 m/s push sets it balancing");
			ctx.Check(held, "while it balances it neither runs nor ducks");

			ctx.WaitUntil([&] { return reaction.IsActive() == false; }, 5.0f);
			ctx.Wait(0.1f);
			ctx.Check(guard.*(&NpcAccess::speed) > 4.0f && guard.controller->isCrouched,
				"once it has its balance it does both again (%.2f m/s)", guard.*(&NpcAccess::speed));
		}

		void CrouchedFalls(Ctx& ctx)
		{
			const BoxScope boxes;
			NpcBase& guard = SpawnWatchedGuard(ctx);
			const ReactiveBody& reaction = ReactionOf(ctx, guard);

			MakeDuck(guard);
			ctx.Wait(0.5f);
			guard.PushBody(FlatRight(*guard.mesh) * 1.0f);
			ctx.Wait(0.001f);

			ctx.Check(guard.IsOnTheGround() && reaction.State() == BodyReactionState::Fallen, "a crouched guard pushed off balance falls");
			ctx.Check(reaction.LastFall().kind == FallKind::BalanceLost, "it lost its balance");
		}

		// What one bullet does to a guard who crouches (Run false) or runs.
		struct ShotOnTheGo
		{
			bool fell = false, finite = true, limped = false, simulated = false;
			float before = 0.0f, after = 0.0f;   // m/s, just before the shot and over a second from 0.6 s after it
			float highest = 0.0f;                // m the hips are above where they were
			bool crouched = false;               // when it was hit
			bool settled = false;                // nothing simulated any more at the end
		};

		ShotOnTheGo ShootOnTheGo(Ctx& ctx, bool run, const char* bone)
		{
			ctx.world.RemoveNpcs();
			const glm::vec3 floor = Kit::Room(ctx);
			glm::vec3 to, watch;
			bool found = false;
			for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
				found = ctx.world.FindClearSpot(floor, 12.0f, yaw, 10.0f, to, 1.5f)
					&& ctx.world.FindClearSpot((floor + to) * 0.5f, 6.0f, Kit::Yaw(floor, to) + 90.0f, 60.0f, watch);
			if (found == false)
				ctx.Abort("no 12 m of open ground to run along");
			ctx.puppet.TeleportTo(Kit::FloorOf(watch));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(watch), (floor + to) * 0.5f);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, Kit::Yaw(floor, to));
			ctx.Wait(0.3f);
			if (run)
				MakeRunTo(guard, to);
			else
				MakeDuck(guard);
			if (run && ctx.WaitUntil([&] { return Kit::Flat(guard.Position, floor) > 1.0f; }, 20.0f) == false)
				ctx.Abort("it does not run");

			ShotOnTheGo result;
			bool shot = false;
			float hips = 0.0f, way = 0.0f;
			glm::vec3 last = guard.Position;
			const float at = run ? 0.3f : 1.2f;
			for (float time = 0.0f; time < at + (run ? 1.6f : 5.0f); time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				if (shot == false && time > at)
				{
					result.crouched = guard.controller->isCrouched;
					shot = true;
					result.before = FlatSpeed(guard);
					hips = DrawnBone(guard, "pelvis").y;
					const GoesOn goesOn(guard);
					ShootSkin(guard, bone, -FlatForward(*guard.mesh), 25.0f);
				}
				if (shot == false) continue;
				result.fell = result.fell || guard.IsOnTheGround();
				result.finite = result.finite && AllFinite(*guard.mesh) && PoseFinite(*guard.mesh);
				result.limped = result.limped || ReactionOf(ctx, guard).Limps();
				result.simulated = result.simulated || guard.mesh->HasSimulatedHitboxes();
				if (result.fell == false && time < at + 0.5f)
					result.highest = std::max(result.highest, DrawnBone(guard, "pelvis").y - hips);
				if (time > at + 0.6f)
					way += Kit::Flat(guard.Position, last);
				last = guard.Position;
			}
			result.after = way;
			result.settled = guard.mesh->HasSimulatedHitboxes() == false;
			if (result.fell)
				ctx.Info("%s: %s", bone, ReactionOf(ctx, guard).WhyItFell());
			return result;
		}

		void ShotWhileItRuns(Ctx& ctx)
		{
			const BoxScope boxes;
			const ShotOnTheGo chest = ShootOnTheGo(ctx, true, "spine_02");
			ctx.Metric("run_mps", chest.before);
			ctx.Metric("chest_after_mps", chest.after);
			ctx.Check(chest.before > 2.5f, "it runs (%.1f m/s)", chest.before);
			ctx.Check(chest.simulated == false && chest.finite && chest.fell == false, "a bullet in the chest leaves its legs alone, and it keeps on its feet");
			ctx.Check(chest.after > 0.8f, "and goes on (%.1f m/s)", chest.after);

			const ShotOnTheGo shin = ShootOnTheGo(ctx, true, "calf_l");
			ctx.Metric("shin_after_mps", shin.after);
			ctx.Metric("shin_fell", shin.fell ? 1.0f : 0.0f);
			ctx.Check(shin.finite && (shin.fell || shin.limped && shin.after < chest.before * 0.6f), "one in the shin ends the run: it limps or goes down (%s, %.1f m/s)",
				shin.fell ? "down" : "limps", shin.after);
		}

		void ShotWhileItCrouches(Ctx& ctx)
		{
			const BoxScope boxes;
			for (const char* bone : { "spine_02", "thigh_l" })
			{
				const ShotOnTheGo shot = ShootOnTheGo(ctx, false, bone);
				ctx.Metric(std::string(bone) + "_fell", shot.fell ? 1.0f : 0.0f);
				ctx.Metric(std::string(bone) + "_hips_up_m", shot.highest);
				ctx.Check(shot.crouched, "%s: it crouches", bone);
				ctx.Check(shot.simulated == false && shot.finite, "%s: the kneeling body is only jolted", bone);
				ctx.Check(shot.fell == false && shot.settled, "%s: and one bullet does not tip it over, it is itself again within 5 s", bone);
				ctx.Check(shot.highest < 0.15f, "%s: it does not spring up under the bullet (%.2f m)", bone, shot.highest);
			}
		}

		// Saved in the middle of everything a reaction does, and loaded as the game does it: into an NPC that was only just made.
		void SaveAndLoad(Ctx& ctx)
		{
			const BoxScope boxes;
			struct Moment { const char* name; std::function<void(NpcBase&, const glm::vec3&)> happens; float after; bool down, dead; };
			const Moment moments[] = {
				{ "pain", [](NpcBase& npc, const glm::vec3& way) { ShootSkin(npc, "spine_02", way, 25.0f); }, 0.4f, false, false },
				{ "limp", [](NpcBase& npc, const glm::vec3& way) { ShootSkin(npc, "calf_l", way, 25.0f); }, 0.5f, false, false },
				{ "stagger", [](NpcBase& npc, const glm::vec3& way) { npc.PushBody(way * 2.0f); }, 0.3f, false, false },
				{ "falling", [](NpcBase& npc, const glm::vec3& way) { npc.MakeBodyFall(way, 2.0f); }, 0.25f, true, false },
				{ "lying", [](NpcBase& npc, const glm::vec3& way) { npc.MakeBodyFall(way, 2.0f); }, 1.5f, true, false },
				{ "getting_up", [](NpcBase& npc, const glm::vec3& way) { npc.MakeBodyFall(way, 2.0f); }, -1.0f, true, false },
				{ "dead", [](NpcBase& npc, const glm::vec3& way) { npc.Health = 1.0f; ShootSkin(npc, "spine_02", way, 25.0f); }, 1.0f, true, true },
			};

			for (const Moment& moment : moments)
			{
				ctx.world.RemoveNpcs();
				NpcBase& first = SpawnWatchedGuard(ctx);
				const glm::vec3 floor = Kit::FloorOf(first.Position), way = -FlatForward(*first.mesh);
				moment.happens(first, way);
				if (moment.after > 0.0f)
					ctx.Wait(moment.after);
				else if (ctx.WaitUntil([&] { return first.IsOnTheGround() && first.mesh->InRagdoll; }, 2.0f) == false
					|| ctx.WaitUntil([&] { return first.isStunned() && first.mesh->InRagdoll == false; }, 15.0f) == false)
					ctx.Abort("it does not get up");
				else
					ctx.Wait(0.5f);

				json written;
				first.Serialize(written);
				const std::string file = written.dump();
				const glm::vec3 hips = DrawnBone(first, "pelvis"), stood = first.Position;
				const bool ragdoll = first.mesh->InRagdoll;
				const BodyReactionState before = ReactionOf(ctx, first).State();

				ctx.world.RemoveNpcs();
				NpcBase& loaded = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
				json read = json::parse(file);
				loaded.Deserialize(read);
				ctx.Step();

				const ReactiveBody& reaction = ReactionOf(ctx, loaded);
				const float hipsOff = glm::distance(DrawnBone(loaded, "pelvis"), hips), off = glm::distance(loaded.Position, stood);
				ctx.Info("%-10s was %d, is %d; ragdoll %d, is %d; hips %.2f m off, capsule %.2f m; limps %d", moment.name, static_cast<int>(before), static_cast<int>(reaction.State()),
					ragdoll, loaded.mesh->InRagdoll, hipsOff, off, reaction.Limps());
				ctx.Check(loaded.mesh->InRagdoll == ragdoll && (loaded.*(&NpcAccess::dead)) == moment.dead, "%s: down or up as it was", moment.name);
				ctx.Check((reaction.State() == BodyReactionState::Fallen) == moment.down, "%s: and the reaction knows it", moment.name);
				ctx.Check(off < 0.1f && hipsOff < 0.3f, "%s: in its place (%.2f m, hips %.2f m)", moment.name, off, hipsOff);

				bool finite = true, fell = false;
				const auto well = [&] { finite = finite && AllFinite(*loaded.mesh) && PoseFinite(*loaded.mesh); return true; };
				if (moment.dead)
				{
					for (float time = 0.0f; time < 3.0f && well(); time += Time::DeltaTimeF) ctx.Step();
					ctx.Check(finite && loaded.*(&NpcAccess::dead) && loaded.mesh->InRagdoll, "%s: it stays a dead body", moment.name);
					continue;
				}

				float time = 0.0f;
				for (; time < 12.0f && well() && (time < 0.5f || loaded.isStunned() || reaction.IsActive()); time += Time::DeltaTimeF)
				{
					ctx.Step();
					fell = fell || loaded.mesh->InRagdoll;
				}
				ctx.Check(finite && reaction.State() == BodyReactionState::Upright && loaded.isStunned() == false && loaded.mesh->InRagdoll == false,
					"%s: it stands and is itself again after %.1f s", moment.name, time);
				ctx.Check(moment.down || fell == false, "%s: one that stood does not fall from the load", moment.name);

				loaded.Health = 100.0f;
				ShootSkin(loaded, "calf_l", -FlatForward(*loaded.mesh), 25.0f);
				ctx.Check(ctx.WaitUntil([&] { return reaction.Limps(); }, 0.5f), "%s: and it still reacts to the next bullet", moment.name);
			}
		}

		void FallCancelsMelee(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			NpcBase& guard = Kit::SpawnGuard(ctx, "swordsman", floor, 0.0f, "", "npc_guard_melee");

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 6.0f, 0.0f, 45.0f, spot) == false)
				ctx.Abort("no open ground 6 m in front of the guard");
			ctx.Wait(2.0f);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);

			const bool swinging = ctx.WaitUntil([&] { return guard.*(&NpcAccess::combat) && (guard.*(&NpcAccess::combat))->IsSwinging(); }, 25.0f);
			ctx.Check(swinging, "the swordsman swings at him");
			if (swinging == false) return;

			guard.StartStunnedRagdoll();
			ctx.Wait(0.1f);
			ctx.Check((guard.*(&NpcAccess::combat))->IsSwinging() == false, "going down cancels the blow");
			ctx.Check(ReactionOf(ctx, guard).State() == BodyReactionState::Fallen, "the reaction says it is down");
		}

		// Knocked down once towards its front and once towards its back: it gets up where it lies.
		void GetUpNoSlide(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			ctx.Wait(2.0f);

			Body* pelvisBody = guard.mesh->FindHitboxByName("pelvis");
			if (pelvisBody == nullptr) ctx.Abort("the guard has no pelvis body");
			const auto bone = [&](const char* name) { return glm::vec3(guard.mesh->GetBoneMatrixWorld(name)[3]); };
			const auto pelvisBone = [&] { return bone("pelvis"); };
			// Which way the chest points, from the bones alone (spine and hip line).
			const auto chest = [&] { return glm::normalize(glm::cross(bone("neck_01") - bone("pelvis"), bone("thigh_r") - bone("thigh_l"))); };
			const float chestSign = glm::dot(chest(), FlatForward(*guard.mesh)) > 0.0f ? 1.0f : -1.0f;

			for (const float way : { 1.0f, -1.0f })
			{
				const std::string label = way > 0.0f ? "forward" : "backward";
				const glm::vec3 direction = FlatForward(*guard.mesh) * way;

				guard.StartStunnedRagdoll();
				ctx.Wait(0.001f);
				// Every part gets the speed it would have tipping over about the feet.
				for (const char* name : { "pelvis", "spine_02", "spine_03", "neck_01", "head", "upperarm_l", "upperarm_r",
					"lowerarm_l", "lowerarm_r", "hand_l", "hand_r", "thigh_l", "thigh_r", "calf_l", "calf_r", "foot_l", "foot_r" })
					if (Body* body = guard.mesh->FindHitboxByName(name))
						Physics::SetLinearVelocity(body, direction * 2.5f * (static_cast<float>(FromPhysics(body->GetPosition()).y) - guard.mesh->Position.y));

				glm::vec3 lying = FromPhysics(pelvisBody->GetPosition());
				bool onFront = false;
				float chestUp = 0.0f;
				glm::vec3 spine(0.0f);
				const auto flatSpine = [&] { glm::vec3 v = bone("neck_01") - bone("pelvis"); v.y = 0.0f; return glm::normalize(v); };
				const bool started = ctx.WaitUntil([&]
					{
						if (GetsUp(guard)) return true;
						lying = FromPhysics(pelvisBody->GetPosition());
						onFront = MathHelper::GetUpVector(MathHelper::DecomposeMatrix(guard.mesh->GetBoneMatrixWorld("pelvis")).Rotation).y > 0;
						chestUp = chest().y * chestSign;
						spine = flatSpine();
						return false;
					}, 10.0f);
				ctx.Check(started, "knocked down %s, it starts getting up", label.c_str());
				if (started == false) return;

				const glm::vec3 place = guard.mesh->Position;
				const float firstGap = glm::distance(pelvisBone(), lying);
				ctx.Info("lying %s: pelvis %.2f, knees %.2f %.2f, neck %.2f, feet %.2f %.2f over the ground", label.c_str(), pelvisBone().y - place.y,
					bone("calf_l").y - place.y, bone("calf_r").y - place.y, bone("neck_01").y - place.y, bone("foot_l").y - place.y, bone("foot_r").y - place.y);
				glm::vec3 previous = pelvisBone();
				float moved = 0.0f, highest = 0.0f, step = 0.0f, time = 0.0f, turned = 0.0f;

				while (GetsUp(guard) && time < 10.0f)
				{
					const glm::vec3 pelvis = pelvisBone();
					moved = std::max(moved, glm::distance(guard.mesh->Position, place));
					step = std::max(step, glm::distance(pelvis, previous));
					previous = pelvis;
					if (time < 0.5f)
						turned = glm::degrees(std::acos(glm::clamp(glm::dot(flatSpine(), spine), -1.0f, 1.0f)));
					if (time < 0.2f)
						highest = std::max(highest, pelvis.y - place.y);

					ctx.Wait(0.001f);
					time += Time::DeltaTimeF;
				}
				moved = std::max(moved, glm::distance(guard.mesh->Position, place));

				ctx.Metric((label + "_on_front").c_str(), onFront ? 1.0f : 0.0f);
				ctx.Metric((label + "_chest_up").c_str(), chestUp);
				ctx.Metric((label + "_get_up_s").c_str(), time);
				ctx.Metric((label + "_mesh_moved_m").c_str(), moved);
				ctx.Metric((label + "_first_pelvis_gap_m").c_str(), firstGap);
				ctx.Metric((label + "_early_pelvis_height_m").c_str(), highest);
				ctx.Metric((label + "_largest_pelvis_step_m").c_str(), step);
				ctx.Metric((label + "_turned_in_first_half_s_deg").c_str(), turned);

				ctx.Check(moved < 0.02f, "getting up, the mesh stays where it was put (%.3f m)", moved);
				ctx.Check(firstGap < 0.15f, "the first frame's pelvis is where it lay (%.3f m)", firstGap);
				ctx.Check(highest < 0.3f, "no pop up in the first 0.2 s (pelvis %.3f m over the ground)", highest);
				ctx.Check(ReactionOf(ctx, guard).State() == BodyReactionState::Upright, "up again, the reaction says it stands");

				ctx.Wait(1.0f);
			}
		}
	}

	namespace
	{
		// Thrown on its front (1) or back (-1), and waited for until it starts to get up.
		void KnockDown(Ctx& ctx, NpcBase& guard, float way)
		{
			const glm::vec3 direction = FlatForward(*guard.mesh) * way;
			guard.StartStunnedRagdoll();
			ctx.Wait(0.001f);
			for (Body* body : guard.mesh->hitboxBodies)
				Physics::SetLinearVelocity(body, direction * 2.5f * (static_cast<float>(FromPhysics(body->GetPosition()).y) - guard.mesh->Position.y));
			if (ctx.WaitUntil([&] { return GetsUp(guard); }, 10.0f) == false)
				ctx.Abort("it does not start getting up");
		}

		// The body works itself up with its muscles: a bullet moves it and it goes on, too many put it down again, and something
		// in its way holds it back but not for good.
		void GetUpPhysical(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			ctx.puppet.Hold(Posture::Still);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			guard.Health = 100000.0f;
			ctx.Wait(2.0f);
			const ReactiveBody& reaction = ReactionOf(ctx, guard);
			const auto chest = [&] { return glm::vec3(guard.mesh->GetBoneMatrixWorld("spine_02")[3]); };

			struct Run
			{
				float time = 0.0f, simulated = 0.0f, slip = 0.0f, fastest = 0.0f, slowest = 1.0f;
				bool downAgain = false;
			};
			const auto rise = [&](const std::function<void(float)>& at)
			{
				Run run;
				glm::vec3 last = chest();
				int ticks = 0, simulated = 0;
				while (GetsUp(guard) && run.time < 15.0f)
				{
					at(run.time);
					ctx.Wait(0.001f);
					run.time += Time::DeltaTimeF;
					++ticks;
					simulated += reaction.GettingUp() && guard.mesh->GetHitboxMode("spine_02") == HitboxMode::Powered ? 1 : 0;
					run.fastest = std::max(run.fastest, glm::distance(chest(), last) / Time::DeltaTimeF);
					run.slowest = std::min(run.slowest, reaction.GetUpPace());
					last = chest();
				}
				run.simulated = static_cast<float>(simulated) / static_cast<float>(std::max(1, ticks));
				run.downAgain = guard.mesh->InRagdoll;
				return run;
			};

			for (const float way : { 1.0f, -1.0f })
			{
				const char* label = way > 0.0f ? "from its front" : "from its back";
				KnockDown(ctx, guard, way);
				const Run calm = rise([](float) {});
				ctx.Info("%s: %.1f s, simulated %.0f %%, chest at most %.1f m/s, slowest pace %.2f", label, calm.time, calm.simulated * 100.0f, calm.fastest, calm.slowest);
				ctx.Check(calm.simulated > 0.95f, "%s: the body is simulated all the way up", label);
				ctx.Check(calm.downAgain == false && calm.time < 6.5f, "%s: and stands up without a break (%.1f s)", label, calm.time);
				ctx.Check(reaction.State() == BodyReactionState::Upright && guard.mesh->HasSimulatedHitboxes() == false, "%s: after that nothing is simulated", label);
				ctx.Wait(1.0f);

				// One bullet in the chest, from its side: from ahead the head is in the way, and that knocks it down.
				const glm::vec3 along = FlatRight(*guard.mesh);
				KnockDown(ctx, guard, way);
				bool fired = false;
				glm::vec3 at(0.0f);
				float moved = 0.0f, since = 0.0f;
				const Run hit = rise([&](float time)
					{
						if (fired == false && time > 1.8f)
						{
							fired = true;
							FireAt(ctx, guard, "spine_02", along, 25.0f);
							at = FromPhysics(guard.mesh->FindHitboxByName("spine_02")->GetLinearVelocity());
						}
						else if (fired && since < 0.2f)
						{
							since += Time::DeltaTimeF;
							const glm::vec3 speed = FromPhysics(guard.mesh->FindHitboxByName("spine_02")->GetLinearVelocity());
							moved = std::max(moved, glm::dot(speed - at, along));
						}
					});
				ctx.Info("%s, shot: chest thrown %.2f m/s, %.1f s, slowest pace %.2f", label, moved, hit.time, hit.slowest);
				ctx.Check(moved > 0.15f, "%s: a bullet moves the chest (%.2f m/s)", label, moved);
				ctx.Check(hit.downAgain == false, "%s: and it still gets up", label);
				ctx.Wait(1.0f);

				// Shot in the legs again and again.
				KnockDown(ctx, guard, way);
				int shots = 0;
				const Run many = rise([&](float time)
					{
						if (shots < 4 && time > 2.0f + 0.15f * static_cast<float>(shots))
							FireAt(ctx, guard, shots++ % 2 ? "calf_l" : "thigh_r", FlatForward(*guard.mesh) * -1.0f, 25.0f);
					});
				ctx.Check(many.downAgain, "%s: shot in the legs %d times it goes down again (%s)", label, shots, reaction.WhyItFell());
				const bool again = ctx.WaitUntil([&] { return guard.isStunned() == false; }, 15.0f);
				ctx.Check(again, "%s: and gets up after that", label);
				ctx.Wait(1.0f);
			}

			// A board over its back.
			KnockDown(ctx, guard, 1.0f);
			const glm::vec3 lies = chest();
			SpawnStaticBox(glm::vec3(lies.x, guard.mesh->Position.y + 0.75f, lies.z), glm::vec3(0.8f, 0.1f, 0.8f));
			const Run under = rise([](float) {});
			ctx.Info("under a board: %.1f s, chest at most %.1f m/s, slowest pace %.2f", under.time, under.fastest, under.slowest);
			ctx.Check(under.slowest < 0.6f, "a board over its back holds it up (pace %.2f)", under.slowest);
			ctx.Check(under.time < 12.0f && under.downAgain == false, "but not for good (%.1f s)", under.time);
			ctx.Check(under.fastest < 5.0f, "and it is not thrown (%.1f m/s)", under.fastest);
		}

		// A guard held in place by its task (sitting, smoking) is pushed: the task lets go and the body moves with the push.
		void PushHeldByTask(Ctx& ctx, const char* kind)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			if (ctx.world.SpawnEntity(kind, "spot", floor + glm::vec3(0.0f, 0.1f, 0.0f), 0.0f, { { "duration", "60" } }) == nullptr)
				ctx.Abort("could not spawn the task point");

			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f, "spot");
			const bool held = ctx.WaitUntil([&] { return guard.GetTaskStateRef().HasToLockPosition; }, 30.0f);
			ctx.Check(held, "the %s holds it in place", kind);
			if (held == false) return;
			ctx.Wait(3.0f);

			const glm::vec3 start = guard.Position;
			guard.PushBody(FlatRight(*guard.mesh) * 2.0f);

			float furthest = 0.0f, end = 0.0f;
			for (float time = 0.0f; time < 2.0f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				end = Kit::Flat(start, guard.Position);
				furthest = std::max(furthest, end);
			}

			ctx.Metric("moved_m", furthest);
			ctx.Metric("moved_after_2_s_m", end);
			ctx.Check(furthest > 0.3f, "the push moves it (%.2f m)", furthest);
			ctx.Check(ReactionOf(ctx, guard).State() != BodyReactionState::Fallen, "it keeps its feet");

			const bool back = ctx.WaitUntil([&] { return guard.GetTaskStateRef().HasToLockPosition; }, 30.0f);
			ctx.Check(back, "and it takes its task up again");
		}

		void PushSeated(Ctx& ctx) { PushHeldByTask(ctx, "task_chair"); }
		void PushSmoking(Ctx& ctx) { PushHeldByTask(ctx, "task_smoke"); }

		// The keys of -reaction_debug, pressed as the keyboard presses them, on the guard under the crosshair.
		void DebugKeys(Ctx& ctx)
		{
			ReactionDebugKeys::Register();

			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 4.0f, 0.0f, 180.0f, spot) == false)
				ctx.Abort("no open ground 4 m from the guard to aim from");

			// The harness steps the game without the platform loop, so the event is handed to the input system here.
			const auto send = [](Uint32 type, SDL_Keycode key)
			{
				SDL_Event event = {};
				event.type = type;
				event.key.keysym.sym = key;
				event.key.keysym.scancode = SDL_GetScancodeFromKey(key);
				Input::ReceiveSdlEvent(event);
				Input::UpdateActions();
			};

			const struct { SDL_Keycode key; const char* name; float moves; bool falls; } keys[] = {
				{ SDLK_F8, "F8", 0.2f, false }, { SDLK_F9, "F9", 0.6f, false }, { SDLK_F10, "F10", 0.0f, true },
				{ SDLK_F5, "F5", -1.0f, false } };

			send(SDL_KEYDOWN, SDLK_PAGEDOWN);
			ctx.Wait(0.001f);
			send(SDL_KEYUP, SDLK_PAGEDOWN);
			ctx.Wait(0.1f);
			ctx.Check(std::abs(BodyReaction::Strength - 0.9f) < 0.01f, "Page Down makes reactions weaker (%.2f)", BodyReaction::Strength);
			BodyReaction::Strength = 1.0f;

			for (const auto& press : keys)
			{
				ctx.world.RemoveNpcs();
				NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
				ctx.puppet.TeleportTo(Kit::FloorOf(spot));
				ctx.puppet.Hold(Posture::Still);
				Kit::Aim(ctx, Kit::FloorOf(spot), floor);
				ctx.puppet.GetPlayer()->cameraRotation.x = 0.0f;
				ctx.Wait(1.0f);

				const glm::vec3 start = guard.mesh->Position;
				send(SDL_KEYDOWN, press.key);
				ctx.Wait(0.001f);
				send(SDL_KEYUP, press.key);
				ctx.Wait(1.5f);

				const float moved = glm::length(MathHelper::XZ(guard.mesh->Position - start));
				if (press.falls)
					ctx.Check(guard.IsOnTheGround(), "%s knocks the guard down", press.name);
				else if (press.key == SDLK_F5)
					ctx.Check(guard.GetReaction() != nullptr && guard.GetReaction()->Limps() && !guard.IsOnTheGround(), "%s makes the guard limp", press.name);
				else
					ctx.Check(moved > press.moves && !guard.IsOnTheGround(), "%s pushes the guard (%.2f m)", press.name, moved);
			}
		}
	}

	// ── How a ragdoll moves ──────────────────────────────────────────────────────────────────────────────────────
	namespace
	{
		// One joint angle over time, in degrees.
		struct AngleTrace
		{
			const char* name;
			std::vector<float> angles;

			float Rest() const { return angles.empty() ? 0.0f : angles.back(); }

			float Peak() const
			{
				float peak = 0.0f;
				for (const float angle : angles)
					peak = std::max(peak, std::abs(angle - Rest()));
				return peak;
			}

			// How often, from its largest swing on, it passes its resting angle from more than `band` on one side to more than
			// `band` on the other: a loose joint swings out and comes to rest, a springy one keeps crossing over.
			int Flips(float band = 2.0f) const
			{
				size_t widest = 0;
				for (size_t i = 0; i < angles.size(); i++)
				{
					if (std::abs(angles[i] - Rest()) > std::abs(angles[widest] - Rest()))
						widest = i;
				}

				int side = 0, flips = 0;
				for (size_t i = widest; i < angles.size(); i++)
				{
					const float away = angles[i] - Rest();
					if (std::abs(away) <= band) continue;
					const int now = away > 0.0f ? 1 : -1;
					if (side != 0 && now != side) flips++;
					side = now;
				}
				return flips;
			}

			// The last time it was more than 3 degrees from where it rests, s.
			float SettleTime() const
			{
				for (size_t i = angles.size(); i > 0; i--)
				{
					if (std::abs(angles[i - 1] - Rest()) > 3.0f)
						return i * StepSeconds;
				}
				return 0.0f;
			}

			float Range() const
			{
				if (angles.empty()) return 0.0f;
				const auto [low, high] = std::minmax_element(angles.begin(), angles.end());
				return *high - *low;
			}
		};

		// Where the joint of a hitbox is, from the physics body itself: the bones of a ragdoll nobody sees are not refreshed.
		glm::vec3 BoneAt(SkeletalMesh& mesh, const char* bone)
		{
			return FromPhysics(mesh.FindHitboxByName(bone)->GetPosition());
		}

		// The angle of a segment from straight down, swung towards `forward`.
		float SwingAngle(const glm::vec3& segment, const glm::vec3& forward)
		{
			return glm::degrees(std::atan2(glm::dot(segment, forward), -segment.y));
		}

		float Between(const glm::vec3& a, const glm::vec3& b)
		{
			return glm::degrees(std::acos(glm::clamp(glm::dot(glm::normalize(a), glm::normalize(b)), -1.0f, 1.0f)));
		}

		float Wrapped(float degrees)
		{
			return std::remainder(degrees, 360.0f);
		}

		// Dead, or knocked down the way the game does it (and held down: it must not start getting up while measured).
		void MakeRagdoll(NpcBase& guard, bool dead)
		{
			if (dead)
				guard.Death();
			else
				guard.StartStunnedRagdoll();
		}

		// The guard hangs from its hips and chest, 1.2 m up, and a forearm, a shin and the head are knocked.
		void RagdollHanging(Ctx& ctx, const glm::vec3& floor, const std::string& mode, bool dead, bool corrected)
		{
			ctx.world.RemoveNpcs();
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			ctx.Wait(1.0f);
			SkeletalMesh& mesh = *guard.mesh;
			const glm::vec3 forward = FlatForward(mesh);

			MakeRagdoll(guard, dead);
			mesh.RagdollCorrection.enabled = corrected;
			for (const std::string& name : HitboxNames)
			{
				Body* body = mesh.FindHitboxByName(name);
				if (body == nullptr) ctx.Abort("no hitbox %s", name.c_str());
				const bool held = name == "pelvis" || name == "spine_01" || name == "spine_02";
				if (held)
					Physics::SetMotionType(body, JPH::EMotionType::Kinematic);
				Physics::SetBodyPosition(body, FromPhysics(body->GetPosition()) + glm::vec3(0.0f, 1.2f, 0.0f));
				Physics::SetLinearVelocity(body, glm::vec3(0.0f));
				Physics::SetAngularVelocity(body, glm::vec3(0.0f));
			}

			const auto wait = [&](float seconds, const std::function<void()>& after)
				{
					for (float time = 0.0f; time < seconds - 0.001f; time += Time::DeltaTimeF)
					{
						if (dead == false)
							guard.StartStunnedRagdoll();
						ctx.Wait(0.001f);
						if (after) after();
					}
				};
			wait(3.0f, nullptr);

			const auto kick = [&](const char* name, const glm::vec3& velocity)
				{
					Body* body = mesh.FindHitboxByName(name);
					Physics::Activate(body);
					Physics::SetLinearVelocity(body, velocity);
				};
			kick("lowerarm_r", forward * 4.0f);
			kick("hand_r", forward * 4.0f);
			kick("calf_l", -forward * 3.0f);
			kick("foot_l", -forward * 3.0f);
			kick("head", forward * 2.0f);

			AngleTrace joints[5] = { { "shoulder" }, { "elbow" }, { "hip" }, { "knee" }, { "neck" } };
			float fastest[2] = {}, lastFast[2] = {};   // the forearm and the shin, rad/s
			float time = 0.0f;
			wait(7.0f, [&]
				{
					time += Time::DeltaTimeF;
					const float upperarm = SwingAngle(BoneAt(mesh, "lowerarm_r") - BoneAt(mesh, "upperarm_r"), forward);
					const float thigh = SwingAngle(BoneAt(mesh, "calf_l") - BoneAt(mesh, "thigh_l"), forward);
					joints[0].angles.push_back(upperarm);
					joints[1].angles.push_back(Wrapped(SwingAngle(BoneAt(mesh, "hand_r") - BoneAt(mesh, "lowerarm_r"), forward) - upperarm));
					joints[2].angles.push_back(thigh);
					joints[3].angles.push_back(Wrapped(SwingAngle(BoneAt(mesh, "foot_l") - BoneAt(mesh, "calf_l"), forward) - thigh));
					joints[4].angles.push_back(Wrapped(SwingAngle(BoneAt(mesh, "head") - BoneAt(mesh, "neck_01"), forward) - 180.0f));

					const char* limbs[2] = { "lowerarm_r", "calf_l" };
					for (int i = 0; i < 2; i++)
					{
						const float spin = glm::length(FromPhysics(mesh.FindHitboxByName(limbs[i])->GetAngularVelocity()));
						fastest[i] = std::max(fastest[i], spin);
						if (spin > 1.0f) lastFast[i] = time;
					}
				});

			const std::string label = "hang_" + mode;
			ctx.Metric(label + "_motors_on", mesh.CountJointMotorsOn());
			for (const AngleTrace& joint : joints)
			{
				ctx.Info("%s %s: peak %.1f deg, %d flips, settles in %.2f s, rests at %.1f deg", label.c_str(), joint.name, joint.Peak(),
					joint.Flips(), joint.SettleTime(), joint.Rest());
				ctx.Metric(label + "_" + joint.name + "_peak_deg", joint.Peak());
				ctx.Metric(label + "_" + joint.name + "_flips", joint.Flips());
				ctx.Metric(label + "_" + joint.name + "_settle_s", joint.SettleTime());
				// A leg swings on a long lever from a loose hip: it is allowed one more than the rest.
				const int most = std::string(joint.name) == "hip" ? 3 : 2;
				if (corrected)
					ctx.Check(joint.Flips() <= most, "%s: the %s passes its rest at most %d times (%d)", label.c_str(), joint.name, most, joint.Flips());
			}
			ctx.Info("%s: forearm up to %.1f rad/s, over 1 rad/s until %.2f s; shin up to %.1f rad/s, until %.2f s", label.c_str(),
				fastest[0], lastFast[0], fastest[1], lastFast[1]);
			ctx.Metric(label + "_forearm_spinning_s", lastFast[0]);
			ctx.Metric(label + "_shin_spinning_s", lastFast[1]);
		}

		// The standing guard goes down backwards: how much its joints give, and how long until it lies still.
		void RagdollFalling(Ctx& ctx, const glm::vec3& floor, const std::string& mode, bool dead)
		{
			ctx.world.RemoveNpcs();
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			ctx.Wait(1.0f);
			SkeletalMesh& mesh = *guard.mesh;
			const glm::vec3 forward = FlatForward(mesh);

			MakeRagdoll(guard, dead);
			for (const char* name : { "spine_01", "spine_02", "neck_01", "head", "upperarm_l", "upperarm_r" })
				if (Body* body = mesh.FindHitboxByName(name))
				{
					Physics::Activate(body);
					Physics::SetLinearVelocity(body, -forward * 2.0f);
				}

			AngleTrace joints[4] = { { "knee" }, { "elbow" }, { "hip" }, { "neck" } };
			const glm::vec3 start = BoneAt(mesh, "pelvis");
			const float ground = Physics::LineTrace(start, start - glm::vec3(0.0f, 2.0f, 0.0f), BodyType::World).position.y;
			float down = -1.0f, moving = 0.0f;   // s: when the pelvis reached the floor, and the last time a body moved
			float still = 0.0f, spin = 0.0f;
			int lateSteps = 0;
			float slideEnd = -1.0f;   // s: the last time a knee was being brought down
			glm::vec3 landed(0.0f);   // where the pelvis came to lie
			bool hasLanded = false;
			for (float time = 0.0f; time < 6.0f; time += Time::DeltaTimeF)
			{
				if (dead == false)
					guard.StartStunnedRagdoll();
				ctx.Wait(0.001f);

				const auto segment = [&](const char* from, const char* to) { return BoneAt(mesh, to) - BoneAt(mesh, from); };
				joints[0].angles.push_back(Between(segment("thigh_r", "calf_r"), segment("calf_r", "foot_r")));
				joints[1].angles.push_back(Between(segment("upperarm_r", "lowerarm_r"), segment("lowerarm_r", "hand_r")));
				joints[2].angles.push_back(Between(segment("neck_01", "pelvis"), segment("thigh_r", "calf_r")));
				joints[3].angles.push_back(Between(segment("pelvis", "neck_01"), segment("neck_01", "head")));

				if (mesh.RaisedKneeSlidePending())
					slideEnd = time;
				if (down < 0.0f && FromPhysics(mesh.FindHitboxByName("pelvis")->GetPosition()).y - ground < 0.25f)
					down = time;
				if (!hasLanded && down >= 0.0f && mesh.FindHitboxByName("pelvis")->GetLinearVelocity().Length() < 0.5f)
				{
					landed = BoneAt(mesh, "pelvis");
					hasLanded = true;
				}
				for (Body* body : mesh.hitboxBodies)
				{
					const float linear = body->GetLinearVelocity().Length(), angular = body->GetAngularVelocity().Length();
					if (body->IsActive() && linear >= 0.1f)
						moving = time;
					if (body->IsActive() && (linear > 0.15f || angular > 1.0f))
						still = time;
					if (time > 2.0f && body->IsActive())
						spin += angular;
				}
				if (time > 2.0f) lateSteps++;
			}

			const std::string label = "fall_" + mode;
			ctx.Metric(label + "_motors_on", mesh.CountJointMotorsOn());
			ctx.Metric(label + "_still_after_s", still);
			ctx.Metric(label + "_pelvis_on_floor_s", down);
			ctx.Metric(label + "_moving_after_floor_s", moving - down);
			const float slideAfterFloor = slideEnd < 0.0f ? 0.0f : slideEnd - down;
			ctx.Metric(label + "_knee_slide_over_after_floor_s", slideAfterFloor);
			ctx.Info("%s: the last knee slide is over %.2f s after the pelvis lands", label.c_str(), slideAfterFloor);
			const float knees = std::max(BoneAt(mesh, "calf_l").y, BoneAt(mesh, "calf_r").y) - ground;
			ctx.Metric(label + "_higher_knee_at_rest_m", knees);
			const glm::vec3 moved = BoneAt(mesh, "pelvis") - landed;
			const float slid = hasLanded ? glm::length(glm::vec2(moved.x, moved.z)) : -1.0f;
			ctx.Metric(label + "_pelvis_slid_m", slid);
			ctx.Info("%s: pelvis on the floor after %.2f s, every body under 0.1 m/s %.2f s later; higher knee %.2f m up, pelvis moved %.2f m after landing",
				label.c_str(), down, moving - down, knees, slid);
			ctx.Check(down >= 0.0f && moving - down <= 2.3f, "%s: it lies still within 2.3 s of reaching the floor (%.2f s)", label.c_str(), moving - down);
			ctx.Check(knees < 0.25f, "%s: no knee stays up (%.2f m)", label.c_str(), knees);
			ctx.Info("%s: lies still after %.2f s; %.2f rad/s per body on average after 2 s", label.c_str(), still,
				lateSteps > 0 ? spin / (lateSteps * static_cast<float>(mesh.hitboxBodies.size())) : 0.0f);
			for (const AngleTrace& joint : joints)
			{
				ctx.Info("%s %s: moves through %.1f deg, %d flips, settles in %.2f s", label.c_str(), joint.name, joint.Range(),
					joint.Flips(3.0f), joint.SettleTime());
				ctx.Metric(label + "_" + joint.name + "_range_deg", joint.Range());
				ctx.Metric(label + "_" + joint.name + "_flips", joint.Flips(3.0f));
				ctx.Metric(label + "_" + joint.name + "_settle_s", joint.SettleTime());
				// A part that hits the floor bounces off it; springs would show as more crossings than that gives.
				ctx.Check(joint.Flips(3.0f) <= 2, "%s: the %s does not keep swinging (%d crossings)", label.c_str(), joint.name, joint.Flips(3.0f));
			}
			ctx.Check(still < 4.0f, "%s: it comes to rest (%.2f s)", label.c_str(), still);
		}

		void RagdollFeel(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			RagdollHanging(ctx, floor, "dead", true, true);
			RagdollHanging(ctx, floor, "knockdown", false, true);
			RagdollHanging(ctx, floor, "dead_uncorrected", true, false);
			RagdollFalling(ctx, floor, "dead", true);
			RagdollFalling(ctx, floor, "knockdown", false);
		}

		// ── How fast a body that goes limp reaches the floor ─────────────────────────────────────────────────────

		struct Drop
		{
			float below = -1.0f;   // s from the hit until the pelvis is under 0.35 m
			float stall = 0.0f;    // s the pose stayed as it was (every joint within 3 degrees) with the pelvis over 0.4 m
			float rest = 0.0f;     // m of the pelvis over the floor at the end
			float knees = 0.0f;    // m of the higher knee over the floor at the end
			float slid = -1.0f;    // m the pelvis moved along the floor after it came to lie
		};

		// Watches the 1.9 s after `hit`, which is before a knocked down guard starts to get up. A knee still on its way down
		// then is looked at once its slide is over, with the guard held down for it.
		Drop WatchDrop(Ctx& ctx, NpcBase& guard, const std::function<void()>& hit)
		{
			SkeletalMesh& mesh = *guard.mesh;
			const glm::vec3 start = BoneAt(mesh, "pelvis");
			const auto ground = Physics::LineTrace(start, start - glm::vec3(0.0f, 2.0f, 0.0f), BodyType::World);
			ctx.Check(ground.hasHit, "there is a floor under the guard");

			hit();

			Drop drop;
			std::vector<float> heights;
			std::vector<std::vector<glm::quat>> poses;
			std::string curve;
			glm::vec3 landed(0.0f);
			bool hasLanded = false;
			const int steps = static_cast<int>(std::lround(1.9f / StepSeconds));
			const int sample = std::max(1, static_cast<int>(std::lround(0.1f / StepSeconds)));
			for (int step = 0; step < steps; step++)
			{
				ctx.Wait(0.001f);
				heights.push_back(BoneAt(mesh, "pelvis").y - ground.position.y);
				if (!hasLanded && heights.back() < 0.25f && mesh.FindHitboxByName("pelvis")->GetLinearVelocity().Length() < 0.5f)
				{
					landed = BoneAt(mesh, "pelvis");
					hasLanded = true;
				}
				if (drop.below < 0.0f && heights.back() < 0.35f)
					drop.below = (step + 1) * StepSeconds;
				if (step % sample == sample - 1)
				{
					char text[32];
					snprintf(text, sizeof(text), " %.2f/%.2f", heights.back(), BoneAt(mesh, "head").y - ground.position.y);
					curve += text;
				}

				poses.emplace_back();
				for (const std::string& name : HitboxNames)
				{
					auto* constraint = mesh.GetConstraintByHitboxName(name);
					if (constraint == nullptr || constraint->GetSubType() != JPH::EConstraintSubType::SwingTwist) continue;
					const JPH::Quat q = static_cast<JPH::SwingTwistConstraint*>(constraint)->GetRotationInConstraintSpace();
					poses.back().push_back(glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()));
				}
			}
			ctx.Info("pelvis/head over the floor every 0.1 s:%s", curve.c_str());
			drop.rest = heights.back();
			float extra = 0.0f;
			for (; extra < 2.0f && mesh.RaisedKneeSlidePending(); extra += Time::DeltaTimeF)
			{
				guard.StartStunnedRagdoll();
				ctx.Wait(0.001f);
			}
			ctx.Info("knee slide over %.2f s after the %.1f s watched", extra, 1.9f);
			drop.knees = std::max(BoneAt(mesh, "calf_l").y, BoneAt(mesh, "calf_r").y) - ground.position.y;
			const glm::vec3 moved = BoneAt(mesh, "pelvis") - landed;
			if (hasLanded)
				drop.slid = glm::length(glm::vec2(moved.x, moved.z));

			const float closest = std::cos(glm::radians(3.0f) * 0.5f);
			for (size_t first = 0; first < poses.size(); first++)
			{
				size_t last = first;
				bool same = heights[first] > 0.4f;
				while (same && last + 1 < poses.size() && heights[last + 1] > 0.4f)
				{
					for (size_t joint = 0; joint < poses[first].size(); joint++)
						same = same && std::abs(glm::dot(poses[first][joint], poses[last + 1][joint])) > closest;
					if (same)
						last++;
				}
				drop.stall = std::max(drop.stall, (last - first) * StepSeconds);
			}
			return drop;
		}

		void KnockdownDrop(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 4.0f, 0.0f, 180.0f, spot) == false)
				ctx.Abort("no open ground 4 m from the guard to watch it from");

			const struct { const char* name; int way; } list[] = { { "calf_1", 0 }, { "calf_2", 0 }, { "calf_3", 0 },
				{ "fall_dead", 1 }, { "fall_knockdown", 2 }, { "fall_forward_slow", 3 }, { "fall_forward", 4 }, { "fall_forward_fast", 5 } };
			for (const auto& item : list)
			{
				ctx.world.RemoveNpcs();
				NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
				// Watched, as a knockdown is in play: an unseen guard's body is refreshed only now and then.
				ctx.puppet.TeleportTo(Kit::FloorOf(spot));
				ctx.puppet.Hold(Posture::Still);
				Kit::Aim(ctx, Kit::FloorOf(spot), floor);
				ctx.Wait(1.0f);
				ctx.Check(guard.mesh->WasRended, "the camera sees the guard");
				const glm::vec3 forward = FlatForward(*guard.mesh);

				const Drop drop = WatchDrop(ctx, guard, [&]
					{
						if (item.way == 0)
						{
							MakeRagdoll(guard, false);
							ShootAt(guard, "calf_r", -forward, 10.0f);   // shot from in front as it goes down
							return;
						}
						MakeRagdoll(guard, item.way == 1);
						if (item.way >= 3)
						{
							// Onto the face, a frame after giving way: every part at the speed it would have tipping over
							// about the feet.
							ctx.Wait(0.001f);
							const float speed = item.way == 3 ? 2.2f : item.way == 4 ? 2.5f : 2.8f;
							for (const std::string& name : HitboxNames)
								if (Body* body = guard.mesh->FindHitboxByName(name))
								{
									Physics::Activate(body);
									Physics::SetLinearVelocity(body, forward * speed * (static_cast<float>(FromPhysics(body->GetPosition()).y) - guard.mesh->Position.y));
								}
							return;
						}
						for (const char* name : { "spine_01", "spine_02", "neck_01", "head", "upperarm_l", "upperarm_r" })
							if (Body* body = guard.mesh->FindHitboxByName(name))
							{
								Physics::Activate(body);
								Physics::SetLinearVelocity(body, -forward * 2.0f);
							}
					});

				const std::string name = item.name;
				ctx.Metric(name + "_pelvis_below_035_s", drop.below);
				ctx.Metric(name + "_stall_s", drop.stall);
				ctx.Metric(name + "_pelvis_at_rest_m", drop.rest);
				ctx.Metric(name + "_higher_knee_at_rest_m", drop.knees);
				ctx.Metric(name + "_pelvis_slid_m", drop.slid);
				ctx.Info("%s: higher knee %.2f m up at the end, pelvis moved %.2f m after landing", item.name, drop.knees, drop.slid);
				ctx.Check(drop.knees < 0.25f, "%s: no knee stays up (%.2f m)", item.name, drop.knees);
				ctx.Info("%s: pelvis under 0.35 m after %.2f s, longest unchanged pose over 0.4 m %.2f s", item.name, drop.below, drop.stall);
				ctx.Check(drop.below >= 0.0f && drop.below <= 0.8f, "%s: the pelvis is under 0.35 m within 0.8 s (%.2f s)", item.name, drop.below);
				ctx.Check(drop.stall <= 0.25f, "%s: it does not hang in one pose on the way down (%.2f s)", item.name, drop.stall);
				// A knee that cannot fold far enough leaves the hips in the air, propped on the planted feet.
				ctx.Check(drop.rest < 0.25f, "%s: the hips come to lie on the floor (%.2f m)", item.name, drop.rest);
			}

			// Unseen, the guard's bodies are placed only now and then, and what they moved with at the last placement is
			// old news. Neither may throw him down when he is knocked over - whether his bodies were last placed long ago
			// or are being placed in that very frame, with the move of seconds to make.
			for (int attempt = 0; attempt < 8; attempt++)
			{
				const bool shot = attempt % 2 == 0;
				const bool placed = attempt % 4 >= 2;
				const std::string name = std::string(shot ? "unseen_calf" : "unseen_fall") + (placed ? "_placed" : "")
					+ (attempt >= 4 ? "_late" : "");

				ctx.world.RemoveNpcs();
				ctx.puppet.Park(floor + glm::vec3(300.0f, 100.0f, 300.0f));
				NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
				ctx.Wait(attempt >= 4 ? 2.8f : 1.0f);
				ctx.Check(guard.mesh->WasRended == false, "%s: the camera does not see the guard", name.c_str());

				Body* pelvis = guard.mesh->FindHitboxByName("pelvis");
				if (placed)
					guard.mesh->UpdateHitboxes();
				MakeRagdoll(guard, false);
				if (shot)
					ShootAt(guard, "calf_r", -FlatForward(*guard.mesh), 10.0f);
				// From where the ragdoll starts: bodies last placed long ago are first put where the guard is.
				float height = FromPhysics(pelvis->GetPosition()).y;

				float over = -100.0f;   // m/s of downward speed beyond what falling freely gives
				for (int step = 0; step < static_cast<int>(std::lround(0.2f / StepSeconds)); step++)
				{
					ctx.Wait(0.001f);
					const float now = FromPhysics(pelvis->GetPosition()).y;
					over = std::max(over, (height - now) / StepSeconds - 9.81f * (step + 1) * StepSeconds);
					height = now;
				}

				ctx.Metric(name + "_over_free_fall_mps", over);
				ctx.Check(over <= 1.0f, "%s: the pelvis comes down no faster than falling plus 1 m/s (%.2f m/s over)", name.c_str(), over);
			}

			// An unseen guard that has moved since his bodies were last placed falls where he is now, not where they are.
			{
				ctx.world.RemoveNpcs();
				ctx.puppet.Park(floor + glm::vec3(300.0f, 100.0f, 300.0f));
				NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
				ctx.Wait(2.8f);
				Body* pelvis = guard.mesh->FindHitboxByName("pelvis");
				const float before = FromPhysics(pelvis->GetPosition()).x;
				guard.mesh->Position.x += 1.0f;
				MakeRagdoll(guard, false);
				const float moved = FromPhysics(pelvis->GetPosition()).x - before;
				ctx.Metric("unseen_moved_bodies_m", moved);
				ctx.Check(std::abs(moved - 1.0f) < 0.2f, "unseen_moved: the ragdoll starts where the guard is (bodies moved %.2f of 1 m)", moved);
			}
		}
	}

	void RegisterReactionScenarios()
	{
		Scenario scenario;
		scenario.tier = "reaction";
		scenario.timeLimit = 60.0f;

		const struct { const char* name; ScenarioFn run; } list[] = {
			{ "reaction_smoke", Smoke },
			{ "reaction_rig_bodies", RigBodies },
			{ "reaction_ragdoll_rest", RagdollRest },
			{ "reaction_hit_new_bones", HitNewBones },
			{ "reaction_pose_math", PoseMath },
			{ "reaction_ragdoll_wall_stretch", RagdollWallStretch },
			{ "reaction_ragdoll_wall_stretch_off", RagdollWallStretchOff },
			{ "reaction_ragdoll_impulse_storm", RagdollImpulseStorm },
			{ "reaction_ragdoll_bullet_hand", RagdollBulletHand },
			{ "reaction_powered_arm", PoweredArmStanding },
			{ "reaction_powered_arm_walking", PoweredArmWalking },
			{ "reaction_body_hit", BodyHit },
			{ "reaction_body_aim_disturbed", BodyAimDisturbed },
			{ "reaction_body_push_recovers", BodyPushRecovers },
			{ "reaction_body_shot_then_push_falls", BodyShotThenPushFalls },
			{ "reaction_body_crouched_falls", BodyCrouchedFalls },
			{ "reaction_body_railing_over", BodyRailingOver },
			{ "reaction_body_railing_too_high", BodyRailingTooHigh },
			{ "reaction_body_trip", BodyTrip },
			{ "reaction_body_push_mid_stumble", PushMidStumble },
			{ "reaction_bullet_shove", BulletShove },
			{ "reaction_stumble_straight", StumbleDirections<0> },
			{ "reaction_stumble_diagonal", StumbleDirections<45> },
			{ "reaction_level_geometry", LevelGeometry },
			{ "reaction_ragdoll_tunnel", RagdollTunnel },
			{ "reaction_ragdoll_tunnel_off", RagdollTunnelOff },
			{ "reaction_ragdoll_tunnel_hand", RagdollTunnelHand },
			{ "reaction_ragdoll_tunnel_hand_off", RagdollTunnelHandOff },
			{ "reaction_light_hit_keeps_walking", LightHitKeepsWalking },
			{ "reaction_push_alone_recovers", PushAloneRecovers },
			{ "reaction_shot_then_push_falls", ShotThenPushFalls },
			{ "reaction_push_into_railing_over", PushIntoRailingOver },
			{ "reaction_railing_too_high", RailingTooHigh },
			{ "reaction_goes_over_obstacles", GoesOverObstacles },
			{ "reaction_goes_over_askew_and_sideways", GoesOverAskewAndSideways },
			{ "reaction_gets_up_beside_obstacles", GetsUpBesideObstacles },
			{ "reaction_changes_ground_in_place", ChangesGroundInPlace },
			{ "reaction_trip", TripOverBox },
			{ "reaction_aim_disturbed", AimDisturbed },
			{ "reaction_holds_the_wound", HoldsTheWound },
			{ "reaction_arches_from_behind", ArchesFromBehind },
			{ "reaction_leg_hit", LegHit },
			{ "reaction_leg_hit_limps", LegHitLimps },
			{ "reaction_both_legs_hit", BothLegsHit },
			{ "reaction_aims_wounded", AimsWounded },
			{ "reaction_steady_aim", SteadyAim },
			{ "reaction_no_run_while_balancing", NoRunWhileBalancing },
			{ "reaction_crouched_falls", CrouchedFalls },
			{ "reaction_shot_while_it_runs", ShotWhileItRuns },
			{ "reaction_shot_while_it_crouches", ShotWhileItCrouches },
			{ "reaction_save_and_load", SaveAndLoad },
			{ "reaction_fall_cancels_melee", FallCancelsMelee },
			{ "reaction_getup_no_slide", GetUpNoSlide },
			{ "reaction_getup_physical", GetUpPhysical },
			{ "reaction_ragdoll_feel", RagdollFeel },
			{ "reaction_push_seated", PushSeated },
			{ "reaction_push_smoking", PushSmoking },
			{ "reaction_debug_keys", DebugKeys },
			{ "reaction_knockdown_drop", KnockdownDrop }
		};

		scenario.timeLimit = 100.0f;   // the longest get up many times
		for (const auto& item : list)
		{
			scenario.name = item.name;
			scenario.run = item.run;
			Register(scenario);
		}
		scenario.timeLimit = 240.0f;   // each is fought several times
		RegisterFights(scenario, std::make_integer_sequence<int, static_cast<int>(std::size(fightCases))>());
	}

	// ── Look captures (-reaction_look) ───────────────────────────────────────────────────────────────────────────
	//
	//   StealthAction.exe -no_map -reaction_look <case>[,<case>]|all [-reaction_look_dir D:/BodyReactionLook]
	//
	// Run with a window. Each case puts a fixed camera beside a guard, stages one reaction and saves 15 pictures a second to
	// <dir>/<case>/frame_####.png, with info.txt saying at which picture the reaction starts. The drawn pose is checked on
	// every step while it films, and what looks broken (a jump, a part under the ground) is reported.
	namespace
	{
		// The test boxes are physics only: a filmed case shows them with a mesh of the same size.
		class LookBox : public Entity
		{
		public:
			glm::vec3 size = glm::vec3(1.0f);
			StaticMesh* mesh = nullptr;

			void LoadAssets() override
			{
				mesh = new StaticMesh(this);
				Drawables.push_back(mesh);
				mesh->LoadFromFile("GameData/models/cube.obj");
				mesh->Position = Position;
				mesh->Scale = size;
			}
		};

		void SpawnLookBox(const glm::vec3& centre, const glm::vec3& size)
		{
			SpawnStaticBox(centre, size);

			LookBox* box = new LookBox();
			box->Position = centre;
			box->size = size;
			Level::Current->AddEntity(box);
			box->LoadAssetsIfNeeded();
			box->Start();
		}

		std::string LookRoot()
		{
			const auto& arguments = EngineMain::MainInstance->Arguments;
			const auto found = arguments.find("reaction_look_dir");
			const std::string root = found != arguments.end() && found->second.empty() == false ? found->second[0] : "SaveData/reaction_look";
			return root + "/";
		}

		std::string LookCaseName(const Ctx& ctx)
		{
			return std::string(ctx.scenarioName).substr(5);   // without "look_"
		}

		// Follows the drawn pose of a filmed guard and keeps what may be broken in it.
		struct PoseWatch
		{
			struct Track
			{
				const char* bone;
				glm::vec3 last = glm::vec3(0.0f);
				glm::vec3 before = glm::vec3(0.0f);
				int count = 0;
			};

			// The largest of one number over the film, and where it happened.
			struct Worst
			{
				float value = 0.0f;
				int frame = 0;
				const char* bone = "";

				void Take(float candidate, int atFrame, const char* atBone)
				{
					if (candidate <= value) return;
					value = candidate;
					frame = atFrame;
					bone = atBone;
				}
			};

			Track tracks[7] = { { "pelvis" }, { "head" }, { "hand_l" }, { "hand_r" }, { "foot_l" }, { "foot_r" }, { "spine_02" } };
			float time = 0.0f;
			Worst step[2], jerk[2];   // 0 on its feet, 1 falling, lying or getting up
			Worst under;              // m below the ground
			float farthest = 0.0f, highest = 0.0f;
			glm::vec3 start = glm::vec3(0.0f);
			bool started = false;
			bool finite = true;
			int pops = 0;
			std::string positions = "time,yaw,frame,down,clip_weight,lock_l,lock_r,capsule_x,capsule_z,bone,x,y,z\n";

			void Sample(Ctx& ctx, NpcBase& guard)
			{
				SkeletalMesh& mesh = *guard.mesh;
				const ReactiveBody* reaction = guard.GetReaction();
				const int down = mesh.InRagdoll || GetsUp(guard)
					|| (reaction != nullptr && reaction->State() == BodyReactionState::Fallen) ? 1 : 0;
				const int frame = std::max(0, Film::Frames() - 1);

				finite = finite && AllFinite(mesh);
				time += Time::DeltaTimeF;

				for (Track& track : tracks)
				{
					const glm::vec3 position = glm::vec3(mesh.GetBoneMatrixWorld(track.bone)[3]);
					if (std::isfinite(position.x + position.y + position.z) == false)
					{
						finite = false;
						continue;
					}

					if (started == false && track.bone == tracks[0].bone)
					{
						start = position;
						started = true;
					}

					if (track.count >= 1)
						step[down].Take(glm::distance(position, track.last), frame, track.bone);
					if (track.count >= 2)
					{
						const float change = glm::length(position - track.last * 2.0f + track.before);
						jerk[down].Take(change, frame, track.bone);
						if (change > 0.1f && ++pops <= 12)
							ctx.Info("jump: %s changes speed by %.2f m in one step at frame %d%s", track.bone, change, frame, down ? " (down)" : "");
					}
					char row[192];
					snprintf(row, sizeof(row), "%.5f,%.2f,%d,%d,%.2f,%.2f,%.2f,%.5f,%.5f,%s,%.5f,%.5f,%.5f\n", time, mesh.Rotation.y, frame, down,
						reaction != nullptr && reaction->IsBalancing() ? 1.0f : 0.0f, reaction != nullptr && reaction->FootPlanted(0) ? 1.0f : 0.0f,
						reaction != nullptr && reaction->FootPlanted(1) ? 1.0f : 0.0f, guard.Position.x, guard.Position.z, track.bone,
						position.x, position.y, position.z);
					positions += row;

					track.before = track.last;
					track.last = position;
					track.count++;

					const auto ground = Physics::LineTrace(position + glm::vec3(0.0f, 0.4f, 0.0f), position - glm::vec3(0.0f, 1.0f, 0.0f), BodyType::World);
					if (ground.hasHit)
						under.Take(ground.position.y - position.y, frame, track.bone);

					if (track.bone == tracks[0].bone)
					{
						farthest = std::max(farthest, glm::length(MathHelper::XZ(position - start)));
						highest = std::max(highest, position.y - start.y);
					}
				}
			}

			void Report(Ctx& ctx) const
			{
				const char* state[2] = { "up", "down" };
				for (int i = 0; i < 2; i++)
				{
					ctx.Metric(std::string("largest_step_m_") + state[i], step[i].value);
					ctx.Metric(std::string("largest_speed_change_m_") + state[i], jerk[i].value);
					ctx.Info("%s: largest step %.3f m (%s, frame %d), largest speed change %.3f m (%s, frame %d)", state[i],
						step[i].value, step[i].bone, step[i].frame, jerk[i].value, jerk[i].bone, jerk[i].frame);
				}
				ctx.Metric("deepest_under_ground_m", under.value);
				ctx.Metric("pelvis_farthest_m", farthest);
				ctx.Metric("speed_jumps_over_10_cm", pops);
				ctx.Info("deepest under the ground %.3f m (%s, frame %d)", under.value, under.bone, under.frame);

				ctx.Check(finite, "every bone and body stays finite");
				ctx.Check(under.value < 0.03f, "no tracked part goes under the ground (%.3f m, %s, frame %d)", under.value, under.bone, under.frame);
				ctx.Check(farthest < 6.0f && highest < 1.0f, "the body does not fly off (%.2f m away, %.2f m up)", farthest, highest);
			}
		};

		// Where the film camera stands: `distance` to one side of `target` along `side`, on whichever side sees it.
		glm::vec3 LookEye(Ctx& ctx, const glm::vec3& target, const glm::vec3& side, float distance, float height)
		{
			for (const float sign : { 1.0f, -1.0f })
			{
				const glm::vec3 eye = target + side * (sign * distance) + glm::vec3(0.0f, height, 0.0f);
				if (Physics::LineTrace(target, eye, BodyType::World).hasHit == false)
					return eye;
			}
			ctx.Abort("no clear place for the camera");
			return target;
		}

		// Films the guard from `eye`: half a second before `stimulus`, then until it stands again and has been quiet for 0.6 s,
		// `seconds` at the most. `frame` runs after every step with the time since the stimulus.
		void FilmLook(Ctx& ctx, NpcBase& guard, const glm::vec3& eye, const glm::vec3& target, float seconds,
			const std::function<void()>& stimulus, const std::function<void(float)>& frame = nullptr)
		{
			const std::string directory = LookRoot() + LookCaseName(ctx);
			if (Player::Instance != nullptr)
				Player::Instance->Hud.SetVisible(false);

			PoseWatch watch;
			Film::Start(directory, eye, target);
			for (float time = 0.0f; time < 0.5f; time += Time::DeltaTimeF)
			{
				ctx.Wait(0.001f);
				watch.Sample(ctx, guard);
			}

			const int stimulusFrame = Film::Frames();
			stimulus();

			bool reacted = false, fell = false;
			int steps = 0;
			float quiet = 0.0f, down = 0.0f;
			const auto hips = [&]() { return MathHelper::XZ(glm::vec3(guard.mesh->GetBoneMatrixWorld("pelvis")[3])); };
			const glm::vec3 start = hips();
			glm::vec3 followed(0.0f);
			const float downLimit = EngineMain::MainInstance->Arguments.contains("look_short") ? 1.8f : 1000.0f;
			for (float time = 0.0f; time < seconds && quiet < 0.6f && down < downLimit; time += Time::DeltaTimeF)
			{
				followed += (hips() - start - followed) * (1.0f - std::exp(-6.0f * Time::DeltaTimeF));
				Film::Move(target + followed);
				ctx.Wait(0.001f);
				if (frame)
					frame(time);
				watch.Sample(ctx, guard);

				const ReactiveBody* reaction = guard.GetReaction();
				reacted = reacted || guard.mesh->HasSimulatedHitboxes() || guard.mesh->InRagdoll
					|| (reaction != nullptr && reaction->IsActive());
				fell = fell || guard.mesh->InRagdoll;
				down = guard.mesh->InRagdoll ? down + Time::DeltaTimeF : 0.0f;
				if (reaction != nullptr)
					steps = std::max(steps, reaction->Balance().stepsTaken);

				const bool settled = time > 1.0f && guard.mesh->InRagdoll == false && GetsUp(guard) == false
					&& guard.mesh->HasSimulatedHitboxes() == false && (reaction == nullptr || reaction->IsActive() == false);
				quiet = settled ? quiet + Time::DeltaTimeF : 0.0f;
			}
			Film::Stop();

			std::ofstream(directory + "/info.txt") << stimulusFrame << "\n";
			std::ofstream(directory + "/positions.csv") << watch.positions;

			ctx.Info("%d pictures in %s, the reaction starts at frame %d, %d steps, %s", Film::Frames(), directory.c_str(), stimulusFrame, steps,
				guard.GetReaction() != nullptr && fell ? guard.GetReaction()->WhyItFell() : "stays up");
			ctx.Metric("fell", fell ? 1.0f : 0.0f);
			ctx.Check(reacted, "the guard reacts");
			watch.Report(ctx);
		}

		// A guard standing in the open, facing +Z, with the puppet out of the way.
		NpcBase& LookGuard(Ctx& ctx, glm::vec3& floor)
		{
			floor = Kit::Room(ctx);
			ctx.puppet.Park(floor + Kit::FarAway);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			ctx.Wait(2.0f);
			return guard;
		}

		// Pushed at Tenths / 10 m/s towards its front (0), back (1), left (2) or right (3), seen from the side or, with Front,
		// from in front.
		template <int Tenths, int Way, bool Front = false>
		void LookPush(Ctx& ctx)
		{
			const BoxScope boxes;
			glm::vec3 floor;
			NpcBase& guard = LookGuard(ctx, floor);

			const glm::vec3 forward = FlatForward(*guard.mesh), right = FlatRight(*guard.mesh);
			const glm::vec3 ways[4] = { forward, -forward, -right, right };
			const float speed = Tenths / 10.0f;

			const glm::vec3 target = floor + glm::vec3(0.0f, 1.05f, 0.0f) + ways[Way] * (speed > 3.0f ? 0.55f : 0.2f);
			const glm::vec3 eye = LookEye(ctx, target, Front ? forward : right, 4.5f, 0.25f);
			FilmLook(ctx, guard, eye, target, 8.0f, [&] { guard.PushBody(ways[Way] * speed); });
		}

		// Pushed at Tenths / 10 m/s at an angle to the way it faces (degrees, clockwise), between the four ways the clips know.
		template <int Tenths, int Angle>
		void LookPushAngle(Ctx& ctx)
		{
			const BoxScope boxes;
			glm::vec3 floor;
			NpcBase& guard = LookGuard(ctx, floor);
			const float angle = glm::radians(static_cast<float>(Angle));
			const glm::vec3 way = FlatForward(*guard.mesh) * std::cos(angle) + FlatRight(*guard.mesh) * std::sin(angle);

			const glm::vec3 target = floor + glm::vec3(0.0f, 1.05f, 0.0f) + way * 0.55f;
			const glm::vec3 eye = LookEye(ctx, target, glm::vec3(way.z, 0.0f, -way.x), 4.5f, 0.25f);
			FilmLook(ctx, guard, eye, target, 8.0f, [&] { guard.PushBody(way * (Tenths / 10.0f)); });
		}

		// Pushed from the side or from behind while it walks its round.
		template <int Tenths, bool Side>
		void LookPushWalking(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);

			glm::vec3 to;
			bool found = false;
			for (float yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
				found = ctx.world.FindClearSpot(floor, 8.0f, yaw, 10.0f, to, 1.5f);
			if (found == false)
				ctx.Abort("no 8 m of open ground to walk along");
			to = Kit::FloorOf(to);
			ctx.puppet.Park(floor + Kit::FarAway);

			Kit::SpawnTaskPoint(ctx, "walk_a", floor, "walk_b", 1.0f);
			Kit::SpawnTaskPoint(ctx, "walk_b", to, "walk_a", 1.0f);
			NpcBase& guard = Kit::SpawnGuard(ctx, "walker", floor, Kit::Yaw(floor, to), "walk_a");

			const glm::vec3 along = glm::normalize(MathHelper::XZ(to - floor));
			const glm::vec3 side(along.z, 0.0f, -along.x);
			const glm::vec3 target = floor + along * 3.6f + glm::vec3(0.0f, 1.05f, 0.0f);
			const glm::vec3 eye = LookEye(ctx, target, Side ? along : side, 4.8f, 0.35f);

			if (ctx.WaitUntil([&] { return Kit::Flat(guard.Position, floor) > 2.3f; }, 20.0f) == false)
				ctx.Abort("it does not walk");
			FilmLook(ctx, guard, eye, target, 6.0f, [&] { guard.PushBody((Side ? side : along) * (Tenths / 10.0f)); });
		}

		// A light push backwards, and a hard one while it is still catching itself.
		void LookPushStumbleFall(Ctx& ctx)
		{
			const BoxScope boxes;
			glm::vec3 floor;
			NpcBase& guard = LookGuard(ctx, floor);
			const glm::vec3 back = -FlatForward(*guard.mesh);

			const glm::vec3 target = floor + glm::vec3(0.0f, 0.85f, 0.0f) + back * 0.9f;
			const glm::vec3 eye = LookEye(ctx, target, FlatRight(*guard.mesh), 4.8f, 0.45f);

			bool pushed = false, stumbling = false;
			FilmLook(ctx, guard, eye, target, 14.0f, [&] { guard.PushBody(back * 2.0f); }, [&](float time)
				{
					if (pushed || time < 0.35f) return;
					pushed = true;
					stumbling = ReactionOf(ctx, guard).State() == BodyReactionState::Stumbling;
					guard.PushBody(back * 5.2f);
				});
			ctx.Check(stumbling, "the second push finds it stumbling");
		}

		// A bullet in the calf. Way 0: as the game does it. 1 and -1: it goes down with that, tipped forward (it lands on its front)
		// or backward, and gets up, to see both get-ups.
		template <int Way>
		void LookCalf(Ctx& ctx)
		{
			const BoxScope boxes;
			glm::vec3 floor;
			NpcBase& guard = LookGuard(ctx, floor);
			const glm::vec3 direction = FlatForward(*guard.mesh) * static_cast<float>(Way);
			const glm::vec3 shot = Way != 0 ? direction : -FlatForward(*guard.mesh);   // the game's own: shot from in front

			const glm::vec3 target = floor + glm::vec3(0.0f, 0.75f, 0.0f) + direction * 0.7f;
			const glm::vec3 eye = LookEye(ctx, target, FlatRight(*guard.mesh), 4.5f, 0.55f);

			bool tipped = false;
			FilmLook(ctx, guard, eye, target, 14.0f, [&]
				{
					if (Way != 0)
						MakeRagdoll(guard, false);
					ShootAt(guard, "calf_r", shot, 10.0f);
				}, [&](float)
				{
					if (tipped || guard.mesh->InRagdoll == false) return;
					tipped = true;
					if (Way == 0) return;
					// Every part gets the speed it would have tipping over about the feet.
					for (const std::string& name : HitboxNames)
						if (Body* body = guard.mesh->FindHitboxByName(name))
							Physics::SetLinearVelocity(body, direction * 2.0f * (static_cast<float>(FromPhysics(body->GetPosition()).y) - guard.mesh->Position.y));
				});
			ctx.Check(tipped == (Way != 0), "%s", Way != 0 ? "it goes down" : "the shot alone does not knock it down");
		}

		// Goes down backwards from standing: killed by a bullet in the chest (Dead), or only knocked down (and gets up).
		template <bool Dead>
		void LookFall(Ctx& ctx)
		{
			const BoxScope boxes;
			glm::vec3 floor;
			NpcBase& guard = LookGuard(ctx, floor);
			const glm::vec3 back = -FlatForward(*guard.mesh);

			const glm::vec3 target = floor + glm::vec3(0.0f, 0.7f, 0.0f) + back * 0.8f;
			const glm::vec3 eye = LookEye(ctx, target, FlatRight(*guard.mesh), 4.5f, 0.6f);

			bool pushed = false;
			FilmLook(ctx, guard, eye, target, Dead ? 4.0f : 14.0f, [&]
				{
					if (Dead)
						ShootAt(guard, "spine_02", back, 1000.0f);
					else
						guard.StartStunnedRagdoll();
				}, [&](float)
				{
					if (pushed || guard.mesh->InRagdoll == false) return;
					pushed = true;
					for (const char* name : { "spine_01", "spine_02", "neck_01", "head", "upperarm_l", "upperarm_r" })
						if (Body* body = guard.mesh->FindHitboxByName(name))
							Physics::SetLinearVelocity(body, back * 2.0f);
				});
			ctx.Check(pushed, "it goes down");
		}

		// A light bullet in the arm, from the front, while it walks past.
		void LookArmHitWalking(Ctx& ctx)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);

			glm::vec3 to;
			float yaw = 0.0f;
			bool found = false;
			for (yaw = 0.0f; yaw < 360.0f && found == false; yaw += 30.0f)
				found = ctx.world.FindClearSpot(floor, 8.0f, yaw, 10.0f, to, 1.5f);
			if (found == false)
				ctx.Abort("no 8 m of open ground to walk along");
			to = Kit::FloorOf(to);
			ctx.puppet.Park(floor + Kit::FarAway);

			Kit::SpawnTaskPoint(ctx, "walk_a", floor, "walk_b", 1.0f);
			Kit::SpawnTaskPoint(ctx, "walk_b", to, "walk_a", 1.0f);
			NpcBase& guard = Kit::SpawnGuard(ctx, "walker", floor, Kit::Yaw(floor, to), "walk_a");

			const glm::vec3 along = glm::normalize(MathHelper::XZ(to - floor));
			const glm::vec3 side(along.z, 0.0f, -along.x);
			const glm::vec3 target = floor + along * 3.8f + glm::vec3(0.0f, 1.05f, 0.0f);
			const glm::vec3 eye = LookEye(ctx, target, side, 4.8f, 0.25f);

			const bool near = ctx.WaitUntil([&] { return Kit::Flat(guard.Position, floor) > 2.3f; }, 20.0f);
			ctx.Check(near, "it walks");
			if (near == false) return;

			bool shot = false;
			FilmLook(ctx, guard, eye, target, 2.5f, [] {}, [&](float)
				{
					if (shot || Kit::Flat(guard.Position, floor) < 3.2f) return;
					shot = true;
					const bool rightSeen = glm::dot(eye - guard.Position, FlatRight(*guard.mesh)) > 0.0f;
					ShootAt(guard, rightSeen ? "lowerarm_r" : "lowerarm_l", -FlatForward(*guard.mesh), 10.0f);
					ctx.Info("shot at frame %d", Film::Frames() - 1);
				});
			ctx.Check(shot, "it is shot on the way");
		}

		// Shot in one part of the body, seen from ahead and to its left, where the free hand is.
		struct LookShot
		{
			const char* name;
			const char* bone;
			bool behind = false;       // the bullet comes from behind
			float across = 0.0f;       // m to its right of the middle of the part
			float damage = 25.0f;
			int shots = 1;             // 0.12 s apart
			enum Doing { Standing, Aiming, Walking } doing = Standing;
			const char* then = nullptr;   // the part the second shot hits, 1.2 s later
		};

		const LookShot lookShots[] = {
			{ "look_shot_chest_right", "spine_02", false, 0.1f },
			{ "look_shot_chest_left", "spine_02", false, -0.1f },
			{ "look_shot_belly", "spine_01" },
			{ "look_shot_hip", "pelvis", false, 0.08f },
			{ "look_shot_back", "spine_02", true, 0.06f },
			{ "look_shot_arm_free", "upperarm_l" },
			{ "look_shot_forearm_free", "lowerarm_l" },
			{ "look_shot_arm_gun", "upperarm_r" },
			{ "look_shot_thigh", "thigh_l" },
			{ "look_shot_neck", "neck_01", false, 0.0f, 4.0f },
			{ "look_shot_burst", "spine_02", false, 0.05f, 8.0f, 6 },
			{ "look_shot_aim_chest", "spine_02", false, 0.08f, 25.0f, 1, LookShot::Aiming },
			{ "look_shot_aim_repeated", "spine_02", false, 0.05f, 25.0f, 3, LookShot::Aiming },
			{ "look_shot_aim_belly", "spine_01", false, 0.0f, 25.0f, 1, LookShot::Aiming },
			{ "look_shot_aim_arm_gun", "upperarm_r", false, 0.0f, 25.0f, 1, LookShot::Aiming },
			{ "look_shot_aim_arm_free", "lowerarm_l", false, 0.0f, 25.0f, 1, LookShot::Aiming },
			{ "look_shot_walk_belly", "spine_01", false, 0.0f, 25.0f, 1, LookShot::Walking },
			{ "look_shot_walk_arm", "upperarm_l", false, 0.0f, 25.0f, 1, LookShot::Walking },
			{ "look_shot_calf", "calf_l" },
			{ "look_shot_calf_behind", "calf_r", true },
			{ "look_shot_foot", "foot_l" },
			{ "look_shot_aim_calf", "calf_l", false, 0.0f, 25.0f, 1, LookShot::Aiming },
			{ "look_shot_walk_thigh", "thigh_l", false, 0.0f, 25.0f, 1, LookShot::Walking },
			{ "look_shot_walk_calf", "calf_l", false, 0.0f, 25.0f, 1, LookShot::Walking },
			{ "look_shot_both_legs", "calf_l", false, 0.0f, 25.0f, 2, LookShot::Standing, "thigh_r" },
		};

		template <int Index>
		void LookShotAt(Ctx& ctx)
		{
			const LookShot& look = lookShots[Index];
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 8.0f, 0.0f, look.doing == LookShot::Walking ? 180.0f : 45.0f, spot, 1.0f) == false)
				ctx.Abort("no open ground 8 m away");
			spot = Kit::FloorOf(spot);

			NpcBase* guard = nullptr;
			if (look.doing == LookShot::Walking)
			{
				ctx.puppet.Park(floor + Kit::FarAway);
				Kit::SpawnTaskPoint(ctx, "walk_a", floor, "walk_b", 1.0f);
				Kit::SpawnTaskPoint(ctx, "walk_b", spot, "walk_a", 1.0f);
				guard = &Kit::SpawnGuard(ctx, "guard", floor, Kit::Yaw(floor, spot), "walk_a");
				if (ctx.WaitUntil([&] { return Kit::Flat(guard->Position, floor) > 2.0f; }, 20.0f) == false)
					ctx.Abort("it does not walk");
			}
			else
			{
				guard = &Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
				if (look.doing == LookShot::Standing)
					ctx.puppet.Park(floor + Kit::FarAway);
				ctx.Wait(2.0f);
				if (look.doing == LookShot::Aiming)
				{
					ctx.puppet.SetLoadout(Loadout::Gun);
					ctx.puppet.TeleportTo(spot);
					ctx.puppet.Hold(Posture::Still);
					Kit::Aim(ctx, spot, floor);
					if (ctx.WaitUntil([&] { return guard->weaponPose == WeaponPose::Aimed; }, 15.0f) == false)
						ctx.Abort("the guard does not aim");
					ctx.Wait(0.5f);
				}
			}

			const glm::vec3 forward = FlatForward(*guard->mesh), right = FlatRight(*guard->mesh);
			const glm::vec3 ahead = look.doing == LookShot::Walking ? forward * 0.5f : glm::vec3(0.0f);
			const glm::vec3 target = Kit::FloorOf(guard->Position) + glm::vec3(0.0f, 1.0f, 0.0f) + ahead;
			const glm::vec3 eye = target + glm::normalize(forward * 0.75f - right) * 3.3f + glm::vec3(0.0f, 0.3f, 0.0f);

			int fired = 0;
			const auto fire = [&]
			{
				ShootSkin(*guard, fired > 0 && look.then != nullptr ? look.then : look.bone, FlatForward(*guard->mesh) * (look.behind ? 1.0f : -1.0f), look.damage, look.across);
				++fired;
			};
			FilmLook(ctx, *guard, eye, target, 5.5f, fire, [&](float time)
				{
					if (fired < look.shots && time > (look.then != nullptr ? 1.2f : look.doing == LookShot::Aiming ? 0.45f : 0.12f) * static_cast<float>(fired))
						fire();
				});
		}

		template <int... Index>
		void RegisterShots(Scenario& scenario, std::integer_sequence<int, Index...>)
		{
			const ScenarioFn runs[] = { LookShotAt<Index>... };
			for (size_t i = 0; i < std::size(lookShots); ++i)
			{
				scenario.name = lookShots[i].name;
				scenario.run = runs[i];
				Register(scenario);
			}
		}

		// Getting up from its front or its back, seen from the side, and shot on the way.
		struct LookGetUp
		{
			const char* name;
			float way;                 // 1 it lies on its front, -1 on its back
			const char* bone = nullptr;
			int shots = 0;             // 0.15 s apart
			float from = 1.8f;         // s after it starts
			bool sideways = false;     // the bullet comes from its side
		};

		const LookGetUp lookGetUps[] = {
			{ "look_getup_front", 1.0f },
			{ "look_getup_back", -1.0f },
			{ "look_getup_front_chest", 1.0f, "spine_02", 1, 1.8f, true },
			{ "look_getup_back_chest", -1.0f, "spine_02", 1 },
			{ "look_getup_front_arm", 1.0f, "lowerarm_l", 1, 1.4f },
			{ "look_getup_back_leg", -1.0f, "calf_r", 1, 2.6f },
			{ "look_getup_front_side", 1.0f, "spine_02", 2, 2.2f, true },
			{ "look_getup_front_legs", 1.0f, "thigh_r", 4, 2.4f },
			{ "look_getup_back_burst", -1.0f, "spine_02", 4, 2.4f },
		};

		template <int Index>
		void LookGettingUp(Ctx& ctx)
		{
			const LookGetUp& look = lookGetUps[Index];
			const BoxScope boxes;
			glm::vec3 floor;
			NpcBase& guard = LookGuard(ctx, floor);
			guard.Health = 100000.0f;
			KnockDown(ctx, guard, look.way);

			const glm::vec3 target = guard.mesh->Position + glm::vec3(0.0f, 0.75f, 0.0f);
			const glm::vec3 eye = LookEye(ctx, target, glm::normalize(FlatRight(*guard.mesh) + FlatForward(*guard.mesh) * 0.35f), 3.4f, 0.35f);
			int fired = 0;
			FilmLook(ctx, guard, eye, target, look.shots > 2 ? 11.0f : 7.0f, [] {}, [&](float time)
				{
					if (fired < look.shots && time > look.from - 0.5f + 0.15f * static_cast<float>(fired))
					{
						FireAt(ctx, guard, look.bone, look.sideways ? FlatRight(*guard.mesh) : FlatForward(*guard.mesh) * -1.0f, 25.0f);
						++fired;
					}
				});
		}

		template <int... Index>
		void RegisterGetUps(Scenario& scenario, std::integer_sequence<int, Index...>)
		{
			const ScenarioFn runs[] = { LookGettingUp<Index>... };
			for (size_t i = 0; i < std::size(lookGetUps); ++i)
			{
				scenario.name = lookGetUps[i].name;
				scenario.run = runs[i];
				Register(scenario);
			}
		}

		// While it aims at the armed player in front of it: a bullet in the chest, or a push back.
		void LookAiming(Ctx& ctx, bool push)
		{
			const BoxScope boxes;
			const glm::vec3 floor = Kit::Room(ctx);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);

			glm::vec3 spot;
			if (ctx.world.FindClearSpot(floor, 8.0f, 0.0f, 45.0f, spot) == false)
				ctx.Abort("no open ground 8 m in front of the guard");
			ctx.Wait(2.0f);
			ctx.puppet.SetLoadout(Loadout::Gun);
			ctx.puppet.TeleportTo(Kit::FloorOf(spot));
			ctx.puppet.Hold(Posture::Still);
			Kit::Aim(ctx, Kit::FloorOf(spot), floor);

			const bool aiming = ctx.WaitUntil([&] { return guard.weaponPose == WeaponPose::Aimed; }, 15.0f);
			ctx.Check(aiming, "the guard aims at the armed player");
			if (aiming == false) return;
			ctx.Wait(0.5f);

			// Beside the line from the guard to the puppet, which stays out of the picture.
			const glm::vec3 target = Kit::FloorOf(guard.Position) + glm::vec3(0.0f, 1.05f, 0.0f);
			const glm::vec3 toPuppet = glm::normalize(MathHelper::XZ(ctx.puppet.Position() - guard.Position));
			const glm::vec3 eye = LookEye(ctx, target, glm::vec3(toPuppet.z, 0.0f, -toPuppet.x), 4.5f, 0.25f);
			FilmLook(ctx, guard, eye, target, 3.0f, [&]
				{
					if (push)
						guard.PushBody(FlatForward(*guard.mesh) * -3.0f);
					else
						ShootAt(guard, "spine_02", -FlatForward(*guard.mesh), 10.0f);
				});
		}

		void LookTorsoHitAiming(Ctx& ctx) { LookAiming(ctx, false); }
		void LookPushAiming(Ctx& ctx) { LookAiming(ctx, true); }

		// The guard faces +Z and is pushed into an obstacle `gap` metres away, in front of it or behind it.
		struct LookObstacle
		{
			const char* name;
			float height, depth, gap, speed;
			bool platform = false;    // the obstacle is a railing at the edge of a 3 m drop
			bool backward = false;
		};

		const LookObstacle lookObstacles[] = {
			{ "look_rail_near", 1.0f, 0.1f, 0.6f, 3.0f, true },
			{ "look_rail_far", 1.0f, 0.1f, 1.5f, 4.0f, true },
			{ "look_rail_back", 1.0f, 0.1f, 1.0f, 4.0f, true, true },
			{ "look_rail_low", 0.75f, 0.1f, 1.0f, 3.0f, true },
			{ "look_rail_high", 1.2f, 0.1f, 0.8f, 4.0f, true },
			{ "look_fence", 1.0f, 0.1f, 1.0f, 4.0f },
			{ "look_fence_back", 1.0f, 0.1f, 1.0f, 4.0f, false, true },
			{ "look_fence_slow", 1.0f, 0.1f, 0.7f, 2.0f },
			{ "look_crate", 0.9f, 1.4f, 1.0f, 4.0f },
			{ "look_table", 0.75f, 0.7f, 1.0f, 4.0f },
			{ "look_table_back", 0.75f, 0.7f, 1.0f, 4.0f, false, true },
			{ "look_trip", 0.45f, 0.3f, 0.6f, 2.5f },
			{ "look_trip_far", 0.4f, 0.3f, 1.3f, 4.0f },
			{ "look_trip_back", 0.45f, 0.5f, 1.0f, 3.0f, false, true },
		};

		template <int Index>
		void LookPushInto(Ctx& ctx)
		{
			const LookObstacle& look = lookObstacles[Index];
			const BoxScope boxes;
			glm::vec3 floor = Kit::Room(ctx);
			const glm::vec3 direction(0.0f, 0.0f, look.backward ? -1.0f : 1.0f);

			if (look.platform)
			{
				SpawnLookBox(floor + glm::vec3(0.0f, 1.5f, 0.0f) + direction * (look.gap + look.depth - 1.5f), glm::vec3(3.0f, 3.0f, 3.0f));
				floor.y += 3.0f;
			}
			ctx.puppet.Park(floor + Kit::FarAway);
			NpcBase& guard = Kit::SpawnGuard(ctx, "guard", floor, 0.0f);
			ctx.Wait(2.0f);

			const glm::vec3 face = glm::vec3(guard.mesh->Position.x, floor.y, guard.mesh->Position.z) + direction * look.gap;
			SpawnLookBox(face + glm::vec3(0.0f, look.height * 0.5f, 0.0f) + direction * (look.depth * 0.5f), glm::vec3(3.0f, look.height, look.depth));

			const glm::vec3 target = floor + glm::vec3(0.0f, look.platform ? 0.3f : 0.8f, 0.0f) + direction * 0.5f;
			const glm::vec3 eye = LookEye(ctx, target, glm::vec3(1.0f, 0.0f, 0.0f), look.platform ? 7.0f : 4.8f, look.platform ? 1.6f : 0.9f);
			FilmLook(ctx, guard, eye, target, 14.0f, [&] { guard.PushBody(direction * look.speed); });
		}

		template <int... Index>
		void RegisterPushesInto(Scenario& scenario, std::integer_sequence<int, Index...>)
		{
			const ScenarioFn runs[] = { LookPushInto<Index>... };
			for (size_t i = 0; i < std::size(lookObstacles); ++i)
			{
				scenario.name = lookObstacles[i].name;
				scenario.run = runs[i];
				Register(scenario);
			}
		}
	}

	void RegisterReactionLook()
	{
		Scenario scenario;
		scenario.tier = "reaction_look";
		scenario.timeLimit = 60.0f;

		const struct { const char* name; ScenarioFn run; } list[] = {
			{ "look_arm_hit_walking", LookArmHitWalking },
			{ "look_torso_hit_aiming", LookTorsoHitAiming },
			{ "look_push_small_forward", LookPush<20, 0> },
			{ "look_push_small_backward", LookPush<20, 1> },
			{ "look_push_small_left", LookPush<20, 2> },
			{ "look_push_small_right", LookPush<20, 3> },
			{ "look_push_small_left_frontview", LookPush<20, 2, true> },
			{ "look_push_small_right_frontview", LookPush<20, 3, true> },
			{ "look_push_big_forward", LookPush<40, 0> },
			{ "look_push_big_backward", LookPush<40, 1> },
			{ "look_push_big_left", LookPush<40, 2> },
			{ "look_push_big_right", LookPush<40, 3> },
			{ "look_push_big_left_frontview", LookPush<40, 2, true> },
			{ "look_push_big_right_frontview", LookPush<40, 3, true> },
			{ "look_push_big_diagonal", LookPushAngle<40, 45> },
			{ "look_push_big_back_diagonal", LookPushAngle<40, 150> },
			{ "look_push_walking_side", LookPushWalking<30, true> },
			{ "look_push_walking_behind", LookPushWalking<30, false> },
			{ "look_push_aiming", LookPushAiming },
			{ "look_push_stumble_fall", LookPushStumbleFall },
			{ "look_calf_knockdown_prone", LookCalf<1> },
			{ "look_calf_knockdown_supine", LookCalf<-1> },
			{ "look_calf_knockdown_natural", LookCalf<0> },
			{ "look_fall_dead", LookFall<true> },
			{ "look_fall_knockdown", LookFall<false> }
		};

		for (const auto& item : list)
		{
			scenario.name = item.name;
			scenario.run = item.run;
			Register(scenario);
		}
		RegisterPushesInto(scenario, std::make_integer_sequence<int, static_cast<int>(std::size(lookObstacles))>());
		RegisterGetUps(scenario, std::make_integer_sequence<int, static_cast<int>(std::size(lookGetUps))>());
		RegisterShots(scenario, std::make_integer_sequence<int, static_cast<int>(std::size(lookShots))>());
	}
}

#endif
