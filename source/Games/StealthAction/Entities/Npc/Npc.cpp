#include "Npc.h"

#include <Physics.h>
#include <SoundSystem/FmodEventInstance.h>

#include <imgui/imgui.h>


#include "../Player/Player.hpp"

#include "Animators/NpcDogAnimator.h"
#include "Animators/NpcHybridAnimator.h"
#include "Brain/Skills/SkillConfront.h"
#include "Brain/Skills/SkillFight.h"
#include "Brain/Mind/NpcSounds.h"
#include "NpcPerf.h"
#include <Entities/Player/Weapons/Projectiles/ThrownProjectileBase.h>
#include "Director/NpcDirector.h"

#include <LevelObjectFactory.h>

#include <algorithm>
#include <sstream>

namespace
{
	// The map classes: the names maps, saves and the schedule tables spawn NPCs by, and the profile each one stands for. "npc"
	// is the plain class (its profile is the map's `profile` key, guard when there is none).
	struct MapClass
	{
		const char* className;
		const char* profile;
	};

	constexpr MapClass MapClasses[] =
	{
		{ "npc", "guard" },
		{ "npc_guard", "guard" },
		{ "npc_guard_melee", "swordsman" },
		{ "npc_guard_hybrid", "watchman" },
		{ "npc_officer", "officer" },
		{ "npc_civilian", "civilian" },
	};

	const char* ProfileOfClass(const std::string& className)
	{
		for (const MapClass& entry : MapClasses)
		{
			if (className == entry.className)
				return entry.profile;
		}
		return "guard";
	}

	struct MapClassRegistrator
	{
		MapClassRegistrator()
		{
			for (const MapClass& entry : MapClasses)
				LevelObjectFactory::instance().registerType(entry.className, []() -> Entity* { return new Npc(); });
		}
	};

	const MapClassRegistrator mapClassRegistrator;

	// The words of a map key ("kitchen cellar").
	std::vector<std::string> Words(const std::string& text)
	{
		std::vector<std::string> words;
		std::istringstream stream(text);
		for (std::string word; stream >> word;)
			words.push_back(word);
		return words;
	}

	// What a hit of this kind of weapon leaves a body dead of (the weapon entity is what the hit says it was).
	NpcBodyCause CauseOf(const Entity* weapon)
	{
		if (weapon == nullptr) return NpcBodyCause::Unknown;

		const std::string& name = weapon->ClassName;
		if (name == "explosion") return NpcBodyCause::Explosion;
		if (name.rfind("molotov", 0) == 0) return NpcBodyCause::Fire;
		if (name == "bullet") return NpcBodyCause::Gun;
		if (name.rfind("weapon_", 0) == 0) return NpcBodyCause::Blade;
		return NpcBodyCause::Unknown;
	}
}

Npc::Npc() : NpcBase(), body(*this)
{
	animator = std::make_unique<NpcHybridAnimator>(this);
}

// The profile of this NPC and what follows from it. Safe to call again.
void Npc::ResolveProfile()
{
	if (profileId.empty())
		profileId = ProfileOfClass(ClassName);

	if (profile != nullptr && profile->id == profileId) return;

	profile = &NpcProfile::Get(profileId);

	modelPath = profile->model;

	if (profile->animator == "dog")
		animator = std::make_unique<NpcDogAnimator>(this);

	const std::string& faction = factionKey.empty() ? profile->faction : factionKey;
	if (fractionTag != faction)
	{
		std::replace(Tags.begin(), Tags.end(), fractionTag, faction);
		fractionTag = faction;
	}

	mind.Setup(profile);
	body.Setup(profile);
}

void Npc::FromData(EntityData data)
{
	NpcBase::FromData(data);

	const std::string requested = data.GetPropertyString("profile");
	if (requested.empty() == false)
		profileId = requested;

	squad = data.GetPropertyString("squad");
	factionKey = data.GetPropertyString("faction");
	reserve = data.GetPropertyString("reserve");

	acquaintances = Words(data.GetPropertyString("acquaintances"));
	access = Words(data.GetPropertyString("access"));
	hasCharacter = data.Properties.count("inCharacter") > 0;
	character = Words(data.GetPropertyString("inCharacter"));
	possessable = data.GetPropertyBool("possessable", true);
	likenessAllowed = data.GetPropertyBool("likenessAllowed", true);

	ResolveProfile();
}

void Npc::LoadAssets()
{
	NpcData::LoadAll();
	ResolveProfile();
	NpcBase::LoadAssets();
}

void Npc::CreateSkills()
{
	skills.clear();
	currentSkill = nullptr;

	for (const std::string& id : profile->skills)
	{
		if (std::unique_ptr<NpcSkill> skill = CreateNpcSkill(id))
			skills.push_back(std::move(skill));
	}
}

// What the observer sees with (§5.1); its eye and gaze are set every frame by the Body.
void Npc::SetupObserver()
{
	observer = AiPerceptionSystem::CreateObserver(Position + vec3(0.0f, profile->eyeHeight, 0.0f), movingDirection, 90);
	observer->owner = Id;
	observer->ownerPtr = this;
	observer->searchForTriggeredNpc = false;
	observer->ownTarget = observationTarget.get();
	NpcPerceptionTuning::Get().vision.ApplyTo(*observer);

	// Smell and aura go through disguises (5.3, 16.4); walls stop them.
	if (profile->smell > 0.0f)
		observer->extraSenses.push_back(ExtraSense{ SenseKind::Smell, profile->smell, true, 1.0f });
	if (profile->aura > 0.0f)
		observer->extraSenses.push_back(ExtraSense{ SenseKind::Aura, profile->aura, true, 1.0f });
}

