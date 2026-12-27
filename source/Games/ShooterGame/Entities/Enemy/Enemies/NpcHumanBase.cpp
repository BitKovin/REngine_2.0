// NpcHumanBase.cpp
#include "NpcHumanBase.h"
#include <RandomHelper.h>
#include <World/WorldOrientationManager.h>
#include <Systems/ScoreSystem/ScoreSystem.h>
#include <Entities/Player/Player.hpp>
#include <AiPerception/AiPerceptionSystem.h>
#include <Network/NetworkManager.h>
#include "../../Player/Combat/LaunchBlast.h"
#include "../../../Gore/GoreSkeletalMesh.h"
#include "../../../Gore/StealthGoreAdapter.h"

// ---------------------------------------------------------------------------
// Constructor / destructor
// ---------------------------------------------------------------------------

NpcHumanBase::NpcHumanBase()
{
    Gore::GoreSkeletalMesh* goreMesh = new Gore::GoreSkeletalMesh(this);
    mesh = goreMesh;
    goreMesh->goreSettings.level = Gore::GoreSettings::Level::Full;
    goreMesh->goreSettings.severAlive = false;   // limbs and the head only come off with the killing blow
    mesh->CastDetailShadows = true;
    mesh->softShadowSettings.enabled = true;
    mesh->GravityAlignedRotation = true;
    mesh->MeshCustomShaderParams["rim_color"] = vec4(1.5f, 1.2f, 0.0f, 1.0f);
    mesh->MeshCustomShaderParams["rim_pow"]   = vec4(1.3f, 0.0f, 0.0f, 0.0f);
    Drawables.push_back(mesh);

    statusWidget = new UiBilboard(this);
    statusWidget->GravityAlignedRotation = true;
    Drawables.push_back(statusWidget);

    auto debuffs = make_shared<UiNpcStatus>(this);
    statusWidget->ViewportSize  = ivec2(1024, 256);
    statusWidget->PixelPerMeter = 1024.0f;
    statusWidget->ContentBox->AddChild(debuffs);

    SaveGame = true;
    Health    = 130;
    MaxHealth = 130;
    mesh->UpdatePoseOnlyWhenRendered = true;
    Tags.push_back("enemy");
    Poise = 100.f;

    getFromRagdollAnimation = new Animation(this);

    CanMigrateOwner          = true;
    DestroyOnOwnerDisconnect = false;

    Tags.push_back("canBurn");
}

NpcHumanBase::~NpcHumanBase()
{
    if (getFromRagdollAnimation)
        delete getFromRagdollAnimation;
}

// ---------------------------------------------------------------------------
// Start
// ---------------------------------------------------------------------------

void NpcHumanBase::Start()
{
    mesh->Position = Position - vec3(0, 1, 0);
    mesh->Rotation = Rotation;

    controller.Init(this, Position, 0.5f, 2.0f, 5);
    controller.movementQuality = CharacterControllerMovementQuality::NpcGeneric;
	controller.stepHeight = 0.4f;
	controller.stepSmoothingSpeed = 10.0f;

    desiredDirection = MathHelper::XZ(MathHelper::GetForwardVector(Rotation));
    if (glm::length(desiredDirection) < 0.001f)
        desiredDirection = vec3(0, 0, 1);
    movingDirection = desiredDirection;

    soundPlayer = SoundPlayer::Create();
    SetupSoundPlayer(soundPlayer);

    
    observer = AiPerceptionSystem::CreateObserver(
            Position, MathHelper::GetForwardVector(mesh->Rotation), 150);
    
}

// ---------------------------------------------------------------------------
// Targeting
// ---------------------------------------------------------------------------

// ResolveTarget – called every frame on all peers.
// Uses EntityHandle::Resolve(true) so that NetworkedEntities with localProxy
// (e.g. RemotePlayer) return the proxied local entity (e.g. Player::Instance).
void NpcHumanBase::ResolveTarget()
{
    resolvedTarget = currentTarget.Resolve();
}

// UpdatePerception – owner only.
// Scans visible + heard stimuli tagged "player" and calls TrySetTarget
// with the closest candidate.
//
// Key detail: perception targets are registered by entities in the level.
// RemotePlayer registers a target; on the owning peer RemotePlayer also
// sets localProxy = Player::Instance, so EntityHandle::Resolve() returns
// the actual Player.  This means a client-owned NPC correctly perceives
// both the local Player (via its RemotePlayer's localProxy) and sees remote
// players directly as NetworkedEntities.
void NpcHumanBase::UpdatePerception()
{

	//auto CurrentCluster = Level::Current->BspData.FindClusterAtPosition(Position);
	//auto CameraCluster = Level::Current->BspData.FindClusterAtPosition(Camera::finalizedPosition);

 //   if(Level::Current->BspData.IsClusterVisible(CurrentCluster, CameraCluster))
 //   {
	//	DebugDraw::Line(Position, Camera::finalizedPosition - vec3(0, 1, 0), DebugColor::Green, 0.1f);
 //   }   

    if (IsDead() || aiDisabled) return;

    // Create observer lazily so it works after an ownership transfer.
    if (observer == nullptr)
    {
        return;
    }

    observer->forward  = MathHelper::GetForwardVector(mesh->Rotation);
    observer->position = Position + vec3(0, 0.7f, 0);

    if (targetSwitchTimer > 0.0f)
        targetSwitchTimer = std::max(0.0f, targetSwitchTimer - Time::DeltaTimeF);

    // Everything from here down decides/changes the current target and can
    // transfer ownership, so it has to stay owner-only, matching this
    // function's contract (see comment above). A non-owner's resolved
    // state can legitimately lag a frame behind (e.g. right after a
    // target/ownership RPC lands, before the referenced entity's own
    // snapshot has arrived), and letting every peer independently clear
    // the target or call TrySetTarget would mean multiple clients racing
    // to ApplyTarget/SetOwner for the same NPC instead of staying
    // consistent with whichever peer is actually authoritative.
    if (!isOwned) return;

    // If the current target no longer resolves (player disconnected / entity
    // destroyed), clear it and return the NPC to server ownership.
    if (currentTarget.IsValid() && resolvedTarget == nullptr)
    {
        currentTarget.Clear();
        targetSwitchTimer = 0.0f;
        NetPacket args(PacketType::RPC);
        EntityHandle{}.Write(args);
        SendRPC(static_cast<uint8_t>(NpcRPC::SetTarget), args, RPCTarget::Others);
        SetOwner(0);
        return;
    }

    // ── Build deduplicated candidate list ─────────────────────────────────
    // Key: EntityHandle (by networkId or entityId).
    // Sight position beats heard position for the same handle.
    struct Candidate { EntityHandle handle; vec3 worldPos; bool fromSight; };
    std::vector<Candidate> candidates;

    auto findOrAdd = [&](const EntityHandle& h, const vec3& pos, bool fromSight)
    {
        for (auto& c : candidates)
        {
            if (c.handle == h)
            {
                if (fromSight && !c.fromSight) { c.worldPos = pos; c.fromSight = true; }
                return;
            }
        }
        candidates.push_back({ h, pos, fromSight });
    };

    // Visible targets. (Owner-only is already enforced by the early return
    // at the top of this function.)
    for (auto& pt : observer->visibleTargets)
    {
        if (!pt->HasTag("player")) continue;

        // Find the entity that registered this perception target.
        // pt->ownerId is a string entity Id.
        Entity* e = Level::Current->FindEntityWithId(pt->ownerId);

        if (!e) continue;

        auto* ne = dynamic_cast<NetworkedEntity*>(e);
        if (ne)
            findOrAdd(EntityHandle::FromNetworked(ne->networkId), e->Position, true);
        else
            findOrAdd(EntityHandle::FromEntity(e), e->Position, true);
    }


    // Heard sounds – wake the NPC even while Idle.
    if (!IsDead() && currentTarget.IsValid() == false)
    {
        if(canHear)
        for (auto& s : observer->heardSounds)
        {
            // Try to find the causer entity.
            Entity* causer = Level::Current->FindEntityWithId(s.causerId);

            // Also check Player::Instance which may not be in LevelObjects.
            if (!causer && Player::Instance && Player::Instance->Id == s.causerId)
                causer = Player::Instance;

            if (!causer || !causer->HasTag("player")) continue;

            auto* ne = dynamic_cast<NetworkedEntity*>(causer);
            if (ne)
                findOrAdd(EntityHandle::FromNetworked(ne->networkId), s.position, false);
            else
                findOrAdd(EntityHandle::FromEntity(causer), s.position, false);
        }
    }

    if (candidates.empty()) return;

    // Pick closest candidate.
    float      bestDist = std::numeric_limits<float>::max();
    Candidate* best     = nullptr;
    for (auto& c : candidates)
    {
        float d = glm::distance(Position, c.worldPos);
        if (d < bestDist) { bestDist = d; best = &c; }
    }

    if (best) TrySetTarget(best->handle, best->worldPos);
}

