#pragma once

#include "NpcSkill.h"

// Standing at a bell: the ring time, the shout, and the alarm itself, which tells the area what the ringer knows of the intruder.
// What the alarm runner and a fleeing NPC that reached a bell share.
struct BellRinging
{
	bool ringing = false;
	bool rung = false;
	double startedAt = 0.0;

	void Reset() { ringing = false; rung = false; }

	// One update at the bell (the caller has walked there): `bell` is the alarm point, `subject` the intruder.
	void Tick(NpcContext& context, const vec3& bell, const std::string& subject);

	json Serialize(double now) const;
	void Deserialize(const json& data, double now);
};

// Runs to an alarm point and rings it (NPC_AI_DESIGN.md §17.11). The director gives the job to one guard of a search that
// has seen the intruder; the guard runs there, stands at the bell for the ringing time and then rings it. Nobody is
// told anything before that: stopping the runner on the way (or at the bell) prevents the alarm.
class RaiseAlarmSkill : public NpcSkill
{
public:

	const char* Id() const override { return "raise_alarm"; }

	float Want(const NpcContext& context) const override;
	void Update(NpcContext& context) override;
	void Stop(NpcContext& context) override { ring.Reset(); }
	float MinCommit() const override { return 1.0f; }

	json Serialize(double now) const override;
	void Deserialize(const json& data, double now) override;
	std::string Describe(double now) const override;

private:

	BellRinging ring;
};
