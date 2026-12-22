// NpcHumanBase.h
#pragma once

#include <Input.h>
#include <MathHelper.hpp>
#include <Camera.h>
#include <SkeletalMesh.hpp>
#include <AssetRegistry.h>

#include <Navigation/PathFollowQuery.h>

#include <SoundSystem/SoundManager.hpp>
#include <Entities/SoundPlayer.h>
#include <Delay.hpp>

#include "../IEnemy.h"

#include <UI/WorldSpace/UiBilboard.h>
#include <UI/UiVideo.hpp>
#include "../../../UI/Enemy/UiNpcDebuffs.h"
#include <Particle/GlobalParticleSystem.hpp>
#include <SoundSystem/FmodEventInstance.h>
#include <Navigation/Navigation.hpp>
#include "NpcHelper.h"
#include <Animation.h>

#include <Character/CharacterController.h>
#include <AiPerception/Observer.h>

#include <Network/NetworkedEntity.h>
#include <EntityHandle.h>

#include "../../Player/Combat/LaunchState.h"
#include "../../Player/Combat/LaunchTuning.h"

// ---------------------------------------------------------------------------
// NpcRPC
// ---------------------------------------------------------------------------
enum class NpcRPC : uint8_t
{
    TakeDamage        = 0,  // float damage, string bone, vec3 point, vec3 dir, bool hasCauser
    Death             = 1,  // (none)
    Attack            = 2,  // (none)
    Stun              = 3,  // (none)
    StunRagdoll       = 4,  // (none)
    ReturnFromRagdoll = 5,  // (none)
    SetTarget         = 6,  // EntityHandle
};

// ---------------------------------------------------------------------------
// NpcState
// ---------------------------------------------------------------------------
enum class NpcState : uint8_t
{
    Idle      = 0,
    Chasing   = 1,
    Attacking = 2,
    Stunned   = 3,
    Fleeing   = 4,
    Dead      = 5,
};

// ---------------------------------------------------------------------------
// NpcHumanBase
// ---------------------------------------------------------------------------
class NpcHumanBase : public NetworkedEntity, public IEnemy
{
protected:

    // ── Movement ──────────────────────────────────────────────────────────
    CharacterController controller;
    vec3  desiredDirection = vec3();
    vec3  movingDirection  = vec3();
    PathFollowQuery pathFollow;
    SoundPlayer*    soundPlayer = nullptr;
    float maxSpeed = 5.5f;
    float speed    = 4.0f;

    bool pendingNetDeath = false;

	bool canHear = true;

    uint32_t numUpdates = 0;

    std::string damageSoundPath = "event:/NPC/Enemy1/Enemy1Damage";
    std::string deathSoundPath = "event:/NPC/Enemy1/Enemy1Death";
    std::string stunSoundPath = "event:/NPC/Enemy1/Enemy1Stun";

    // ── State ─────────────────────────────────────────────────────────────
    NpcState state = NpcState::Idle;

    bool IsDead()      const { return state == NpcState::Dead;      }
    bool IsStunned()   const { return state == NpcState::Stunned;   }
    bool IsAttacking() const { return state == NpcState::Attacking; }
    bool IsFleeing()   const { return state == NpcState::Fleeing;   }
    bool IsIdle()      const { return state == NpcState::Idle;      }
    bool IsChasing()   const { return state == NpcState::Chasing;   }

    bool stunnedRagdoll       = false;
    bool returningFromRagdoll = false;

    AnimationState animationStateSaveData;
    bool canBeStunRagdolled = true;

    // Living enemies fall over as a ragdoll and get up again (a leg shot, a thrown body). Off for now: a leg shot is only
    // damage and a thrown body stuns. Dead ones are always ragdolls.
    static constexpr bool LivingRagdolls = false;
    bool CanRagdollAlive() const { return LivingRagdolls && canBeStunRagdolled; }

    Delay inAttackDelay;
    Delay afterAttackDelay;

    UiBilboard*  statusWidget = nullptr;
    SkeletalMesh* mesh        = nullptr;

    Delay stunnedRagdollDelay;

    Animation*     getFromRagdollAnimation           = nullptr;
    AnimationPose  ragdollPose;
    AnimationState getFromRagdollAnimationSaveState;
    vec3  ragdollPelvisWorldPos = vec3();
    float pelvisBlendTimer      = 0.0f;

    std::shared_ptr<Observer> observer;

    // ── Targeting ─────────────────────────────────────────────────────────
    // currentTarget is the wire-stable descriptor, synced via snapshot + RPC.
    // resolvedTarget is rebuilt locally every frame – never serialised.
    EntityHandle currentTarget;
    Entity*      resolvedTarget = nullptr;