void NpcHumanBase::TrySetTarget(const EntityHandle& candidate, const vec3& candidatePos)
{
    // Defense in depth: only the owner may retarget / transfer ownership.
    // UpdatePerception (the only current caller) already gates on this,
    // but this function shouldn't rely on that alone.
    if (!isOwned) return;

    if (candidate == currentTarget) return;

    // Only switch in interruptible states.
    if (state != NpcState::Idle    &&
        state != NpcState::Chasing &&
        state != NpcState::Fleeing)
        return;

    // No current target – accept immediately.
    if (!currentTarget.IsValid())
    {
        ApplyTarget(candidate);
        return;
    }

    if (targetSwitchTimer > 0.0f) return;

    float currentDist   = resolvedTarget
                        ? glm::distance(Position, resolvedTarget->Position)
                        : std::numeric_limits<float>::max();
    float candidateDist = glm::distance(Position, candidatePos);

    if (candidateDist < currentDist)
        ApplyTarget(candidate);
}

// ApplyTarget – owner only.
// Commits the new target, broadcasts SetTarget RPC to others FIRST so the
// new owner already knows the target when OwnerChange arrives, then
// transfers ownership to the peer responsible for the target entity.
void NpcHumanBase::ApplyTarget(const EntityHandle& newTarget)
{
    currentTarget     = newTarget;
    targetSwitchTimer = TARGET_SWITCH_COOLDOWN;

    // Resolve immediately so this peer's AI sees the target this frame.
    ResolveTarget();

    // Broadcast target to others before SetOwner.
    NetPacket args(PacketType::RPC);
    newTarget.Write(args);
    SendRPC(static_cast<uint8_t>(NpcRPC::SetTarget), args, RPCTarget::Others);

    // Transfer ownership: use the handle's owner peer id.
    // For a non-networked entity this returns 0 (server).
    SetOwner(newTarget.GetOwnerPeerId());
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------

void NpcHumanBase::SetupSoundPlayer(SoundPlayer* sp)
{
    sp->MaxDistance = 100;
    sp->Volume      = 1.0;
    sp->MinDistance = 0.5;
}

void NpcHumanBase::PlaySoundEffect(std::string eventName)
{

    if (eventName.empty())return;

    if (pendingNetDeath) return;

    if (!soundPlayer) return;
    soundPlayer->SetSound(FmodEventInstance::Create(eventName));
    soundPlayer->Play();
}

// ---------------------------------------------------------------------------
// Damage / death
// ---------------------------------------------------------------------------

void NpcHumanBase::OnPointDamage(float Damage, vec3 Point, vec3 Direction,
                                  string bone, Entity* DamageCauser, Entity* Weapon)
{
    // The hit zone scales a point hit (headshots and so on).
    ApplyPointDamage(Damage * mesh->GetHitboxDamageMultiplier(bone), Point, Direction, bone, DamageCauser, Weapon);
}

void NpcHumanBase::OnRadialDamage(float Damage, vec3 Origin, Entity* DamageCauser, Entity* Weapon)
{
    // A blast hurts the whole body the same: the hit zone only tells the effects (blood, gore) where to act,
    // and that is the part of the body nearest to the blast.
    vec3 point = Position;
    const string bone = mesh->GetNearestHitboxBone(Origin, point);
    ApplyPointDamage(Damage, point, RadialDirection(Origin, point), bone, DamageCauser, Weapon);
}

void NpcHumanBase::ApplyPointDamage(float Damage, vec3 Point, vec3 Direction,
                                     string bone, Entity* DamageCauser, Entity* Weapon)
{
    if (IsDead())
    {
        // A corpse can still be shot to pieces.
        StealthGore::OnNpcPointDamage(this, Damage, Point, Direction, bone, DamageCauser, Weapon, false);
        return;
    }

    // Effects – run on every peer.
    GlobalParticleSystem::SpawnParticleAt("hit_flesh", Point,
        MathHelper::FindLookAtRotation(vec3(0), Direction), vec3(Damage / 20.0f));

    SoundPlayer::PlayOneshot("event:/NPC/General/FleshHit", 1,
                              Damage / 20.0f, false, Point);

    // Leg hit → ragdoll on every peer. Not while launched: the flight goes on.
    if (CanRagdollAlive() && !launch.IsLaunched())
    {
        if (bone == "calf_l" || bone == "calf_r" ||
            bone == "thigh_l" || bone == "thigh_r")
        {
            StartStunnedRagdoll();
        }
    }

    OnDamage(Damage, DamageCauser, Weapon);

    StealthGore::OnNpcPointDamage(this, Damage, Point, Direction, bone, DamageCauser, Weapon, true);

    // Broadcast to others – post-multiplier damage, bone for ragdoll check.
    NetPacket args(PacketType::RPC);
    args.WriteFloat(Damage);
    args.WriteString(bone);
    args.WriteVector3(Point);
    args.WriteVector3(Direction);
    args.WriteBool(DamageCauser != nullptr);
    SendRPC(static_cast<uint8_t>(NpcRPC::TakeDamage), args, RPCTarget::Others);
}

float NpcHumanBase::ScaleIncomingDamage(float damage)
{
    damage = ModifyIncomingDamage(damage);

    // A parry (or a broken poise) opens the enemy: it takes more damage while it is stunned. Not in the finisher stagger.
    if (IsStunned() && !finishable)
        damage *= LaunchTuning::StunDamageMultiplier;

    return damage;
}

void NpcHumanBase::OnDamage(float Damage, Entity* DamageCauser, Entity* Weapon)
{
    if (IsDead()) return;

    Damage = ScaleIncomingDamage(Damage);

    // Score only on the peer that has a local player.
    if (Player::Instance != nullptr)
        ScoreSystem::Instance().addScore(std::min(Damage, Health));

    const float healthBefore = Health;
    Health -= Damage;

    // The rest of the shot that staggered it (the pellets of a shotgun) does not take the finisher away.
    if (finishable && finishProtect.Wait())
        Health = std::max(Health, std::min(healthBefore, MaxHealth * LaunchTuning::FinishProtectHealthShare));

    if (Health < 2)
    {
        Health = 0;
    }

    if (DamageCauser != nullptr && Damage > 10)
    {
        controller.SetVelocity(controller.GetVelocity() / 2.0f);
        speed /= 2.0f;
        PlaySoundEffect(damageSoundPath);
    }

    if (Health <= 0)
    {
        NetPacket deathArgs(PacketType::RPC);
        SendRPC(static_cast<uint8_t>(NpcRPC::Death), deathArgs, RPCTarget::Others);
        Death();
    }
    else if (isOwned && !finishUsed && Health <= MaxHealth * LaunchTuning::FinishHealthShare)
    {
        BeginFinishable();
    }
}

void NpcHumanBase::Death()
{
    if (IsDead()) return;


    AiPerceptionSystem::RemoveObserver(observer);
    observer = nullptr;

    state = NpcState::Dead;

    mesh->StartRagdoll();
    mesh->SetAnimationPaused(true);
    mesh->RagdollPoseFollowStrength = 0;
    launch.Clear(controller);
    controller.SetVelocity(vec3(0));

    PlaySoundEffect(deathSoundPath);

    GetDebuffsList().clear();
    UpdateStatusWidgets();

    controller.Destroy();

    // Game-logic callbacks only on the local player's peer.
    if (Player::Instance != nullptr)
    {
        ScoreSystem::Instance().addScore(MaxHealth * 0.5f);
    }

    if(NetworkManager::IsServer())
        CallActionOnEntityWithId(OwnerId, "despawned");

    if (soundPlayer)
    {
        soundPlayer->DestroyWithDelay(3);
        soundPlayer = nullptr;
    }


    pendingNetDeath = false;

}

// Stun – owner originates it and broadcasts to others.
// Non-owners receive it via RPC and call Stun() directly (which won't
// re-broadcast since isOwned is false).
void NpcHumanBase::Stun()
{
    if (IsDead())    return;
    if (IsStunned()) return;

    state = NpcState::Stunned;
    mesh->PlayAnimation("stun");
    mesh->PullRootMotion();
    PlaySoundEffect(stunSoundPath);

    if (isOwned)
    {
        NetPacket args(PacketType::RPC);
        SendRPC(static_cast<uint8_t>(NpcRPC::Stun), args, RPCTarget::Others);
    }
}

// ---------------------------------------------------------------------------
// Ragdoll
// ---------------------------------------------------------------------------

void NpcHumanBase::StartStunnedRagdoll()
{
    if (IsDead()) return;

    if (!stunnedRagdoll)
    {
        mesh->RagdollPoseFollowStrength = 0.5f;
        mesh->StartRagdoll();
        stunnedRagdoll = true;

        // Only the owner broadcasts – it's the authoritative hit detector.
        if (isOwned)
        {
            NetPacket args(PacketType::RPC);
            SendRPC(static_cast<uint8_t>(NpcRPC::StunRagdoll), args, RPCTarget::Others);
        }
    }

    stunnedRagdollDelay.AddDelay(2.0f);
}

void NpcHumanBase::UpdateStunnedReturn()
{
    if (!stunnedRagdoll) return;

    Body* pelvisBody = mesh->FindHitboxByName("pelvis");
    vec3  pelvisPos  = FromPhysics(pelvisBody->GetPosition());

    controller.SetVelocity(vec3(0, controller.GetVelocity().y, 0));
    Position = pelvisPos + vec3(0, 1.5f, 0);
    controller.SetPosition(Position);
    controller.SetVelocity(vec3());

    if (stunnedRagdollDelay.Wait()) return;

    bool hitsGround = Physics::LineTrace(
        pelvisPos, pelvisPos - vec3(0, 0.5f, 0), BodyType::World).hasHit;

    if (hitsGround || pelvisBody->GetLinearVelocity().Length() < 0.1f)
    {
        StartReturnFromRagdoll();
        stunnedRagdoll = false;
    }
    else
    {
        stunnedRagdollDelay.AddDelay(0.3f + RandomHelper::RandomFloat() * 0.2f);
    }
}

void NpcHumanBase::StartReturnFromRagdoll()
{
    if (!mesh->InRagdoll) return;

    mesh->UpdateHitboxes();

    vec3 pelvisPos = MathHelper::DecomposeMatrix(mesh->GetBoneMatrixWorld("pelvis")).Position;
    vec3 spinePos  = MathHelper::DecomposeMatrix(mesh->GetBoneMatrixWorld("spine_03")).Position;

    ragdollPose = mesh->GetAnimationPose();

    bool onFront = MathHelper::GetUpVector(
        MathHelper::DecomposeMatrix(mesh->GetBoneMatrixWorld("pelvis")).Rotation).y > 0;

    getFromRagdollAnimation->PlayAnimation(onFront ? "front" : "back", false, 0);

    auto pelvisTransformWorld = MathHelper::DecomposeMatrix(mesh->GetBoneMatrixWorld("pelvis"));
    Position = pelvisTransformWorld.Position + vec3(0, 1.0f, 0);
    controller.SetPosition(Position);

    float oldRot = mesh->Rotation.y;

    if (onFront)
        mesh->Rotation = vec3(0, MathHelper::FindLookAtRotation(pelvisPos, spinePos).y, 0);
    else
        mesh->Rotation = vec3(0, MathHelper::FindLookAtRotation(spinePos, pelvisPos).y, 0);

    movingDirection = MathHelper::GetForwardVector(mesh->Rotation);

    auto pelvisTransform = MathHelper::DecomposeMatrix(ragdollPose.boneTransforms["pelvis"]);
    pelvisTransform.Position = vec3(0, 3.0f, 0);
    pelvisTransform.RotationQuaternion =
        MathHelper::GetRotationQuaternion(vec3(0, oldRot - mesh->Rotation.y, 0))
        * pelvisTransform.RotationQuaternion;
    ragdollPose.boneTransforms["pelvis"] = pelvisTransform.ToMatrix();

    ragdollPelvisWorldPos = pelvisPos;
    pelvisBlendTimer      = 0.0f;

    mesh->StopRagdoll();
    mesh->PasteAnimationPose(ragdollPose);

    returningFromRagdoll = true;
    movingDirection      = MathHelper::GetForwardVector(mesh->Rotation);
    desiredDirection     = movingDirection;

    mesh->StopAnimation();

    // Only the owner decides when to start recovery (via UpdateStunnedReturn).
    if (isOwned)
    {
        NetPacket args(PacketType::RPC);
        SendRPC(static_cast<uint8_t>(NpcRPC::ReturnFromRagdoll), args, RPCTarget::Others);
    }
}

void NpcHumanBase::UpdateReturnFromRagdoll()
{
    if (stunnedRagdollDelay.Wait()) return;
    if (!returningFromRagdoll) return;

    controller.SetVelocity(vec3(0, controller.GetVelocity().y, 0));

    getFromRagdollAnimation->Update(ModifyAnimationSpeed(1.0f));

    auto meshPose = mesh->GetAnimationPose();

    float blendInTime  = 0.5f;
    float blendOutTime = 0.7f;

    float lerpProgressFromStart =
        1.0f - ((blendInTime - getFromRagdollAnimation->GetAnimationTime()) / blendInTime);
    lerpProgressFromStart = saturate(lerpProgressFromStart);

    auto animationPose = getFromRagdollAnimation->GetAnimationPose();
    auto newPose = AnimationPose::Lerp(animationPose, ragdollPose, 1.0f - lerpProgressFromStart);

    float lerpProgressFromEnd =
        ((blendOutTime - (getFromRagdollAnimation->GetAnimationDuration()
                          - getFromRagdollAnimation->GetAnimationTime())) / blendOutTime);
    newPose = AnimationPose::Lerp(meshPose, newPose, 1.0f - lerpProgressFromEnd);

    mesh->PasteAnimationPose(newPose);

    if (pelvisBlendTimer < 0.5f)
    {
        pelvisBlendTimer += Time::DeltaTimeF;
        float t = saturate(pelvisBlendTimer / 0.5f);
        vec3 animPelvisWorldPos =
            MathHelper::DecomposeMatrix(mesh->GetBoneMatrixWorld("pelvis")).Position;
        vec3 targetPelvisWorldPos = mix(ragdollPelvisWorldPos, animPelvisWorldPos, t);
        mesh->Position += targetPelvisWorldPos - animPelvisWorldPos;
    }

    if (!getFromRagdollAnimation->IsAnimationPlaying())
    {
        returningFromRagdoll = false;
        stunnedRagdoll       = false;
        if (state == NpcState::Stunned)
            state = NpcState::Idle;
        mesh->PlayAnimation("run", true, 0.5f);
        speed = maxSpeed;
    }
}

// ---------------------------------------------------------------------------
// Flee
// ---------------------------------------------------------------------------

void NpcHumanBase::UpdateFleeTarget()
{
    if (!resolvedTarget) return;
    if (!fleeSearchDelay.Wait())
    {
        auto path = NavigationSystem::FindFleePath(Position, resolvedTarget->Position);
        if (!path.empty())
        {
            pathFollow.UpdateStartAndTarget(Position, path[path.size() - 1]);
            pathFollow.TryPerform();
        }
        fleeSearchDelay.AddDelay(0.2f);
    }
}

// ---------------------------------------------------------------------------
// Non-owner animation mirror
// ---------------------------------------------------------------------------

void NpcHumanBase::UpdateNonOwnerAnimation()
{
    if (IsDead() || IsStunned() || stunnedRagdoll || returningFromRagdoll) return;
    if (IsAttacking()) return;

    auto animName = mesh->GetAnimationName();

    if (!resolvedTarget || IsIdle())
    {
        if (animName != "idle") mesh->PlayAnimation("idle", true, 0.5f);
    }
    else if (speed > 0.1f)
    {
        if (animName != "run") mesh->PlayAnimation("run", true, 0.5f);
    }
    else
    {
        if (animName != "idle") mesh->PlayAnimation("idle", true, 0.5f);
    }
}

// ---------------------------------------------------------------------------
// Network – snapshot
// ---------------------------------------------------------------------------

void NpcHumanBase::NetSerialize(NetPacket& packet)
{
    packet.WriteVector3(Position);
    packet.WriteVector3(mesh->Rotation);
    packet.WriteVector3(movingDirection);
    packet.WriteFloat(speed);
    packet.WriteFloat(Health);
    packet.WriteUInt8(static_cast<uint8_t>(state));
    packet.WriteBool(stunnedRagdoll);
    packet.WriteBool(returningFromRagdoll);
    currentTarget.Write(packet);
    packet.WriteFloat(targetSwitchTimer);
}

void NpcHumanBase::NetDeserialize(NetPacket& packet)
{
    vec3     remotePos     = packet.ReadVector3();
    vec3     remoteRot     = packet.ReadVector3();
    vec3     remoteMoveDir = packet.ReadVector3();
    float    remoteSpeed   = packet.ReadFloat();
    float    remoteHealth  = packet.ReadFloat();
    NpcState remoteState   = static_cast<NpcState>(packet.ReadUInt8());
    bool     remoteStunRag = packet.ReadBool();
    bool     remoteReturn  = packet.ReadBool();
    EntityHandle remoteTarget      = EntityHandle::Read(packet);
    float        remoteSwitchTimer = packet.ReadFloat();

    Position = remotePos;

    // Owner discards snapshots from the previous owner (in-flight after transfer).
    if (isOwned) return;

    controller.SetPosition(Position);
    mesh->Rotation  = remoteRot;
    movingDirection = remoteMoveDir;
    speed           = remoteSpeed;
    Health          = remoteHealth;

    if (remoteTarget != currentTarget)
    {
        currentTarget     = remoteTarget;
        targetSwitchTimer = remoteSwitchTimer;
    }
    else
    {
        targetSwitchTimer = remoteSwitchTimer;
    }

    // Death is the only state transition the snapshot triggers directly –
    // it's needed for late joiners who missed the Death RPC.
    if (remoteState == NpcState::Dead && !IsDead())
    {

        pendingNetDeath = true;
        return;
    }

    if (!IsDead())
    {
        // Don't overwrite transient ragdoll/stun states with a stale value.
        bool inTransientState = stunnedRagdoll || returningFromRagdoll;
        if (!inTransientState)
            state = remoteState;

        if (remoteStunRag && !stunnedRagdoll)
            StartStunnedRagdoll();

        if (remoteReturn && !returningFromRagdoll)
            StartReturnFromRagdoll();
    }
}

// ---------------------------------------------------------------------------
// Network – RPCs
// ---------------------------------------------------------------------------

void NpcHumanBase::OnRPC(uint8_t rpcId, NetPacket& args)
{
    switch (static_cast<NpcRPC>(rpcId))
    {
        case NpcRPC::TakeDamage:
        {
            float  damage    = args.ReadFloat();
            string bone      = args.ReadString();
            vec3   point     = args.ReadVector3();
            vec3   direction = args.ReadVector3();
            bool   hasCauser = args.ReadBool();

            if (IsDead()) break;

            // damage is already post-multiplier – do NOT re-multiply.
            GlobalParticleSystem::SpawnParticleAt("hit_flesh", point,
                MathHelper::FindLookAtRotation(vec3(0), direction), vec3(damage / 10.0f));
            GlobalParticleSystem::SpawnParticleAt("hit_flesh", point,
                MathHelper::FindLookAtRotation(direction, vec3(0)), vec3(damage / 10.0f));
            SoundPlayer::PlayOneshot("event:/NPC/General/FleshHit", 1,
                                      damage / 20.0f, false, point);

            if (CanRagdollAlive() &&
                (bone == "calf_l" || bone == "calf_r" ||
                 bone == "thigh_l" || bone == "thigh_r"))
            {
                StartStunnedRagdoll();
            }

            OnDamage(damage, hasCauser ? this : nullptr);

            // The weapon is not sent over the network: the other peers show the default wound for the hit.
            StealthGore::OnNpcPointDamage(this, damage, point, direction, bone, nullptr, nullptr, true);
            break;
        }

        case NpcRPC::Death:
            Death();
            break;

        case NpcRPC::Attack:
            if (!isOwned) Attack();
            break;

        case NpcRPC::Stun:
            Stun();
            break;

        case NpcRPC::StunRagdoll:
            StartStunnedRagdoll();
            break;

        case NpcRPC::ReturnFromRagdoll:
            StartReturnFromRagdoll();
            break;

        case NpcRPC::SetTarget:
        {
            EntityHandle t = EntityHandle::Read(args);
            currentTarget     = t;
            targetSwitchTimer = TARGET_SWITCH_COOLDOWN;
            break;
        }

        default:
            break;
    }
}

void NpcHumanBase::LateUpdate()
{

    if (pendingNetDeath && numUpdates>2)
    {
        Death();
    }

    UpdateFinishable();
    UpdateGlow();
    UpdateThrown();
    UpdateBowling();

    controller.allowSleep = state == NpcState::Idle && !launch.IsLaunched();

    launch.DrawDebug(Position);

    numUpdates++;
}

// ---------------------------------------------------------------------------
// Launched
// ---------------------------------------------------------------------------

bool NpcHumanBase::CanBeLaunched() const
{
    if (IsDead() || stunnedRagdoll || returningFromRagdoll)
        return false;

    // A heavy that is already flying can be juggled: its poise may recover in the air, its footing does not.
    if (GetLaunchResistance() <= 0.0f || launch.IsLaunched())
        return true;

    // Only a full poise break staggers it (PoiseBreakDebuff calls Stun); poise damage alone is not enough.
    return IsStunned();
}

bool NpcHumanBase::BeginLaunch()
{
    if (!isOwned || !CanBeLaunched())
        return false;

    // The attack or stun it was in ends here; the AI picks up again after the landing.
    if (IsAttacking() || IsStunned())
        state = NpcState::Idle;

    OnLaunched();
    bowling = false;

    mesh->PullRootMotion();   // a root-motion clip would zero the horizontal flight velocity
    mesh->PlayAnimation("idle", true, 0.2f);
    speed = 0.0f;

    return true;
}

void NpcHumanBase::Launch(const vec3& velocity, float hangScale, float liftScale, float ceiling)
{
    if (BeginLaunch())
        launch.ApplyFlight(controller, velocity, hangScale, liftScale, ceiling);
}

void NpcHumanBase::LaunchBallistic(const vec3& velocity, float gravityScale)
{
    if (BeginLaunch())
        launch.ApplyEnemyBallistic(controller, velocity, gravityScale);
}

void NpcHumanBase::UpdateBowling()
{
    if (!bowling) return;

    if (!isOwned || IsDead() || !launch.IsLaunched())
    {
        bowling = false;
        return;
    }

    // Judged on the way ahead: the next physics step stops the two bodies against each other, and the speed is gone then.
    const vec3 motion = launch.GetMotion();
    const float motionSpeed = glm::length(motion);
    if (motionSpeed < LaunchTuning::BowlingMinSpeed) return;

    const float ahead = motionSpeed * Time::DeltaTimeF;

    for (NpcHumanBase* other : LaunchBlast::FindEnemies(Position, LaunchTuning::BowlingContactDistance + 1.0f + ahead, this))
    {
        // Two enemies thrown together do not set each other off.
        if (other->bowling) continue;

        const vec3 toOther = other->Position - Position;
        const float along = glm::dot(toOther, motion) / motionSpeed;
        if (along <= 0.0f) continue;   // moving away from it

        const vec3 gap = toOther - motion / motionSpeed * std::min(along, ahead);
        if (glm::length(MathHelper::XZ(gap)) > LaunchTuning::BowlingContactDistance || std::abs(gap.y) > 2.0f) continue;

        BowlInto(other, motion);
        return;
    }
}

void NpcHumanBase::BowlInto(NpcHumanBase* other, const vec3& motion)
{
    bowling = false;

    const vec3 center = (Position + other->Position) * 0.5f;

    // The damage first: a hit this hard also slows its target, and the dead are not thrown any more.
    for (NpcHumanBase* npc : LaunchBlast::FindEnemies(center, LaunchTuning::BowlingRadius, this))
    {
        LaunchBlast::Damage(npc, LaunchTuning::BowlingDamage);
        LaunchBlast::Throw(npc, center, motion, LaunchTuning::BowlingSpeed, LaunchTuning::BowlingUpSpeed);
    }

    LaunchBlast::Damage(this, LaunchTuning::BowlingDamage);
    LaunchBlast::Throw(this, center, -motion, LaunchTuning::BowlingSelfBackSpeed, LaunchTuning::BowlingSelfUpSpeed);

    LaunchBlast::ShowPop(center, LaunchTuning::BowlingRadius);
    Time::AddTimeScaleEffect(LaunchTuning::BowlingHitStopTime, LaunchTuning::KickHitStopScale, true, "bowling", 0.0f, LaunchTuning::KickHitStopBlendOut);
}

// ---------------------------------------------------------------------------
// Finisher
// ---------------------------------------------------------------------------

void NpcHumanBase::BeginFinishable()
{
    finishable     = true;
    finishUsed     = true;
    finishTimeLeft = LaunchTuning::FinishTime;
    finishProtect.AddDelay(LaunchTuning::FinishProtectTime);
}

float NpcHumanBase::GetStaggerClipSpeed() const
{
    if (!IsFinishable() || !IsStunned() || mesh->GetAnimationName() != "stun") return 1.0f;

    const float slowAt = LaunchTuning::StaggerSlowAt;
    const float holdAt = LaunchTuning::StaggerHoldAt;
    const float at = mesh->GetAnimationTime() / std::max(mesh->GetAnimationDuration(), 0.01f);

    if (at <= slowAt) return 1.0f;
    if (at >= holdAt) return 0.0f;
    return std::max((holdAt - at) / (holdAt - slowAt), LaunchTuning::StaggerCreepSpeed);
}

void NpcHumanBase::UpdateFinishable()
{
    if (!finishable) return;

    if (IsDead() || !isOwned)
    {
        finishable = false;
        return;
    }

    // On the ground in a ragdoll or in the air it can be kicked too, but its time only runs while it stands and staggers.
    if (stunnedRagdoll || returningFromRagdoll || launch.IsLaunched()) return;

    if (!IsStunned())
    {
        Stun();   // ends whatever it was doing (the subclasses drop their attack)
    }
    else if (mesh->GetAnimationName() == "stun"
        && mesh->GetAnimationTime() > mesh->GetAnimationDuration() * (LaunchTuning::StaggerHoldAt + 0.05f))
    {
        // It was already stunned (a parry) and is past the pose it waits in: it reels once more.
        RestartStun();
    }

    finishTimeLeft -= Time::DeltaTimeF;
    if (finishTimeLeft > 0.0f) return;

    // Missed: the rest of the stun clip plays (it recovers), then it goes on fighting. It will not stagger like this again.
    finishable = false;
}

void NpcHumanBase::UpdateGlow()
{
    // Placeholder look: the enemy's rim light takes another color.
    const bool showFinishable = IsFinishable();
    const ThrowMark mark = IsDead() ? ThrowMark::None : throwMark;
    throwMark = ThrowMark::None;   // set again every frame it is aimed at

    if (showFinishable == shownFinishable && mark == shownMark) return;

    const bool wasShown = shownFinishable || shownMark != ThrowMark::None;
    shownFinishable = showFinishable;
    shownMark = mark;

    vec4& rim = mesh->MeshCustomShaderParams["rim_color"];
    if (!wasShown)
        rimColor = rim;

    if (mark == ThrowMark::Kill)
        rim = vec4(10.0f, 0.2f, 0.2f, 1.0f);   // red: the body would kill it
    else if (mark == ThrowMark::Hit)
        rim = vec4(8.0f, 8.0f, 8.0f, 1.0f);    // white: the body would hit it
    else if (showFinishable)
        rim = vec4(10.0f, 4.0f, 0.0f, 1.0f);   // orange: it can be kicked
    else
        rim = rimColor;
}

vec3 NpcHumanBase::GetBodyCenter() const
{
    if (mesh->InRagdoll)
    {
        if (Body* hips = FindHips())
            return FromPhysics(hips->GetPosition());
    }
    return Position;
}

Body* NpcHumanBase::FindHips() const
{
    if (Body* pelvis = mesh->FindHitboxByName("pelvis"))
        return pelvis;

    return mesh->FindHitboxByName("mixamorig:Hips");
}

void NpcHumanBase::ThrowAsRagdoll(const vec3& velocity)
{
    if (!isOwned || IsDead()) return;

    if (Player::Instance != nullptr)
        ScoreSystem::Instance().addScore(Health);

    Health = 0;

    NetPacket deathArgs(PacketType::RPC);
    SendRPC(static_cast<uint8_t>(NpcRPC::Death), deathArgs, RPCTarget::Others);
    Death();   // starts the ragdoll

    SetRagdollVelocity(velocity, LaunchTuning::ThrowGravityScale, LaunchTuning::ThrowSpin);

    // The ragdoll bodies are damped so strongly that a limb stops turning at once: not in the flight.
    for (Body* body : mesh->hitboxBodies)
    {
        ragdollAngularDamping = body->GetMotionProperties()->GetAngularDamping();
        body->GetMotionProperties()->SetAngularDamping(LaunchTuning::ThrowAngularDamping);
    }

    thrown     = true;
    thrownTime = 0.0f;
    thrownFrom = GetBodyCenter();
    thrownHits.clear();
}

void NpcHumanBase::SetRagdollVelocity(const vec3& velocity, float gravityScale, float spin)
{
    const vec3 center = GetBodyCenter();
    const vec3 flat = MathHelper::XZ(velocity);
    const float flatSpeed = glm::length(flat);

    // Around the axis that tips the head the way it flies: it was hit in the chest, the legs follow.
    const vec3 angular = flatSpeed > 0.01f ? glm::cross(vec3(0.0f, 1.0f, 0.0f), flat / flatSpeed) * spin : vec3(0.0f);

    std::vector<Body*> torso, limbs;
    GetRagdollParts(torso, limbs);

    // What the limbs lack the torso has more, so the body as a whole gets exactly this velocity.
    const vec3 limbLag = torso.empty() ? vec3(0.0f) : velocity * LaunchTuning::RagdollLimbLag;
    const vec3 torsoLead = torso.empty() ? vec3(0.0f) : limbLag * (float(limbs.size()) / float(torso.size()));

    const auto push = [&](Body* body, const vec3& extraVelocity, const vec3& extraSpin)
    {
        Physics::Activate(body);
        Physics::SetGravityFactor(body, gravityScale);
        Physics::SetLinearVelocity(body, velocity + extraVelocity + glm::cross(angular, FromPhysics(body->GetPosition()) - center));
        Physics::SetAngularVelocity(body, angular + extraSpin);
    };

    for (Body* body : torso)
        push(body, torsoLead, vec3(0.0f));
    for (Body* body : limbs)
        push(body, -limbLag, RandomHelper::RandomPosition(LaunchTuning::RagdollLimbSpin));
}

void NpcHumanBase::GetRagdollParts(std::vector<Body*>& torso, std::vector<Body*>& limbs) const
{
    for (Body* body : mesh->hitboxBodies)
    {
        const std::string& bone = Physics::GetBodyData(body)->hitboxName;
        if (!mesh->IsHitboxActive(bone)) continue;   // a severed part

        // pelvis, spine_01, spine_f..., and mixamorig:Hips, mixamorig:Spine2 of the knight.
        const bool isTorso = bone.find("pelvis") != std::string::npos || bone.find("spine") != std::string::npos
            || bone.find("Hips") != std::string::npos || bone.find("Spine") != std::string::npos;
        (isTorso ? torso : limbs).push_back(body);
    }
}

void NpcHumanBase::TrailLimbs(float dt)
{
    std::vector<Body*> torso, limbs;
    GetRagdollParts(torso, limbs);
    if (torso.empty() || limbs.empty()) return;

    vec3 velocity = vec3(0.0f);
    for (Body* body : torso) velocity += FromPhysics(body->GetLinearVelocity());
    for (Body* body : limbs) velocity += FromPhysics(body->GetLinearVelocity());
    velocity /= float(torso.size() + limbs.size());

    // Like air drag on the limbs alone. The torso is pushed on by as much in total, so the flight keeps its speed and path.
    const vec3 drag = velocity * (LaunchTuning::ThrowLimbDrag * dt);
    const vec3 lead = drag * (float(limbs.size()) / float(torso.size()));

    for (Body* body : limbs) Physics::SetLinearVelocity(body, FromPhysics(body->GetLinearVelocity()) - drag);
    for (Body* body : torso) Physics::SetLinearVelocity(body, FromPhysics(body->GetLinearVelocity()) + lead);
}

void NpcHumanBase::UpdateThrown()
{
    if (!thrown) return;

    const float dt = Time::DeltaTimeF;
    if (dt <= 0.0f) return;   // paused
    thrownTime += dt;

    Body* hips = FindHips();
    if (hips == nullptr)
    {
        EndThrown();
        return;
    }

    TrailLimbs(dt);

    const vec3 from = thrownFrom;
    const vec3 to = FromPhysics(hips->GetPosition());
    const vec3 velocity = FromPhysics(hips->GetLinearVelocity());
    thrownFrom = to;

    // Every enemy along the way of this frame. The body goes on, a little slower after each one.
    const vec3 path = to - from;
    const vec3 flatPath = MathHelper::XZ(path);
    const float flatLengthSquared = glm::dot(flatPath, flatPath);
    const float reach = LaunchTuning::ThrowHitRadius;

    float speedScale = 1.0f;

    for (NpcHumanBase* other : LaunchBlast::FindEnemies((from + to) * 0.5f, glm::length(path) * 0.5f + reach + 1.0f, this))
    {
        const EntityHandle handle = EntityHandle::FromEntity(other);
        if (std::find(thrownHits.begin(), thrownHits.end(), handle) != thrownHits.end()) continue;   // once per throw

        const vec3 toOther = MathHelper::XZ(other->Position - from);
        if (glm::dot(toOther, MathHelper::XZ(velocity)) <= 0.0f) continue;   // it stands behind the body

        const float at = flatLengthSquared > 0.0001f ? std::clamp(glm::dot(toOther, flatPath) / flatLengthSquared, 0.0f, 1.0f) : 0.0f;
        const vec3 gap = other->Position - (from + path * at);
        if (glm::length(MathHelper::XZ(gap)) > reach || std::abs(gap.y) > LaunchTuning::ThrowHitHalfHeight) continue;

        thrownHits.push_back(handle);
        speedScale *= LaunchTuning::ThrowAfterHitSpeedScale;
        other->HitByThrownBody(GetThrowDamage(), velocity);
    }

    if (speedScale < 1.0f)
    {
        for (Body* body : mesh->hitboxBodies)
        {
            if (mesh->IsHitboxActive(Physics::GetBodyData(body)->hitboxName))
                Physics::SetLinearVelocity(body, FromPhysics(body->GetLinearVelocity()) * speedScale);
        }

        Time::AddTimeScaleEffect(LaunchTuning::ThrowHitStopTime, LaunchTuning::KickHitStopScale, true, "body_hit", 0.0f, LaunchTuning::KickHitStopBlendOut);
    }

    // Lying around or too slow to hurt anyone: only a corpse from here.
    if (thrownTime > LaunchTuning::ThrowMaxTime || (thrownTime > 0.1f && glm::length(velocity) * speedScale < LaunchTuning::ThrowMinSpeed))
        EndThrown();
}

void NpcHumanBase::EndThrown()
{
    thrown = false;

    for (Body* body : mesh->hitboxBodies)
    {
        body->GetMotionProperties()->SetAngularDamping(ragdollAngularDamping);
        if (!mesh->IsHitboxActive(Physics::GetBodyData(body)->hitboxName)) continue;

        Physics::SetGravityFactor(body, 1.0f);
    }
}

void NpcHumanBase::RestartStun()
{
    mesh->PlayAnimation("stun", false, 0.2f);
    mesh->PullRootMotion();
}

void NpcHumanBase::HitByThrownBody(float damage, const vec3& velocity)
{
    if (!isOwned || IsDead()) return;

    const vec3 flat = MathHelper::XZ(velocity);
    const float flatSpeed = glm::length(flat);
    const vec3 direction = flatSpeed > 0.01f ? flat / flatSpeed : vec3(0.0f);

    GlobalParticleSystem::SpawnParticleAt("hit_flesh", Position + vec3(0, 0.3f, 0),
        MathHelper::FindLookAtRotation(vec3(0), velocity), vec3(2.0f));
    SoundPlayer::PlayOneshot("event:/NPC/General/FleshHit", 1, 2.0f, false, Position);

    // A staggering (finishable) enemy is finished by the body, whatever the damage.
    if (finishable)
    {
        finishProtect.AddDelay(-1.0f);
        damage = std::max(damage, MaxHealth);
    }

    // Plain damage: a body does not cut (no gore).
    OnDamage(damage, Player::Instance, nullptr);

    const vec3 push = direction * LaunchTuning::ThrowVictimSpeed + vec3(0.0f, LaunchTuning::ThrowVictimUpSpeed, 0.0f);

    if (IsDead())
    {
        SetRagdollVelocity(push, 1.0f, LaunchTuning::ThrowSpin);
        return;
    }

    if (!CanRagdollAlive())
    {
        // Living ragdolls are off, or it has no way to get up from one (dogs, knights): it is stunned instead.
        // Always: an ordinary stun that is already running starts over (the finisher stagger just goes on).
        if (!IsStunned())
            Stun();
        else if (!finishable)
            RestartStun();
        return;
    }

    // Knocked off its feet; it gets up by itself. Its attack and its flight end here.
    if (IsAttacking())
        state = NpcState::Idle;
    OnLaunched();
    launch.Clear(controller);
    StartStunnedRagdoll();
    SetRagdollVelocity(push, 1.0f, LaunchTuning::ThrowSpin);
}

// ---------------------------------------------------------------------------
// Save-game serialization
// ---------------------------------------------------------------------------

void NpcHumanBase::Serialize(json& target)
{
    Entity::Serialize(target);

    animationStateSaveData           = mesh->GetAnimationState();
    Rotation                         = mesh->Rotation;
    getFromRagdollAnimationSaveState = getFromRagdollAnimation->GetAnimationState();

    uint8_t stateVal = static_cast<uint8_t>(state);
    SERIALIZE_FIELD(target, Rotation);
    SERIALIZE_FIELD(target, desiredDirection);
    SERIALIZE_FIELD(target, movingDirection);
    SERIALIZE_FIELD(target, speed);
    SERIALIZE_FIELD(target, stateVal);
    SERIALIZE_FIELD(target, animationStateSaveData);
    SERIALIZE_FIELD(target, stunnedRagdoll);
    SERIALIZE_FIELD(target, returningFromRagdoll);
    SERIALIZE_FIELD(target, inAttackDelay);

    auto debuffsJson = SerializeDebuffs();
    SERIALIZE_FIELD(target, debuffsJson);

    StealthGore::Serialize(this, target);

    SERIALIZE_FIELD(target, stunnedRagdollDelay);
    SERIALIZE_FIELD(target, ragdollPose);
    SERIALIZE_FIELD(target, getFromRagdollAnimationSaveState);
    SERIALIZE_FIELD(target, ragdollPelvisWorldPos);
    SERIALIZE_FIELD(target, pelvisBlendTimer);

    // Serialize EntityHandle
    bool   handleNetworked = currentTarget.isNetworked;
    uint64_t handleNetId   = currentTarget.networkId;
    string   handleEntId   = currentTarget.entityId;
    SERIALIZE_FIELD(target, handleNetworked);
    SERIALIZE_FIELD(target, handleNetId);
    SERIALIZE_FIELD(target, handleEntId);
}

void NpcHumanBase::Deserialize(json& source)
{
    Entity::Deserialize(source);

    launch.Clear(controller);   // never saved: a loaded enemy is not launched (and its controller gets its gravity back)
    finishable = false;         // nor finishable
    finishUsed = false;
    thrown     = false;

    DESERIALIZE_FIELD(source, Rotation);
    DESERIALIZE_FIELD(source, desiredDirection);
    DESERIALIZE_FIELD(source, movingDirection);
    DESERIALIZE_FIELD(source, speed);

    uint8_t stateVal = 0;
    DESERIALIZE_FIELD(source, stateVal);
    state = static_cast<NpcState>(stateVal);

    DESERIALIZE_FIELD(source, animationStateSaveData);
    DESERIALIZE_FIELD(source, stunnedRagdoll);
    DESERIALIZE_FIELD(source, returningFromRagdoll);
    DESERIALIZE_FIELD(source, inAttackDelay);

    json debuffsJson;
    DESERIALIZE_FIELD(source, debuffsJson);
    DeserializeDebuffs(debuffsJson);

    StealthGore::Deserialize(this, source);

    DESERIALIZE_FIELD(source, stunnedRagdollDelay);
    DESERIALIZE_FIELD(source, ragdollPose);
    DESERIALIZE_FIELD(source, getFromRagdollAnimationSaveState);

    controller.SetPosition(Position);

    if (IsDead())
    {
        controller.Destroy();
        if (soundPlayer) { soundPlayer->Destroy(); soundPlayer = nullptr; }
    }

    mesh->Rotation = Rotation;
    mesh->SetAnimationState(animationStateSaveData);
    mesh->Update(0);
    mesh->PullRootMotion();

    if (returningFromRagdoll)
        getFromRagdollAnimation->SetAnimationState(getFromRagdollAnimationSaveState);

    DESERIALIZE_FIELD(source, ragdollPelvisWorldPos);
    DESERIALIZE_FIELD(source, pelvisBlendTimer);

    bool   handleNetworked = false;
    uint64_t handleNetId   = 0;
    string   handleEntId   = {};
    DESERIALIZE_FIELD(source, handleNetworked);
    DESERIALIZE_FIELD(source, handleNetId);
    DESERIALIZE_FIELD(source, handleEntId);
    currentTarget.isNetworked = handleNetworked;
    currentTarget.networkId   = handleNetId;
    currentTarget.entityId    = handleEntId;
}

// ---------------------------------------------------------------------------
// Misc
// ---------------------------------------------------------------------------

void NpcHumanBase::UpdateStatusWidgets()
{
    statusWidget->Position = mesh->Position + WorldOrientationManager::GetUpVector() * 2.0f;
    statusWidget->TwoSided = true;

    statusWidget->Visible  = !IsDead() && (widgetVisible || IsFinishable());

    if (statusWidget->Visible)
    {
        statusWidget->Update();
    }
}

void NpcHumanBase::UpdateDebugUI()
{
    ImGui::Begin(("NpcHuman Debug: " + Id).c_str());
    ImGui::Text(("Health: " + std::to_string(Health)).c_str());
    ImGui::Text(GetDebuffsDebugInfo().c_str());
    ImGui::End();
}

void NpcHumanBase::LoadAssets()
{
    Entity::LoadAssets();
    StealthGore::LoadAssets();
    getFromRagdollAnimation->LoadFromFile("GameData/animations/npc/standUp.glb");
    DebuffFactory::Instance().PreloadAssets();   // the icons of the debuff row over the head (UiNpcDebuffs)
}

void NpcHumanBase::Destroy()
{
    Entity::Destroy();
    mesh->ClearHitboxes();
}

void NpcHumanBase::FromData(EntityData data) { Entity::FromData(data); }

void NpcHumanBase::OnAction(std::string action)
{
    if (action == "triggerOnPlayer" && Player::Instance != nullptr)
    {
        // Trigger volumes fire on the server. Player::Instance here is the
        // server's local player. Find its RemotePlayer NetworkedEntity so we
        // can build a proper networked handle.
        auto* ne = dynamic_cast<NetworkedEntity*>(Player::Instance);
        if (ne)
            ApplyTarget(EntityHandle::FromNetworked(ne->networkId));
        else
        {
            // Non-networked local player – use entity string Id (server-only).
            ApplyTarget(EntityHandle::FromEntity(Player::Instance));
        }
    }
}
