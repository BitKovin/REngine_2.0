#pragma once

// With -reaction_debug: keys that act on the NPC under the crosshair, to try the body reaction by hand.
//   F8  push it (2 m/s, away from the camera)     F9  push it hard (4 m/s)
//   F10 make it fall                              F5  shoot it in the calf (it limps)
// Page Up / Page Down make every reaction stronger or weaker by a tenth, and the new strength shows for a moment.
namespace ReactionDebugKeys
{
	void Register();   // the input actions, once
	void Update();     // main thread, every frame
}