    static constexpr float TARGET_SWITCH_COOLDOWN = 2.0f;
    float targetSwitchTimer = 0.0f;

    // Rebuild resolvedTarget from currentTarget on every peer.
    void ResolveTarget();

    // Owner-only: scan perception, pick closest, call TrySetTarget.
    void UpdatePerception();

    // Owner-only: conditionally switch to a new target.
    void TrySetTarget(const EntityHandle& candidate, const vec3& candidatePos);

    // Owner-only: commit new target, broadcast RPC, transfer ownership.
    void ApplyTarget(const EntityHandle& newTarget);

    Delay fleeSearchDelay;
    void  UpdateFleeTarget();

    // ── Animation ─────────────────────────────────────────────────────────
    virtual void ProcessAnimationEvent(AnimationEvent& event) {}
    virtual void Attack() = 0;

    // Called by Launch() right before the launch starts: a subclass drops whatever its attack was doing
    // (the same flags its Stun() override resets).
    virtual void OnLaunched() {}
    void UpdateNonOwnerAnimation();

    // ── Sound ─────────────────────────────────────────────────────────────
    void SetupSoundPlayer(SoundPlayer* sp);
    void PlaySoundEffect(std::string eventName);

    // ── Damage / death – run on every peer ────────────────────────────────
    void OnPointDamage(float Damage, vec3 Point, vec3 Direction,
                       string bone = "", Entity* DamageCauser = nullptr,
                       Entity* Weapon = nullptr);
    void OnRadialDamage(float Damage, vec3 Origin,
                        Entity* DamageCauser = nullptr, Entity* Weapon = nullptr) override;
    // What a hit does once its damage is final (hit zone multiplier already applied or deliberately left out).
    void ApplyPointDamage(float Damage, vec3 Point, vec3 Direction,
                          string bone, Entity* DamageCauser, Entity* Weapon);
    void OnDamage(float Damage, Entity* DamageCauser = nullptr,
                  Entity* Weapon = nullptr);
    void Death();

    // ── Ragdoll – run on every peer ───────────────────────────────────────
    void StartStunnedRagdoll();
    void UpdateStunnedReturn();
    void StartReturnFromRagdoll();
    void UpdateReturnFromRagdoll();

    // ── Update ────────────────────────────────────────────────────────────
    virtual void AsyncUpdate() = 0;

    // ── Serialization ─────────────────────────────────────────────────────
    void Serialize(json& target);
    void Deserialize(json& source);

    // ── UI ────────────────────────────────────────────────────────────────
    void UpdateStatusWidgets();
    void UpdateDebugUI();

    // ── Assets / wiring ───────────────────────────────────────────────────
    void LoadAssets();
    void FromData(EntityData data);
    void OnAction(std::string action);

    // ── Networking ────────────────────────────────────────────────────────
    void NetSerialize(NetPacket& packet)       override;
    void NetDeserialize(NetPacket& packet)     override;
    void OnRPC(uint8_t rpcId, NetPacket& args) override;

    void LateUpdate() override;

public:
    // Testing: the enemy never perceives anything, so it never picks a target (stays idle).
    bool aiDisabled = false;

    NpcHumanBase();
    ~NpcHumanBase();

    void Start()   override;
    void Stun()    override;
    void Destroy() override;

    // ── Launched (COMBAT_REDESIGN_PLAN.md) ────────────────────────────────
    // The one state shared with the player. For an enemy it is a flight (LaunchState::ApplyFlight / ApplyEnemyBallistic). While it
    // lasts the subclass AsyncUpdate skips its AI and movement (like it does for a stun), so nothing overwrites the
    // flight's velocity; it ends once it has landed and skidded to a near stop, and the AI resumes.
    LaunchState launch;

    bool IsLaunched() const { return launch.IsLaunched(); }

    // 0 = fodder: always launchable. Above 0 = heavy: launchable only while its broken poise staggers it, or while it already flies.
    virtual float GetLaunchResistance() const { return 0.0f; }
    bool CanBeLaunched() const;

    // A thrown body, a blast or the off-hand sawed-off can hit it: alive and standing or flying (not in a ragdoll).
    bool CanBeKicked() const { return !IsDead() && !stunnedRagdoll && !returningFromRagdoll; }

    // Only the peer that owns the NPC simulates it, so a launch from anyone else is ignored (the position reaches
    // the other peers in the snapshots).
    // velocity is the launch velocity (y included, see LaunchState::MakeVelocity), mapped to a travel and a rise;
    // hangScale lengthens the float at the top.
    void Launch(const vec3& velocity, float hangScale = 1.0f, float liftScale = 1.0f, float ceiling = LaunchTuning::EnemyJuggleCeiling);
    // The same, but the flight starts with exactly this velocity, at gravityScale of the controller's gravity (the off-hand sawed-off).
    void LaunchBallistic(const vec3& velocity, float gravityScale);

