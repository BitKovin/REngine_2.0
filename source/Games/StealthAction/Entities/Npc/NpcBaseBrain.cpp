#include "NpcBase.h"

#include <Physics.h>
#include <SoundSystem/FmodEventInstance.h>

#include <imgui/imgui.h>

#include "../Player/Player.hpp"

#include "Animators/NpcHybridAnimator.h"
#include "Combat/CombatCoordinator.h"
#include "Detection/NpcSounds.h"
#include "NpcPerf.h"
#include "Skills/PanicCrowd.h"
#include "Skills/SkillConfront.h"
#include "Skills/SkillFight.h"
#include "Skills/SkillMelee.h"
#include "Skills/SkillReport.h"

#include <algorithm>
#include <sstream>

namespace
{
	// The words of a map key ("kitchen cellar").
	std::vector<std::string> Words(const std::string& text)
	{
		std::vector<std::string> words;
		std::istringstream stream(text);
		for (std::string word; stream >> word;)
			words.push_back(word);
		return words;
	}
}

// What follows from the profile the constructors set: the model, the faction tag, the mind and the body. Safe to call again.
void NpcBase::ApplyProfile()
{
	modelPath = profile.model;

	if (fractionTag != profile.faction)
	{
		std::replace(Tags.begin(), Tags.end(), fractionTag, profile.faction);
		fractionTag = profile.faction;
	}

	mind.Setup(&profile);
	body.Setup(&profile);
}
void NpcBase::FromData(EntityData data)
{
	BodyFromData(data);

	squad = data.GetPropertyString("squad");
	reserve = data.GetPropertyString("reserve");

	access = Words(data.GetPropertyString("access"));

	ApplyProfile();
}
void NpcBase::LoadAssets()
{
	ApplyProfile();
	BodyLoadAssets();
}
void NpcBase::CreateSkills()
{
	skills.clear();
	currentSkill = nullptr;

	for (const std::string& id : profile.skills)
	{
		if (std::unique_ptr<NpcSkill> skill = CreateNpcSkill(id))
			skills.push_back(std::move(skill));
	}
}

// What the observer sees with (§5.1); its eye and gaze are set every frame by the Body.
void NpcBase::SetupObserver()
{
	observer = AiPerceptionSystem::CreateObserver(Position + vec3(0.0f, profile.eyeHeight, 0.0f), movingDirection, 90);
	observer->owner = Id;
	observer->ownerPtr = this;
	observer->searchForTriggeredNpc = false;
	observer->ownTarget = observationTarget.get();
	NpcPerceptionTuning::Get().vision.ApplyTo(*observer);
}
void NpcBase::Start()
{
	ApplyProfile();

	desiredDirection = MathHelper::XZ(MathHelper::GetForwardVector(Rotation));
	movingDirection = desiredDirection;

	VoiceSoundPlayer = SoundPlayer::Create();
	VoiceSoundPlayer->SetSound(FmodEventInstance::Create("event:/Character/Dialogue"));
	SetupSoundPlayer(VoiceSoundPlayer);

	observationTarget = AiPerceptionSystem::CreateTarget(Position, Id, {});
	observationTarget->npc = true;

	// A person is noticed from as far as its profile says; an authority's uniform is made out from the normal sight range (15.1).
	baseNoticeMultiplier = NpcFactionTable::TraitsOf(fractionTag).authority
		? std::max(profile.noticeMultiplier, NpcPerceptionTuning::Get().vision.uniformMultiplier) : profile.noticeMultiplier;
	observationTarget->noticeMaxDistanceMultiplier = baseNoticeMultiplier;

	SetupObserver();

	pathFollow.reachedTarget = true;

	StartTask(defaultTask);

	controller = new CharacterController();
	controller->movementQuality = CharacterControllerMovementQuality::NpcGeneric;
	controller->Init(this, Position, profile.radius, profile.height, 90);

	mesh->Position = Position - vec3(0, controller->height / 2.0f, 0);
	mesh->Rotation = Rotation;

	// The hitboxes were made with the assets, before the mesh stood anywhere: they are at the origin until the first hitbox update, which an
	// NPC that is not on screen only gets after its tick interval. A body made of one that dies before that (its sight point is the pelvis)
	// has no place to be seen at, and the first update would have moved them there at the speed of a teleport, which the ragdoll keeps as its
	// velocity: the corpse is thrown across the level. Placed here, and a second time so that no velocity is left from the move.
	mesh->UpdateHitboxes();
	mesh->UpdateHitboxes();

	CreateReaction();

	pathFollow.allowPartialPath = true;

	context = std::make_unique<NpcContext>(NpcContext{ *this, mind, body, profile });
	CreateSkills();

	mind.SetSelf(Id, fractionTag);

	CombatCoordinator::Ensure().Register(this);
}
void NpcBase::Destroy()
{
	CombatCoordinator::Unregister(this);
	BodyDestroy();
}

