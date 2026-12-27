#pragma once

#ifndef DISTRIBUTION

#include <string>

#include <glm/glm.hpp>

// Films a scene of the AI tests (-reaction_look, Scenarios/Reaction.cpp), to judge how it looks: from Start to Stop every step
// is rendered, and 15 pictures a second are saved in a folder as frame_0000.png, frame_0001.png...
namespace AiTest::Film
{
	void Start(const std::string& directory, const glm::vec3& eye, const glm::vec3& target);
	void Move(const glm::vec3& target);   // the camera goes along and keeps its angle
	void Stop();

	int Frames();   // pictures asked for so far

	// The length of the next game step. A film can run at the uneven frame times of real play instead of the fixed step of
	// the tests, which hides what shakes only then: -look_fps <frames a second> [-look_jitter <share>, default 0.25].
	float StepLength();

	void AimCamera();     // after the game step
	void TakePicture();   // after the finish frame

	// Sleeps until a thirtieth of a second has passed since the last call: a film has no use for a graphics card running flat out.
	void PaceRender();
}

#endif