void Npc::Start()
{
	ResolveProfile();

	desiredDirection = MathHelper::XZ(MathHelper::GetForwardVector(Rotation));
	movingDirection = desiredDirection;

	VoiceSoundPlayer = SoundPlayer::Create();
	VoiceSoundPlayer->SetSound(FmodEventInstance::Create("event:/Character/Dialogue"));
	SetupSoundPlayer(VoiceSoundPlayer);

	observationTarget = AiPerceptionSystem::CreateTarget(Position, Id, {});
	observationTarget->npc = true;

	// A person is noticed from as far as its profile says; an authority's uniform is made out from the normal sight range (15.1).
	baseNoticeMultiplier = NpcFactionTable::TraitsOf(fractionTag).authority
		? std::max(profile->noticeMultiplier, NpcPerceptionTuning::Get().vision.uniformMultiplier) : profile->noticeMultiplier;
	observationTarget->noticeMaxDistanceMultiplier = baseNoticeMultiplier;

	SetupObserver();

	pathFollow.reachedTarget = true;

	StartTask(defaultTask);

	controller = new CharacterController();
	controller->movementQuality = CharacterControllerMovementQuality::NpcGeneric;
	controller->Init(this, Position, profile->radius, profile->height, 90);

	mesh->Position = Position - vec3(0, controller->height / 2.0f, 0);
	mesh->Rotation = Rotation;

	// The hitboxes were made with the assets, before the mesh stood anywhere: they are at the origin until the first hitbox update, which an
	// NPC that is not on screen only gets after its tick interval. A body made of one that dies before that (its sight point is the pelvis)
	// has no place to be seen at, and the first update would have moved them there at the speed of a teleport, which the ragdoll keeps as its
	// velocity: the corpse is thrown across the level. Placed here, and a second time so that no velocity is left from the move.
	mesh->UpdateHitboxes();
	mesh->UpdateHitboxes();

	pathFollow.allowPartialPath = true;

	context = std::make_unique<NpcContext>(NpcContext{ *this, mind, body, *profile });
	CreateSkills();

	mind.SetSelf(Id, squad, fractionTag);

	NpcDirector::Ensure().Register(this);
}

void Npc::Destroy()
{
	NpcDirector::Unregister(this);
	NpcBase::Destroy();
}

// A blade that arrives from the front while the guard is up is stopped; the third one, or one heavy blow, breaks the guard and
// the NPC falters (17.8). Everything else goes to the body.
void Npc::OnPointDamage(float Damage, vec3 Point, vec3 Direction, string bone, Entity* DamageCauser, Entity* Weapon)
{
	hitPain = NpcPainLevel::None;

	if (dead == false && DamageCauser != nullptr && CauseOf(Weapon) == NpcBodyCause::Blade && body.Melee().Guarding())
	{
		const vec3 forward = MathHelper::XZ(MathHelper::GetForwardVector(mesh->Rotation));
		const vec3 toCauser = MathHelper::XZ(DamageCauser->Position - Position);

		if (glm::length(toCauser) > 0.01f
			&& glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(forward), glm::normalize(toCauser)), -1.0f, 1.0f))) <= profile->melee.blockAngle)
		{
			const NpcMelee::Block block = body.Melee().TryBlock(Damage);

			if (block != NpcMelee::Block::None)
			{
				if (block == NpcMelee::Block::Broken)
				{
					PendingHit broken;
					broken.pain = NpcPainLevel::Falter;
					broken.attackerId = DamageCauser->Id;
					broken.origin = DamageCauser->Position;

					std::lock_guard<std::mutex> lock(hitMutex);
					pendingHits.push_back(std::move(broken));
				}
				return;
			}
		}
	}

	NpcBase::OnPointDamage(Damage, Point, Direction, bone, DamageCauser, Weapon);
}

void Npc::OnDamage(float Damage, Entity* DamageCauser, Entity* Weapon)
{
	lastDamageCause = CauseOf(Weapon);

	// A kill by the player, or by a body the player is in, is a crime of whoever did it (15.4).
	if (const Player* player = dynamic_cast<const Player*>(DamageCauser))
		killerId = player->Id;
	else if (const Npc* host = dynamic_cast<const Npc*>(DamageCauser); host != nullptr && host->IsPossessed())
		killerId = host->Id;

	NpcBase::OnDamage(Damage, DamageCauser, Weapon);

	// Hurt, it comes to: a mesmerized NPC is only so until it is hurt (16.5).
	if (offReason == OffReason::Mesmerized && Damage > 0.0f)
		offUntil = Time::GameTime;

	if (dead)
	{
		AnnounceDeath();
		return;
	}

	hitPain = pain.Hit(profile->pain, Damage, Time::GameTime);

	PendingHit hit;
	hit.pain = hitPain;
	hit.amount = Damage;
	hit.attackerId = DamageCauser ? DamageCauser->Id : std::string();
	hit.origin = DamageCauser ? DamageCauser->Position : Position;

	std::lock_guard<std::mutex> lock(hitMutex);
	pendingHits.push_back(std::move(hit));
}

