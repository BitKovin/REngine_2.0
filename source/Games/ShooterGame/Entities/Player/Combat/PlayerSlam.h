#pragma once

#include <Delay.hpp>

class Player;

// The slam (COMBAT_DESIGN.md, sections 2 and 7). Owned by Player.
//
// Crouch pressed twice in the air drives the player straight down; on the ground a shockwave launches the enemies near.
// Started while the player is launched it is the Meteor Slam: the wave is wider and hits harder, and flying enemies close to
// the player are spiked down along with it. Jump, Dash or a kick break it off. Numbers: LaunchTuning (Slam*, Meteor*).
class PlayerSlam
{
public:

	explicit PlayerSlam(Player* owner) : owner(owner) {}

	// After the movement and the kick: the dive's velocity is the one the physics uses.
	void Update();

	// Ends a dive with no shockwave (death, load, ladder, mantle).
	void Cancel() { diving = false; }

	bool IsSlamming() const { return diving; }

private:

	bool CanSlam() const;
	void Start();
	void UpdateDive();
	void SpikeEnemies() const;
	void Impact();

	Player* owner = nullptr;

	Delay secondPress;       // runs after a crouch press in the air
	bool diving = false;
	bool meteor = false;     // the player was launched when it started
	float diveTime = 0.0f;
};
