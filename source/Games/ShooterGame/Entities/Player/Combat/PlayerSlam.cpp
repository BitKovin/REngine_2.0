#include "PlayerSlam.h"
#include "LaunchBlast.h"
#include "LaunchTuning.h"

#include "../Player.hpp"
#include "../../Enemy/Enemies/NpcHumanBase.h"

#include <Camera.h>
#include <Entities/SoundPlayer.h>
#include <Input.h>
#include <Time.hpp>

#include <cmath>

bool PlayerSlam::CanSlam() const
{
	return owner->started && !owner->dead && !owner->IsMantling() && !owner->IsOnLadder() && !owner->on_bike
		&& !owner->kick.OwnsMovement();
}

void PlayerSlam::Update()
{
	if (diving)
	{
		UpdateDive();
		return;
	}

	if (!CanSlam() || owner->OnGround())
	{
		secondPress.AddDelay(-1.0);
		return;
	}

	// The first press crouches (or stands up) as usual, only the second one within the time slams.
	if (!Input::GetAction("crouch")->Pressed()) return;

	if (secondPress.Wait())
	{
		secondPress.AddDelay(-1.0);
		Start();
	}
	else
	{
		secondPress.AddDelay(LaunchTuning::SlamDoublePressTime);
	}
}

void PlayerSlam::Start()
{
	diving = true;
	diveTime = 0.0f;
	meteor = owner->launch.IsLaunched();

	// The slam owns the player's motion from here: no launch arc, float or dash under it.
	owner->launch.Clear(owner->controller);
	owner->dashProgress.AddDelay(-1);
	owner->wasDashing = false;
	owner->StopSlide();

	owner->velocity = vec3(0.0f, -LaunchTuning::SlamSpeed, 0.0f);
	owner->controller.SetVelocity(owner->velocity);
}

void PlayerSlam::UpdateDive()
{
	if (!CanSlam() || Input::GetAction("jump")->Pressed() || Input::GetAction("dash")->Pressed())
	{
		Cancel();
		return;
	}

	const float dt = Time::DeltaTimeF;
	if (dt <= 0.0f) return;   // paused
	diveTime += dt;

	// Down: on the ground, or on something that stopped the fall (a prop, an enemy's head).
	const bool stopped = diveTime > 0.05f && owner->controller.GetVelocity().y > -LaunchTuning::SlamSpeed * 0.5f;
	if (owner->controller.onGround || stopped)
	{
		Impact();
		return;
	}

	if (diveTime > LaunchTuning::SlamMaxTime)
	{
		Cancel();
		return;
	}

	owner->velocity = vec3(0.0f, -LaunchTuning::SlamSpeed, 0.0f);
	owner->controller.SetVelocity(owner->velocity);

	if (meteor)
		SpikeEnemies();
}

void PlayerSlam::SpikeEnemies() const
{
	for (NpcHumanBase* npc : LaunchBlast::FindEnemies(owner->Position, LaunchTuning::MeteorSpikeRadius))
	{
		// Only the ones in the air, and each one once: after that it falls as fast as the player.
		if (!npc->IsLaunched() || npc->launch.GetMotion().y < -LaunchTuning::SlamSpeed * 0.5f) continue;

		npc->LaunchBallistic(vec3(0.0f, -LaunchTuning::SlamSpeed, 0.0f), LaunchTuning::BlastGravityScale);
	}
}

void PlayerSlam::Impact()
{
	diving = false;

	owner->velocity = vec3(0.0f);
	owner->controller.SetVelocity(vec3(0.0f));

	const vec3 feet = owner->controller.GetPosition() - vec3(0.0f, owner->controller.height * 0.5f, 0.0f);
	const float radius = meteor ? LaunchTuning::MeteorRadius : LaunchTuning::SlamRadius;
	const float damage = meteor ? LaunchTuning::MeteorDamage : LaunchTuning::SlamDamage;

	for (NpcHumanBase* npc : LaunchBlast::FindEnemies(feet, radius))
	{
		// The wave runs along the ground (an enemy's feet are 1 m below its center).
		if (std::abs(npc->Position.y - 1.0f - feet.y) > LaunchTuning::SlamWaveHeight) continue;

		LaunchBlast::Damage(npc, damage);
		LaunchBlast::Throw(npc, feet, vec3(0.0f), LaunchTuning::SlamWaveSpeed, LaunchTuning::SlamWaveUpSpeed);
	}

	// Placeholders until the slam has its own effect: the explosion's look for the meteor, an existing deep hit as the sound.
	if (meteor)
		LaunchBlast::ShowPop(feet + vec3(0.0f, 0.3f, 0.0f), radius * 0.5f);
	SoundPlayer::PlayOneshot("event:/General/BassDrop", 3.0f, 1.0f, true);

	Camera::AddCameraShake(CameraShake(
		0.02f,                                         // interp in
		0.35f,                                         // duration
		vec3(0.0f, -0.08f, 0.0f),                      // position amplitude
		vec3(0.0f, 20.0f, 0.0f),                       // position frequency
		vec3(LaunchTuning::SlamShakeDegrees, 0.6f, 0.0f), // rotation amplitude (degrees)
		vec3(24.0f, 28.0f, 0.0f),                      // rotation frequency
		1.0f,                                          // falloff
		CameraShake::SingleWave));
}