// A bullet passed close: the same as a hit that did no damage (its shooter is the one to look for).
void Npc::OnNearMiss(Entity* shooter)
{
	if (dead || shooter == nullptr) return;

	PendingHit hit;
	hit.attackerId = shooter->Id;
	hit.origin = shooter->Position;

	std::lock_guard<std::mutex> lock(hitMutex);
	pendingHits.push_back(std::move(hit));
}

void Npc::TakeHits(double now)
{
	std::vector<PendingHit> hits;
	{
		std::lock_guard<std::mutex> lock(hitMutex);
		hits.swap(pendingHits);
	}

	for (const PendingHit& hit : hits)
	{
		if (hit.attackerId.empty() == false || hit.amount > 0.0f)
			mind.OnDamaged(hit.amount, hit.attackerId, hit.origin, now);

		if (hit.pain != NpcPainLevel::None)
			StartPain(hit.pain, now);
	}
}

// The reaction to a hit (17.8): a flinch never cancels a committed swing; a falter or worse drops the action; a knockdown is the
// ragdoll, which the hit itself started on the main thread. Several reactions: the longest one stands.
void Npc::StartPain(NpcPainLevel level, double now)
{
	if (level == NpcPainLevel::Flinch && body.Melee().Committed()) return;

	if (level >= NpcPainLevel::Falter)
		body.Melee().Cancel(*this);

	painStats.last = level;
	painStats.lastTime = now;

	switch (level)
	{
	case NpcPainLevel::Flinch: ++painStats.flinches; break;
	case NpcPainLevel::Falter: ++painStats.falters; break;
	case NpcPainLevel::Stagger: ++painStats.staggers; break;
	default: ++painStats.knockdowns; break;
	}

	const double until = now + NpcPain::Duration(profile->pain, level);
	if (until > painUntil)
	{
		painUntil = until;
		painLevel = level;
	}
}

// What the concerns call for, against what the director has the NPC in. Joining and leaving are requests, answered by the
// time of the next update; a settled concern ends the part it had.
void Npc::SyncSituations(double now)
{
	const NpcDirector* director = NpcDirector::Get();
	if (director == nullptr) return;

	const float lostAfter = NpcPerceptionTuning::Get().alert.targetLostAfter;
	const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
	const bool investigates = FindSkill("investigate") != nullptr;
	const bool searches = FindSkill("search") != nullptr;

	// The shots of a friend that are still being heard are for SupportSkill; their place is searched once they have stopped.
	const NpcRecord* friendsShots = FindSkill("support") != nullptr ? mind.AllyFight(now, combat.releaseAfter) : nullptr;

	// A broken NPC takes part in nothing: it runs or gives up, and joins again when its nerve is back (17.10).
	const bool fights = (FindSkill("fight") != nullptr || FindSkill("melee") != nullptr) && mind.Morale() != NpcMorale::Broken;

	std::vector<std::pair<SituationKind, std::string>> wanted;

	for (const NpcConcern& concern : mind.Concerns())
	{
		switch (concern.type)
		{
		case NpcConcernType::Curious:
		case NpcConcernType::Confront:
			if (investigates)
				wanted.emplace_back(SituationKind::Investigate, concern.subject);
			break;

		case NpcConcernType::Body:
			if (searches)
				wanted.emplace_back(SituationKind::Search, concern.subject);
			break;

		case NpcConcernType::Alarm:
		case NpcConcernType::Threat:
		{
			const NpcRecord* person = mind.memory.Find(concern.subject, NpcRecordKind::Person);
			const bool hostile = person != nullptr && person->detail == "hostile";

			if (fights && hostile)
			{
				// A hostile that is in sight, or was a moment ago (as far as this NPC or whoever told it knows), is a fight. The fight
				// goes on while its situation does; the ones it has no job for are let go to the chase (17.7), and when it is over
				// the search takes what is left.
				const bool fresh = mind.Sees(concern.subject) || now - mind.LastSeen(concern.subject) <= combat.joinWindow;
				const NpcSituation* situation = director->FindSituationOf(Id, SituationKind::Combat, concern.subject);
				const CombatSituation* fight = dynamic_cast<const CombatSituation*>(situation);
				const bool member = fight != nullptr && fight->FindMember(Id) != nullptr;

				const bool wantsFight = fresh || (member && fight->Live());
				if (wantsFight)
					wanted.emplace_back(SituationKind::Combat, concern.subject);

				const bool released = member && fight->OrderOf(Id).role == NpcRole::Released;
				if (searches && (wantsFight == false || (released && fight->Hidden())))
					wanted.emplace_back(SituationKind::Search, concern.subject);
			}
			else if (searches && (friendsShots == nullptr || friendsShots->subject != concern.subject))
			{
				// Something the NPC cannot fight, or does not know to be a hostile: it is looked for once it is out of sight.
				const bool lost = concern.type == NpcConcernType::Alarm || (mind.Sees(concern.subject) == false && now - mind.LastSeen(concern.subject) > lostAfter);
				if (lost || director->IsMember(Id, SituationKind::Search, concern.subject))
					wanted.emplace_back(SituationKind::Search, concern.subject);
			}
			break;
		}
		}
	}

	// A broken NPC is in no fight or search; a panicked civilian shares its flight with the others who run from the same danger (14.1).
	if (mind.Morale() == NpcMorale::Broken)
	{
		wanted.clear();

		const NpcRecord* danger = profile->morale.panics ? mind.Danger(now) : nullptr;
		if (danger != nullptr)
			wanted.emplace_back(SituationKind::Panic, NpcMind::DangerSubject(*danger));
	}

	// A VIP is in its own escort, a bodyguard in the escort of the VIP it knows of (14.3).
	if (profile->vip)
		wanted.emplace_back(SituationKind::Escort, Id);
	else if (profile->bodyguard)
	{
		if (const NpcRecord* vip = mind.KnownVip(now))
			wanted.emplace_back(SituationKind::Escort, vip->subject);
	}

	for (const auto& want : wanted)
	{
		if (want.first == SituationKind::Search)
			mind.SearchingFor(want.second);
	}

	std::vector<std::pair<SituationKind, std::string>> actual;
	director->MembershipsOf(Id, actual);

	for (const auto& want : wanted)
	{
		if (std::find(actual.begin(), actual.end(), want) == actual.end())
			mind.Request(NpcRequestType::Join, want.first, want.second);
	}

	for (const auto& have : actual)
	{
		if (std::find(wanted.begin(), wanted.end(), have) == wanted.end())
			mind.Request(NpcRequestType::Leave, have.first, have.second);
	}
}