    // Bowling (COMBAT_DESIGN.md, section 7): until this flight ends, the enemy goes off when it flies into another one.
    // Call it after the launch; a new launch turns it off again.
    void ArmBowling() { bowling = launch.IsLaunched(); }

    // A player hit that is not a point hit keeps a flying enemy up too.
    void RefreshLaunch() { launch.Refresh(controller); }

    // ── Finisher (COMBAT_REDESIGN_PLAN.md, section 13) ────────────────────
    // Below LaunchTuning::FinishHealthShare of its health an enemy staggers, once in its life, for FinishTime. Only then
    // can the player's kick pick it: it is thrown as a ragdoll into the next enemy and always dies of it.
    bool IsFinishable() const override { return finishable && isOwned && !IsDead(); }
    // The kick has started on it: the stagger lasts at least this much longer.
    void HoldFinishable(float time) { finishTimeLeft = std::max(finishTimeLeft, time); }
    // The middle of the body: the pelvis of a ragdoll, the controller's center otherwise.
    vec3 GetBodyCenter() const;
    bool IsInRagdoll() const { return mesh->InRagdoll; }
    // It dies and its ragdoll flies off with this velocity. Every enemy it runs into takes GetThrowDamage()
    // and is stunned (knocked down with LivingRagdolls); one that is finishable itself dies.
    void ThrowAsRagdoll(const vec3& velocity);
    float GetThrowDamage() const { return MaxHealth * LaunchTuning::ThrowDamageShare; }
    // The held kick is aimed at it (this frame): it glows, in another color when a body that deals `damage` would kill it.
    void MarkAsThrowTarget(float damage) { throwMark = IsFinishable() || Health - ScaleIncomingDamage(damage) < 2.0f ? ThrowMark::Kill : ThrowMark::Hit; }

protected:
    // Speed of the current clip, for mesh->Update. Below 1 only while the enemy is finishable: the stun clip (one shot, with
    // root motion) then plays once, slows down where the body is bent over and waits there; its rest plays after the time is up.
    float GetStaggerClipSpeed() const;

private:
    // What a hit of `damage` really takes: debuffs and the stun bonus included.
    float ScaleIncomingDamage(float damage);

    bool  finishable     = false;
    bool  finishUsed     = false;   // it staggers like this only once
    float finishTimeLeft = 0.0f;
    Delay finishProtect;            // the rest of the shot that staggered it (pellets) cannot kill it
    void BeginFinishable();
    void UpdateFinishable();

    enum class ThrowMark : uint8_t { None, Hit, Kill };
    ThrowMark throwMark = ThrowMark::None;
    ThrowMark shownMark = ThrowMark::None;
    bool shownFinishable = false;
    vec4 rimColor = vec4(0.0f);     // the enemy's own, while a glow replaces it
    void UpdateGlow();

    bool  thrown     = false;       // its dead body is flying and can hit another enemy
    float thrownTime = 0.0f;
    vec3  thrownFrom = vec3(0.0f);  // where the body was last frame
    std::vector<EntityHandle> thrownHits;   // the enemies this throw has hit, each only once
    void UpdateThrown();
    void EndThrown();
    void HitByThrownBody(float damage, const vec3& velocity);
    // It is stunned already and is hit again: the stun starts over.
    void RestartStun();
    // The whole ragdoll moves on with this velocity, tumbling backward at `spin` rad/s. The push is on the torso: head,
    // arms and legs start slower and turn on their own, so the body folds instead of keeping its pose.
    void SetRagdollVelocity(const vec3& velocity, float gravityScale, float spin);
    // While it flies: head, arms and legs are dragged behind the torso. The flight itself is not slowed.
    void TrailLimbs(float dt);
    // The hips of the ragdoll (the knight's rig has other bone names). Null when it has none.
    Body* FindHips() const;
    // The parts of the ragdoll that are still on it, torso and limbs apart. All parts weigh the same.
    void GetRagdollParts(std::vector<Body*>& torso, std::vector<Body*>& limbs) const;
    float ragdollAngularDamping = 0.0f;   // the bodies' own, while the throw replaces it

    bool bowling = false;
    void UpdateBowling();
    // The hit itself: damages and launches `other` and everyone near, and throws this enemy up.
    void BowlInto(NpcHumanBase* other, const vec3& motion);

    // Common start of a launch: ends the attack or stun. The enemy keeps the way it faces. False when it cannot be launched.
    bool BeginLaunch();

public:
};