// What the concerns call for, against what the director has the NPC in. Joining and leaving are requests, answered by the
// time of the next update; a settled concern ends the part it had.
void NpcBase::SyncSituations(double now)
{
	const CombatCoordinator* director = CombatCoordinator::Get();
	if (director == nullptr) return;

	const float lostAfter = NpcPerceptionTuning::Get().alert.targetLostAfter;
	const NpcCombatTuning& combat = NpcSituationTuning::Get().combat;
	const bool searches = FindSkill("search") != nullptr;

	// The shots of a friend that are still being heard are for SupportSkill; their place is searched once they have stopped.
	const NpcRecord* friendsShots = FindSkill("support") != nullptr ? mind.AllyFight(now, combat.releaseAfter) : nullptr;

	// A fighter takes part in fights and searches.
	const bool fights = FindSkill("fight") != nullptr || FindSkill("melee") != nullptr;

	std::vector<std::pair<SituationKind, std::string>> wanted;

	for (const NpcConcern& concern : mind.Concerns())
	{
		switch (concern.type)
		{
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

	// A panicking civilian is in no fight or search: it shares its flight with the others who run from the same danger in the PanicCrowd (14.1).
	if (mind.Panicking())
		wanted.clear();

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
void NpcBase::SyncInvestigation(double now)
{
	// A stranger to speak to: of those who saw him, the first to claim the place goes (ConfrontSkill).
	const NpcConcern* top = mind.TopConcern();
	const CombatCoordinator* coordinator = CombatCoordinator::Get();
	if (top != nullptr && top->type == NpcConcernType::Confront && profile.confront.enabled && coordinator != nullptr)
	{
		const std::string walker = coordinator->WalkerAt(mind.ConcernPosition(*top), now);
		if (walker.empty() || walker == Id)
			mind.RequestClaim(mind.ConcernPosition(*top));
	}

	if (FindSkill("investigate") == nullptr) return;

	if (currentInvestigation)
	{
		const NpcConcern* settled = nullptr;
		for (const NpcConcern& concern : mind.Concerns())
		{
			if (concern.subject == currentInvestigation->causer)
				settled = &concern;
		}

		if (settled == nullptr || settled->type != NpcConcernType::Curious)
			currentInvestigation.reset();
	}

	for (const NpcConcern& concern : mind.Concerns())
	{
		if (concern.type != NpcConcernType::Curious) continue;
		if (currentInvestigation && currentInvestigation->causer == concern.subject && concern.time <= currentInvestigation->news) continue;

		// A friend in trouble, else what it made of the subject: a sound it heard, or a glimpse.
		InvestigationReason reason = InvestigationReason::TargetSeen;
		const NpcRecord* person = mind.memory.Find(concern.subject, NpcRecordKind::Person);
		if (concern.subject.rfind("trouble:", 0) == 0)
			reason = InvestigationReason::NpcInTrouble;
		else if (person != nullptr && person->source == NpcRecordSource::Heard)
			reason = InvestigationReason::Noise;

		TryStartInvestigation(reason, mind.ConcernPosition(concern), concern.subject, concern.time, now);
	}

	if (currentInvestigation == nullptr || coordinator == nullptr) return;

	// A LookAt: the head on the place while news of it comes, and a little after; then the matter is settled for this NPC.
	if (currentInvestigation->reason == InvestigationReason::LookAt)
	{
		if (now - currentInvestigation->news > Investigation::WatchTime)
		{
			const std::string causer = currentInvestigation->causer;
			currentInvestigation.reset();
			mind.Resolve(causer);
			return;
		}

		body.Glance(currentInvestigation->target, now);
		return;
	}

	// The walker keeps its claim while it goes; one that somebody else holds is looked at from here.
	const std::string walker = coordinator->WalkerAt(currentInvestigation->target, now);
	if (walker.empty() || walker == Id)
	{
		mind.RequestClaim(currentInvestigation->target);
		return;
	}

	currentInvestigation->reason = InvestigationReason::LookAt;
	body.Glance(currentInvestigation->target, now);
}

bool NpcBase::WalksToInvestigate(double now) const
{
	const CombatCoordinator* coordinator = CombatCoordinator::Get();
	return currentInvestigation != nullptr && currentInvestigation->reason != InvestigationReason::LookAt && coordinator != nullptr
		&& coordinator->WalkerAt(currentInvestigation->target, now) == Id;
}

void NpcBase::TryStartInvestigation(InvestigationReason reason, const vec3& target, const std::string& causer, double news, double now)
{
	if (dead) return;

	// A friend in trouble is for those who can help: the fighters.
	if (reason == InvestigationReason::NpcInTrouble && FindSkill("fight") == nullptr && FindSkill("melee") == nullptr) return;

	if (currentInvestigation)
	{
		if (currentInvestigation->causer == causer)
		{
			currentInvestigation->Retarget(target, news);
			return;
		}

		if (reason > currentInvestigation->reason) return;
	}

	currentInvestigation = std::make_unique<Investigation>();
	currentInvestigation->Start(reason, target, causer, news, now);
}

const NpcFightStats* NpcBase::GetFightStats() const
{
	const FightSkill* fight = static_cast<const FightSkill*>(FindSkill("fight"));
	return fight ? &fight->Stats() : nullptr;
}
NpcSkill* NpcBase::FindSkill(const std::string& id) const
{
	for (const auto& skill : skills)
	{
		if (id == skill->Id())
			return skill.get();
	}
	return nullptr;
}

// The ordered decision list (§8): the first line whose skill wants to run wins. The order is the old one, high to low.
NpcSkill* NpcBase::DecideSkill()
{
	auto wants = [&](const char* id) -> NpcSkill*
	{
		NpcSkill* skill = FindSkill(id);
		return skill != nullptr && skill->Wants(*context) ? skill : nullptr;
	};

	if (NpcSkill* skill = wants("avoid_hazard"); skill != nullptr) return skill;                    // a hazard reaches it

	if (NpcSkill* report = wants("report"); report != nullptr && static_cast<const ReportSkill*>(report)->Urgent(*context))
		return report;                                                                              // a report that must be told now

	if (NpcSkill* skill = wants("flee"); skill != nullptr) return skill;                             // panic

	// A fight this NPC is not let go of; the melee goes ahead of the fight, as the close blade used to win it.
	if (NpcSkill* melee = wants("melee"); melee != nullptr && static_cast<const MeleeSkill*>(melee)->Released(*context) == false)
		return melee;

	if (NpcSkill* fight = wants("fight"); fight != nullptr && static_cast<const FightSkill*>(fight)->Released(*context) == false)
		return fight;

	if (NpcSkill* skill = wants("raise_alarm"); skill != nullptr) return skill;                      // the bell is the job

	if (NpcSkill* skill = wants("report"); skill != nullptr) return skill;                           // the standing report

	if (NpcSkill* skill = wants("tend_body"); skill != nullptr) return skill;                        // a body to look after

	if (NpcSkill* skill = wants("chase"); skill != nullptr) return skill;                            // the chase flood points somewhere

	if (NpcSkill* skill = wants("search"); skill != nullptr) return skill;                           // the search has orders

	// Let go of the fight: the chase and the search go first; the rest of the list follows.
	if (NpcSkill* melee = wants("melee"); melee != nullptr && static_cast<const MeleeSkill*>(melee)->Released(*context))
		return melee;

	if (NpcSkill* fight = wants("fight"); fight != nullptr && static_cast<const FightSkill*>(fight)->Released(*context))
		return fight;

	if (NpcSkill* skill = wants("support"); skill != nullptr) return skill;                          // a friend's gunfire was heard
	if (NpcSkill* skill = wants("confront"); skill != nullptr) return skill;                         // a stranger to warn
	if (NpcSkill* skill = wants("investigate"); skill != nullptr) return skill;                      // what it is curious about
	if (NpcSkill* skill = wants("follow_owner"); skill != nullptr) return skill;                     // the dog keeps close
	if (NpcSkill* skill = wants("routine"); skill != nullptr) return skill;                          // the task point

	return nullptr;
}

void NpcBase::ChooseSkill(double now)
{
	NpcSkill* best = DecideSkill();

	// The running skill may have something to finish first (a seated NPC stands up); it keeps the body until it lets go.
	if (currentSkill != nullptr && currentSkill->Yields(*context, best == currentSkill ? nullptr : best) == false)
		return;

	if (best == currentSkill) return;

	if (currentSkill)
		currentSkill->Stop(*context);

	currentSkill = best;

	if (currentSkill)
		currentSkill->Start(*context);
}
void NpcBase::UpdateBrain()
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

	if (wokenPending)
		TellTheMindItWoke(now);

	TakeHits(now);

	if (body.Melee().TakeParried())
		StartPain(now);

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

	if (hurting && painClipPending)
		MeasurePainClip(now);

	body.UpdateObserver(*observer, mind.VisionRangeScale());
	observer->traceHead = mind.alert == NpcAlert::Combat;
}

// The skill that had the body lets go of it: it is stopped, and the next frame picks again.
void NpcBase::LetGoOfTheSkill()
{
	if (currentSkill)
	{
		currentSkill->Stop(*context);
		currentSkill = nullptr;
	}
}

// It came to itself: the Mind is told where and when, so that what it missed while it was out is not held against anybody.
void NpcBase::TellTheMindItWoke(double now)
{
	wokenPending = false;
	mind.OnWoken(Position, now);
}

// What it perceives, hears and feels this frame: the inbox, the world, the head's glances at what it made of them, and the situations
// its concerns call for.
void NpcBase::RunTheMind(double now, float dt)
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
	// from him with the awareness half full. Eyeing a strange-looking person turns the head slowly.
	vec3 makingOut;
	bool eyeing = false;
	if (mind.MakingOut(makingOut, nullptr, &eyeing))
		body.Glance(makingOut, now, eyeing ? NpcFactionTable::Get().suspicion.eyeHeadSpeed : 1.0f);

	SyncSituations(now);
	SyncInvestigation(now);
	panicking = mind.Panicking();
}

// A reaction to a hit (a reflex, §4.1 rule 5) holds the body: the task is cut at once (the routine has the body again when the
// reaction is over) and the NPC stands with its weapon held.
void NpcBase::HoldThroughTheHit()
{
	DoingTask = false;

	context->intent.action = "stun";
	context->intent.weapon = NpcWeaponState::Held;
}

// The skill the decision list picks runs, and writes the body's intent for the frame.
void NpcBase::LetASkillRun(double now)
{
	NpcPerf::Scope cost(NpcPerf::Layer::Skill);

	ChooseSkill(now);

	if (currentSkill)
		currentSkill->Update(*context);
}

// Facing an entity is allowed only while the Mind sees it (4.1 rule 2): the body is given the place the Mind holds for it, never the entity
// itself. A skill that asks for an entity it does not see gets Movement.
void NpcBase::FaceWhatItWasAskedToFace()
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
vec3 NpcBase::ComputeFacing(const vec3& moveDirection, float dt)
{
	return body.Facing(moveDirection, dt);
}

// The gun and the head follow the body's intent (§9); the aim pose turns the spine by what the spine can take and the
// head makes up the rest.
void NpcBase::UpdateWeaponPosture()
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
	animator->scared = panicking;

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
void NpcBase::LateUpdate()
{
	NpcPerf::Scope cost(NpcPerf::Layer::Late);

	// Once a frame for all of them: the messages that are due are sent and delivered (main thread, after every NPC's update).
	if (CombatCoordinator::Get() != nullptr)
	{
		static double messagesSteppedAt = -1.0;
		if (Time::GameTime != messagesSteppedAt)
		{
			messagesSteppedAt = Time::GameTime;
			StepMessages(Time::GameTime);
			PanicCrowd::StepAll(Time::GameTime, Time::DeltaTimeF);
		}
	}

	BodyLateUpdate();

	// The shots of the last update are heard (once a frame at most: the next shot is a few frames away).
	if (pendingGunshots.exchange(0) > 0)
		NpcSounds::Emit(NpcSoundType::Gunshot, Position, Id);

	if (dead)
		AnnounceDeath();

	// A snapshot for the HUD: the async update is over, so nothing writes the Mind while the HUD reads this.
	hudMeters.clear();

	if (dead) return;

	// A guard that is warning somebody shows the warning running out as the red half of its meter (15.3).
	const ConfrontSkill* confront = static_cast<const ConfrontSkill*>(FindSkill("confront"));

	for (const NpcMeter& meter : mind.Meters())
	{
		// A meter that is only eyeing a strange-looking person is silent: no meter, no icon (the tag is no crime).
		if (meter.eyeing) continue;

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

// A hitbox of the mesh by bone name, kept between frames (the list of bodies is short; a name search every frame is not free at
// hundreds of NPCs). Gone when the hitboxes are cleared, found again when they are rebuilt.
const Body* NpcBase::SampleHitbox(Body*& cached, const char* bone) const
{
	const std::vector<Body*>& bodies = mesh->hitboxBodies;
	if (cached == nullptr || std::find(bodies.begin(), bodies.end(), cached) == bodies.end())
		cached = mesh->FindHitboxByName(bone);
	return cached;
}

// The observation target of a body is what the others find: the pelvis, with its state as tags, as hard to see as the light
// makes it, and not there at all in a hiding spot. A living NPC is a target as before, with its squad on it.
void NpcBase::UpdateObservationTarget()
{
	observationTarget->tags.clear();
	observationTarget->active = true;
	observationTarget->isTriggeredNpc = false;
	observationTarget->position = Position + vec3(0.0f, profile.height * 0.28f, 0.0f);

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
			const float halfHeight = controller != nullptr ? controller->height * 0.5f : profile.height * 0.5f;
			observationTarget->chestPoint = chest != nullptr ? FromPhysics(chest->GetPosition()) : center + vec3(0.0f, halfHeight * 0.25f, 0.0f);
			observationTarget->headPoint = head != nullptr ? FromPhysics(head->GetPosition()) : center + vec3(0.0f, halfHeight - 0.15f, 0.0f);
			observationTarget->hasSamplePoints = true;
		}

		if (crouched)
			observationTarget->motion = moving ? TargetMotion::CrouchWalk : TargetMotion::CrouchStill;
		else if (flatSpeed > profile.walkSpeed * 1.5f)
			observationTarget->motion = TargetMotion::Run;
		else
			observationTarget->motion = moving ? TargetMotion::Walk : TargetMotion::Still;

		// A drawn weapon is seen from afar.
		observationTarget->noticeMaxDistanceMultiplier = body.Weapon() != NpcWeaponState::Holstered
			? std::max(profile.noticeMultiplier, NpcPerceptionTuning::Get().vision.armedMultiplier) : baseNoticeMultiplier;

		if (squad.empty() == false)
			observationTarget->tags.insert("squad:" + squad);
		if (NpcFactionTable::TraitsOf(fractionTag).authority)
			observationTarget->tags.insert("authority");

		// Down, or reeling from a blow: a friend who sees it comes to see what happened (the old in_trouble tag).
		if (stunnedRagdoll || Time::GameTime < painUntil)
			observationTarget->tags.insert("in_trouble");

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
bool NpcBase::Speak(const std::string& eventPath)
{
	if (VoiceSoundPlayer == nullptr) return false;

	const auto sound = FmodEventInstance::Create(eventPath);
	if (sound == nullptr) return false;

	VoiceSoundPlayer->Stop();
	VoiceSoundPlayer->SetSound(sound);
	VoiceSoundPlayer->Play();
	return true;
}

// ── Debug panel: look at an NPC ─────────────────────────────────────────────────────────────────────────────────
void NpcBase::UpdateDebugUI()
{
	if (dead || context == nullptr) return;

	const auto hit = Physics::LineTrace(Camera::position, Camera::position + Camera::Forward() * 500.0f, BodyType::CharacterCapsule, {}, { Player::Instance });
	if (hit.entity != this) return;

	const double now = Time::GameTime;

	ImGui::Begin("look at npc (new brain)");

	ImGui::Text("%s  %s", Id.c_str(), ClassName.c_str());
	ImGui::Text("alert: %s   panicking: %s", NpcAlertName(mind.alert), mind.Panicking() ? "yes" : "no");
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

	if (const CombatCoordinator* director = CombatCoordinator::Get())
	{
		std::vector<std::pair<SituationKind, std::string>> parts;
		director->MembershipsOf(Id, parts);

		for (const auto& part : parts)
		{
			NpcOrder order;
			std::string subject;
			CombatCoordinator::FindOrder(Id, part.first, order, subject);
			ImGui::Text("%s of %s: %s", SituationKindName(part.first), part.second.c_str(), NpcRoleName(order.role));
		}
	}

	ImGui::Separator();
	ImGui::Text("memory");

	for (const NpcRecord& record : mind.memory.Records())
	{
		const char* source = record.source == NpcRecordSource::Saw ? "saw" : (record.source == NpcRecordSource::Heard ? "heard" : (record.source == NpcRecordSource::Told ? "told" : "felt"));
		ImGui::Text("%s  %s  age %.1fs  certainty %.2f  %s", record.subject.c_str(), source, now - record.time, record.certainty, record.detail.c_str());
	}

	ImGui::End();
}