const NpcFightStats* Npc::GetFightStats() const
{
	const FightSkill* fight = static_cast<const FightSkill*>(FindSkill("fight"));
	return fight ? &fight->Stats() : nullptr;
}

NpcSkill* Npc::FindSkill(const std::string& id) const
{
	for (const auto& skill : skills)
	{
		if (id == skill->Id())
			return skill.get();
	}
	return nullptr;
}

// The skill that wants to run most runs; the running one keeps a small bonus inside its MinCommit (§8).
void Npc::ChooseSkill(double now)
{
	NpcSkill* best = nullptr;
	float bestWant = 0.0f;

	for (const auto& skill : skills)
	{
		float want = skill->Want(*context);

		if (want > 0.0f && skill.get() == currentSkill && now - currentSkillSince < skill->MinCommit())
			want += 0.1f;

		if (want > bestWant)
		{
			bestWant = want;
			best = skill.get();
		}
	}

	// The running skill may have something to finish first (a seated NPC stands up); it keeps the body until it lets go.
	if (currentSkill != nullptr && currentSkill->Yields(*context, best == currentSkill ? nullptr : best) == false)
		return;

	if (best == currentSkill) return;

	if (currentSkill)
		currentSkill->Stop(*context);

	currentSkill = best;
	currentSkillSince = now;

	if (currentSkill)
		currentSkill->Start(*context);
}

void Npc::UpdateBrain()
{
	NpcPerf::Scope brainCost(NpcPerf::Layer::Brain);

	const double now = Time::GameTime;
	const float dt = Time::DeltaTimeF;

	context->now = now;
	context->dt = dt;
	context->intent = BodyIntent();

	UpdateUnconscious(now);

	// Out cold: nothing is perceived, decided or said (4.1 rule 4); the body only lies there.
	if (unconscious)
	{
		LetGoOfTheSkill();

		body.Apply(context->intent, dt, now);
		return;
	}

	// Possessed, disoriented or mesmerized: nothing is perceived, decided or said (4.1 rule 4); a host convulses when the player enters it.
	if (IsOff())
	{
		LetGoOfTheSkill();

		if (offReason == OffReason::Possessed && now - offSince < NpcPerceptionTuning::Get().powers.convulse)
			context->intent.action = "stun";

		body.Apply(context->intent, dt, now);
		return;
	}

	UpdateOff(now);

	if (wokenPending)
		TellTheMindItWoke(now);

	TakeHits(now);

	if (body.Melee().TakeParried())
		StartPain(NpcPainLevel::Stagger, now);

	// The simulation's schedule picks the task point.
	UpdateScheduledTask();

	RunTheMind(now, dt);

	// A reaction to a hit (a reflex, §4.1 rule 5) holds the body: the skills wait until it is over.
	const bool hurting = now < painUntil && isStunned() == false;

	if (hurting)
		HoldThroughTheHit();
	else if (isStunned() == false)
		LetASkillRun(now);

	FaceWhatItWasAskedToFace();

	body.Apply(context->intent, dt, now);

	body.UpdateObserver(*observer, mind.VisionRangeScale());
	observer->traceHead = mind.alert == NpcAlert::Combat;
}

// The skill that had the body lets go of it: it is stopped, and the next frame picks again.
void Npc::LetGoOfTheSkill()
{
	if (currentSkill)
	{
		currentSkill->Stop(*context);
		currentSkill = nullptr;
	}
}

// It came to itself: the Mind is told where and when, so that what it missed while it was out is not held against anybody.
void Npc::TellTheMindItWoke(double now)
{
	wokenPending = false;
	mind.OnWoken(Position, now);
}

// What it perceives, hears and feels this frame: the inbox, the world, the head's glances at what it made of them, and the situations
// its concerns call for.
void Npc::RunTheMind(double now, float dt)
{
	NpcPerf::Scope cost(NpcPerf::Layer::Mind);

	mind.ProcessInbox(now);
	mind.Update(*observer, dt, now);

	// Something noticed, heard or felt: the head turns to it (a glance), whatever the skill does.
	for (const NpcMindEvent& event : mind.Events())
	{
		if (event.type != NpcMindEventType::Suspected && event.type != NpcMindEventType::Identified)
			body.Glance(event.position, now);
	}
	mind.ClearEvents();

	// What it is making out keeps the head: a glance that runs out while it still looks at somebody it is not sure of would turn the head away
	// from him with the awareness half full.
	vec3 makingOut;
	if (mind.MakingOut(makingOut))
		body.Glance(makingOut, now);

	SyncSituations(now);
	panicking = mind.Panicking();
}

// A reaction to a hit (a reflex, §4.1 rule 5) holds the body: the task is cut at once (the routine has the body again when the
// reaction is over) and the NPC stands with its weapon held.
void Npc::HoldThroughTheHit()
{
	DoingTask = false;

	context->intent.action = "stun";
	context->intent.weapon = NpcWeaponState::Held;
}

// The skill that wants most runs, and writes the body's intent for the frame.
void Npc::LetASkillRun(double now)
{
	NpcPerf::Scope cost(NpcPerf::Layer::Skill);

	ChooseSkill(now);

	if (currentSkill)
		currentSkill->Update(*context);
}

// Facing an entity is allowed only while the Mind sees it (4.1 rule 2): the body is given the place the Mind holds for it, never the entity
// itself. A skill that asks for an entity it does not see gets Movement.
void Npc::FaceWhatItWasAskedToFace()
{
	BodyIntent& intent = context->intent;
	if (intent.facing == BodyFacing::Entity)
	{
		const NpcRecord* seen = mind.Sees(intent.facingEntity) ? mind.memory.Find(intent.facingEntity, NpcRecordKind::Person) : nullptr;

		if (seen != nullptr)
			intent.FacePosition(seen->position);
		else
			intent.facing = BodyFacing::Movement;
	}
}

vec3 Npc::ComputeFacing(const vec3& moveDirection, float dt)
{
	return body.Facing(moveDirection, dt);
}

// The gun and the head follow the body's intent (§9); the aim pose turns the spine by what the spine can take and the
// head makes up the rest.
void Npc::UpdateWeaponPosture()
{
	const NpcWeaponState weapon = body.Weapon();
	const bool ragdoll = mesh->InRagdoll || returningFromRagdoll || stunnedRagdoll;

	if (NpcHybridAnimator* hybrid = dynamic_cast<NpcHybridAnimator*>(animator.get()))
	{
		hybrid->targetCombatMode = weapon == NpcWeaponState::Sword ? CombatMode::Melee : CombatMode::Ranged;
		hybrid->blocking = body.Melee().Guarding();
	}

	animator->weapon_holds = ragdoll == false && weapon != NpcWeaponState::Holstered;
	animator->weapon_ready = ragdoll == false && (weapon == NpcWeaponState::Ready || weapon == NpcWeaponState::Aimed || weapon == NpcWeaponState::Sword);
	animator->weapon_aims = ragdoll == false && weapon == NpcWeaponState::Aimed;
	animator->scared = body.Scared();

	float yaw = body.GazeYaw();
	float pitch = body.GazePitch();

	if (animator->weapon_aims)
	{
		const float spineYaw = std::clamp(yaw, -30.0f, 30.0f);
		animator->spineRotation = vec3(pitch, spineYaw, 0.0f);
		yaw -= spineYaw;
		pitch = 0.0f;
	}
	else
	{
		animator->spineRotation = vec3();
	}

	animator->gazeYaw = yaw;
	animator->gazePitch = pitch;
}

void Npc::QueueThrow(const vec3& from, const vec3& velocity, float fuse)
{
	PendingThrow request;
	request.from = from;
	request.velocity = velocity;
	request.fuse = fuse;

	std::lock_guard<std::mutex> lock(hitMutex);
	pendingThrows.push_back(request);
}

void Npc::LateUpdate()
{
	NpcPerf::Scope cost(NpcPerf::Layer::Late);

	NpcBase::LateUpdate();

	// The shots of the last update are heard (once a frame at most: the next shot is a few frames away).
	if (pendingGunshots.exchange(0) > 0)
		NpcSounds::Emit(NpcSoundType::Gunshot, Position, Id);

	std::vector<PendingThrow> throws;
	{
		std::lock_guard<std::mutex> lock(hitMutex);
		throws.swap(pendingThrows);
	}

	// A stick of the game's own dynamite, thrown the way the player's is: this NPC is its owner and the cause of its blast.
	for (const PendingThrow& request : throws)
	{
		ThrownProjectileBase* projectile = dynamic_cast<ThrownProjectileBase*>(Spawn("dynamiteProjectile"));
		if (projectile == nullptr) continue;

		projectile->Throw(request.from, request.velocity, request.fuse, this);
		projectile->LoadAssetsIfNeeded();
		projectile->Start();
	}

	if (dead)
		AnnounceDeath();

	// A snapshot for the HUD: the async update is over, so nothing writes the Mind while the HUD reads this.
	hudMeters.clear();

	if (dead) return;

	// A guard that is warning somebody shows the warning running out as the red half of its meter (15.3).
	const ConfrontSkill* confront = static_cast<const ConfrontSkill*>(FindSkill("confront"));

	for (const NpcMeter& meter : mind.Meters())
	{
		HudMeter entry;
		entry.subject = meter.subject;
		entry.value = meter.value;

		if (confront != nullptr && confront->Progress() > 0.0f && confront->Subject() == meter.subject)
		{
			const NpcMeterTuning& tuning = NpcPerceptionTuning::Get().meter;
			entry.value = std::max(entry.value, tuning.suspect + (tuning.identify - tuning.suspect) * confront->Progress());
		}

		hudMeters.push_back(std::move(entry));
	}

	hudWitness.clear();
	if (mind.ReportDue() && currentSkill != nullptr && std::string(currentSkill->Id()) == "report" && mind.Talking(Time::GameTime) == false)
		hudWitness = mind.NewsSubjects(Time::GameTime);

	hudPosition = body.EyePosition();
	hudAlert = mind.alert;
}

// ── Bodies (13.1) ───────────────────────────────────────────────────────────────────────────────────────────────

NpcBodyInfo Npc::GetBodyInfo() const
{
	NpcBodyInfo info;
	info.hidden = bodyHidden;
	info.officer = profile->officer;

	if (dead)
	{
		info.state = NpcBodyState::Dead;
		info.cause = deathCause;
		info.since = deathTime;
	}
	else if (unconscious)
	{
		info.state = NpcBodyState::Unconscious;
		info.since = unconsciousSince;
	}
	else
	{
		info.state = NpcBodyState::Alive;
	}

	return info;
}

// The first time the NPC is seen dead, from whatever killed it: the time, the cause, and the thud (6 m, it may be heard).
void Npc::AnnounceDeath()
{
	if (deathTime >= 0.0) return;

	deathTime = Time::GameTime;
	deathCause = lastDamageCause;
	unconscious = false;

	NpcSounds::Emit(NpcSoundType::BodyFall, Position, "fall:" + Id);

	// Killed by a player: a crime, seen by whoever was looking at him (15.4).
	if (killerId.empty() == false)
		NpcDirector::Ensure().CommitCrime(deathCause == NpcBodyCause::Drained ? "feeding" : "murder", killerId, Id, Position);
}

void Npc::KnockOut()
{
	if (dead || unconscious) return;

	unconscious = true;
	unconsciousSince = Time::GameTime;
	wakeAt = unconsciousSince + NpcPerceptionTuning::Get().bodies.wakeTime;

	StartStunnedRagdoll();
	NpcSounds::Emit(NpcSoundType::BodyFall, Position, "fall:" + Id);
}

void Npc::WakeUp()
{
	if (dead || unconscious == false) return;

	unconscious = false;
	wokenPending = true;

	// The ragdoll holds as long as the delay of the stun runs: let it go, and the NPC stands up.
	stunnedRagdollDelay.AddDelay(0.0);
}

void Npc::Kill(NpcBodyCause cause, const Entity* culprit)
{
	if (dead) return;

	lastDamageCause = cause;
	if (dynamic_cast<const Player*>(culprit) != nullptr)
		killerId = culprit->Id;
	else if (const Npc* host = dynamic_cast<const Npc*>(culprit); host != nullptr && host->IsPossessed())
		killerId = host->Id;
	NpcBase::OnDamage(Health + 1.0f, nullptr, nullptr);
	AnnounceDeath();
}

// ── Identity and the player's powers (16) ───────────────────────────────────────────────────────────────────────

bool Npc::IsKnownBySquad(const std::string& squadName) const
{
	return squadName.empty() == false && (squadName == squad || std::find(acquaintances.begin(), acquaintances.end(), squadName) != acquaintances.end());
}

bool Npc::InCharacter(const std::string& what) const
{
	const std::vector<std::string>& list = hasCharacter ? character : profile->character;
	return std::find(list.begin(), list.end(), what) != list.end();
}

void Npc::BeginPossession(const std::string& playerId)
{
	if (dead || possessedBy.empty() == false) return;

	possessedBy = playerId;
	offReason = OffReason::Possessed;
	offSince = Time::GameTime;
}

void Npc::EndPossession()
{
	if (IsPossessed() == false) return;

	possessedBy.clear();
	offReason = OffReason::Disoriented;
	offSince = Time::GameTime;
	offUntil = offSince + NpcPerceptionTuning::Get().powers.disoriented;
}

void Npc::Mesmerize(float seconds)
{
	if (dead || IsOff()) return;

	offReason = OffReason::Mesmerized;
	offSince = Time::GameTime;
	offUntil = offSince + seconds;
}

// The NPC is itself again after being off: disoriented, it has lost the time and is wary; mesmerized, it remembers nothing (16.5).
void Npc::UpdateOff(double now)
{
	if (offReason == OffReason::None) return;

	const OffReason reason = offReason;
	offReason = OffReason::None;

	mind.Dazed(reason == OffReason::Mesmerized, now);
}

// While the NPC is out cold the ragdoll is kept down, and the timer wakes it (a woken NPC is told on its own thread).
void Npc::UpdateUnconscious(double now)
{
	if (unconscious == false) return;

	if (now >= wakeAt)
	{
		unconscious = false;
		wokenPending = true;
		stunnedRagdollDelay.AddDelay(0.0);
		return;
	}

	stunnedRagdollDelay.AddDelay(1.0);
}

// A hitbox of the mesh by bone name, kept between frames (the list of bodies is short; a name search every frame is not free at
// hundreds of NPCs). Gone when the hitboxes are cleared, found again when they are rebuilt.
const Body* Npc::SampleHitbox(Body*& cached, const char* bone) const
{
	const std::vector<Body*>& bodies = mesh->hitboxBodies;
	if (cached == nullptr || std::find(bodies.begin(), bodies.end(), cached) == bodies.end())
		cached = mesh->FindHitboxByName(bone);
	return cached;
}

// The observation target of a body is what the others find: the pelvis, with its state as tags, as hard to see as the light
// makes it, and not there at all in a hiding spot. A living NPC is a target as before, with its squad on it.
void Npc::UpdateObservationTarget()
{
	observationTarget->tags.clear();
	observationTarget->active = true;
	observationTarget->isTriggeredNpc = false;
	observationTarget->position = Position + vec3(0.0f, profile->height * 0.28f, 0.0f);

	const NpcBodyInfo info = GetBodyInfo();

	if (info.state == NpcBodyState::Alive)
	{
		observationTarget->tags.insert(fractionTag);

		// What the others can make of how it moves (as the player's target says it): standing, walking, running, down on one knee.
		const vec3 velocity = controller != nullptr ? controller->GetVelocity() : vec3();
		const float flatSpeed = glm::length(MathHelper::XZ(velocity));
		const bool moving = flatSpeed > 0.5f;
		const bool crouched = controller != nullptr && controller->isCrouched;

		observationTarget->moving = moving;
		observationTarget->sampleLight = true;

		// Where sight rays and aimed shots go: the chest and the head as the body is posed now (a crouch or a cower moves them),
		// the capsule's own proportions (the player's convention) when the model has no such hitbox.
		const Body* chest = SampleHitbox(chestHitbox, "spine_02");
		const Body* head = SampleHitbox(headHitbox, "neck_01");
		if (controller != nullptr || chest != nullptr)
		{
			const vec3 center = controller != nullptr ? controller->GetSmoothPosition() : Position;
			const float halfHeight = controller != nullptr ? controller->height * 0.5f : profile->height * 0.5f;
			observationTarget->chestPoint = chest != nullptr ? FromPhysics(chest->GetPosition()) : center + vec3(0.0f, halfHeight * 0.25f, 0.0f);
			observationTarget->headPoint = head != nullptr ? FromPhysics(head->GetPosition()) : center + vec3(0.0f, halfHeight - 0.15f, 0.0f);
			observationTarget->hasSamplePoints = true;
		}

		if (crouched)
			observationTarget->motion = moving ? TargetMotion::CrouchWalk : TargetMotion::CrouchStill;
		else if (flatSpeed > profile->walkSpeed * 1.5f)
			observationTarget->motion = TargetMotion::Run;
		else
			observationTarget->motion = moving ? TargetMotion::Walk : TargetMotion::Still;

		// A drawn weapon is seen from afar, and the aura of a hunter feels what is inside a possessed body (16.4).
		observationTarget->noticeMaxDistanceMultiplier = body.Weapon() != NpcWeaponState::Holstered
			? std::max(profile->noticeMultiplier, NpcPerceptionTuning::Get().vision.armedMultiplier) : baseNoticeMultiplier;
		if (panicking)
			observationTarget->noticeMaxDistanceMultiplier = std::max(observationTarget->noticeMaxDistanceMultiplier, NpcPerceptionTuning::Get().vision.panicMultiplier);

		if (IsPossessed())
			observationTarget->tags.insert("possessed");

		if (squad.empty() == false)
			observationTarget->tags.insert("squad:" + squad);
		if (profile->officer)
			observationTarget->tags.insert("officer");
		if (NpcFactionTable::TraitsOf(fractionTag).authority)
			observationTarget->tags.insert("authority");
		if (profile->vip)
			observationTarget->tags.insert("vip");

		// Panic is seen while it runs: the others who look at it catch it and run the way it runs; one that stands still or hides spreads nothing (14.1).
		if (panicking && flatSpeed > 1.0f)
			observationTarget->tags.insert("panicking");
		return;
	}

	observationTarget->tags.clear();
	observationTarget->tags.insert("body");
	observationTarget->tags.insert(info.state == NpcBodyState::Dead ? "dead" : "unconscious");
	observationTarget->tags.insert(fractionTag);

	if (Body* pelvis = mesh->FindHitboxByName("pelvis"))
		observationTarget->position = FromPhysics(pelvis->GetPosition()) + vec3(0.0f, 0.5f, 0.0f);

	observationTarget->hasSamplePoints = false;
	observationTarget->active = true;
	observationTarget->visibility = info.hidden ? 0.0f : 1.0f;
	observationTarget->moving = false;
	observationTarget->motion = TargetMotion::Still;
	observationTarget->noticeMaxDistanceMultiplier = NpcPerceptionTuning::Get().bodies.noticeMultiplier;
	observationTarget->sampleLight = true;
}

bool Npc::Speak(const std::string& eventPath)
{
	if (VoiceSoundPlayer == nullptr) return false;

	const auto sound = FmodEventInstance::Create(eventPath);
	if (sound == nullptr) return false;

	VoiceSoundPlayer->Stop();
	VoiceSoundPlayer->SetSound(sound);
	VoiceSoundPlayer->Play();
	return true;
}

// ── Save and load ───────────────────────────────────────────────────────────────────────────────────────────────

void Npc::Serialize(json& target)
{
	NpcBase::Serialize(target);

	const double now = Time::GameTime;

	json brain;
	brain["profile"] = profileId;
	brain["mind"] = mind.Serialize(now);
	brain["skill"] = currentSkill ? currentSkill->Id() : "";

	json bodyState;
	bodyState["unconscious"] = unconscious;
	bodyState["unconsciousAge"] = now - unconsciousSince;
	bodyState["wakeIn"] = wakeAt - now;
	bodyState["woken"] = wokenPending;
	bodyState["hidden"] = bodyHidden;
	bodyState["deathAge"] = deathTime < 0.0 ? -1.0 : now - deathTime;
	bodyState["deathCause"] = deathCause;
	bodyState["possessedBy"] = possessedBy;
	bodyState["offReason"] = static_cast<int>(offReason);
	bodyState["offIn"] = offUntil - now;
	brain["body"] = std::move(bodyState);

	json skillStates = json::object();
	for (const auto& skill : skills)
		skillStates[skill->Id()] = skill->Serialize(now);
	brain["skills"] = std::move(skillStates);

	target["npcBrain"] = std::move(brain);
}

void Npc::Deserialize(json& source)
{
	NpcBase::Deserialize(source);

	if (source.contains("npcBrain") == false) return;

	const json& brain = source["npcBrain"];
	const double now = Time::GameTime;

	const json bodyState = brain.value("body", json::object());
	unconscious = bodyState.value("unconscious", false);
	unconsciousSince = now - bodyState.value("unconsciousAge", 1.0e9);
	wakeAt = now + bodyState.value("wakeIn", 0.0);
	wokenPending = bodyState.value("woken", false);
	bodyHidden = bodyState.value("hidden", false);
	const double deathAge = bodyState.value("deathAge", -1.0);
	deathTime = deathAge < 0.0 ? -1.0 : now - deathAge;
	deathCause = bodyState.value("deathCause", NpcBodyCause::Unknown);
	possessedBy = bodyState.value("possessedBy", std::string());
	offReason = static_cast<OffReason>(bodyState.value("offReason", 0));
	offUntil = now + bodyState.value("offIn", -1.0e9);
	offSince = now;

	if (dead) return;

	mind.Deserialize(brain.value("mind", json::object()), now);

	if (brain.contains("skills"))
	{
		for (const auto& skill : skills)
		{
			if (brain["skills"].contains(skill->Id()))
				skill->Deserialize(brain["skills"][skill->Id()], now);
		}
	}

	// The skill that was running continues where it was: no Start, its state is what was saved.
	currentSkill = FindSkill(brain.value("skill", std::string()));
	currentSkillSince = now - 10.0;
}

// ── Debug panel: look at an NPC ─────────────────────────────────────────────────────────────────────────────────

void Npc::UpdateDebugUI()
{
	if (dead || context == nullptr) return;

	const auto hit = Physics::LineTrace(Camera::position, Camera::position + Camera::Forward() * 500.0f, BodyType::CharacterCapsule, {}, { Player::Instance });
	if (hit.entity != this) return;

	const double now = Time::GameTime;

	ImGui::Begin("look at npc (new brain)");

	ImGui::Text("%s  profile %s", Id.c_str(), profileId.c_str());
	ImGui::Text("alert: %s   fear: %.2f", NpcAlertName(mind.alert), mind.fear);
	ImGui::Text("skill: %s", currentSkill ? currentSkill->Id() : "none");

	if (currentSkill)
		ImGui::Text("  %s", currentSkill->Describe(now).c_str());

	ImGui::Text("task: %s [%s]%s", taskState.TaskName.c_str(), taskState.TaskStage.c_str(), DoingTask ? "" : " (paused)");
	ImGui::Text("gaze: yaw %.0f pitch %.0f%s", body.GazeYaw(), body.GazePitch(), body.Glancing(now) ? "  (glance)" : "");

	ImGui::Separator();
	ImGui::Text("awareness");

	for (const NpcMeter& meter : mind.Meters())
	{
		ImGui::ProgressBar(meter.value, ImVec2(120.0f, 0.0f));
		ImGui::SameLine();
		ImGui::Text("%s (%s)", meter.subject.c_str(), meter.source == NpcRecordSource::Saw ? "saw" : "heard");
	}

	ImGui::Separator();
	ImGui::Text("concerns");

	for (const NpcConcern& concern : mind.Concerns())
	{
		ImGui::Text("%s  %s  age %.1fs", NpcConcernName(concern.type), concern.subject.c_str(), now - concern.time);
	}

	if (const NpcDirector* director = NpcDirector::Get())
	{
		std::vector<std::pair<SituationKind, std::string>> parts;
		director->MembershipsOf(Id, parts);

		for (const auto& part : parts)
		{
			NpcOrder order;
			std::string subject;
			NpcDirector::FindOrder(Id, part.first, order, subject);
			ImGui::Text("%s of %s: %s", SituationKindName(part.first), part.second.c_str(), NpcRoleName(order.role));
		}
	}

	ImGui::Separator();
	ImGui::Text("memory");

	for (const NpcRecord& record : mind.memory.Records())
	{
		const char* source = record.source == NpcRecordSource::Saw ? "saw" : (record.source == NpcRecordSource::Heard ? "heard" : (record.source == NpcRecordSource::Told ? "told" : (record.source == NpcRecordSource::Smelled ? "smelled" : "felt")));
		ImGui::Text("%s  %s  age %.1fs  certainty %.2f  %s", record.subject.c_str(), source, now - record.time, record.certainty, record.detail.c_str());
	}

	ImGui::End();
}
