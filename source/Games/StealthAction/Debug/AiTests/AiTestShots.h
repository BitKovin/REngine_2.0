#pragma once

// Debug tool: pictures of a running AI test scenario, so a person can judge how natural the NPCs' movement looks (-ai_shots).
//
//   StealthAction.exe -headless -no_map -ai_test <scenario> -ai_runs 1 -ai_shots 2 [-ai_shot_view top|oblique] [-ai_shot_height 22] [-ai_shot_follow civilian_3]
//
//   -ai_shots <seconds>        a picture every that many simulated seconds, the first one at that time. Without this option
//                              nothing changes at all.
//   -ai_shot_view top|oblique  where the camera stands (default top). top: `height` metres straight above the centre, looking
//                              down. oblique: 14 m up and 14 m back (along -Z), looking at the centre, so facing and posture
//                              show; both offsets scale by max(1, boxHalfSize / 10) so a wide crowd still fits.
//   -ai_shot_height <metres>   how high the top view stands (top view only). Without it the top view picks its height so the
//                              flat bounding box of all living NPCs and the puppet, grown by 3 m on every side, fits the
//                              picture (never less than 8 m).
//   -ai_shot_follow <name>     centre the pictures on the NPC with this name (the name the trace CSV writes, e.g. civilian_3):
//                              the top view stands 7 m above it (unless -ai_shot_height is given), the oblique one 5 m up and
//                              5 m back. When no living NPC has the name, the pictures fall back to framing the whole crowd
//                              and a warning is logged once per run.
//
// The centre of a picture is the middle of the flat bounding box of all living NPCs and the puppet, grown by 3 m on every
// side, at the puppet's floor height - or the followed NPC with -ai_shot_follow. Every picture shows, 2 m above each head
// (above the head so the body does not hide them), where the NPC looks (red line, 1.5 m, the gaze yaw the trace writes) and how
// it moves (green line, half a second of travel), and marks the puppet with a magenta point. The pictures go to
// SaveData/ai_shots/<scenario>_run<run>_t<seconds>.png; the pictures an earlier run of the same scenario left there are
// removed when the run starts. See AiTest.h for the tests themselves.

#ifndef DISTRIBUTION

#include <string>

#include <glm/glm.hpp>

namespace AiTest
{
	class Ctx;

	namespace Shots
	{
		// The two halves of one picture, both called by Ctx::Step around the finish frame. They do nothing unless -ai_shots was given.
		//
		// AimCamera runs after the game step (the player points the camera during it) and before the finish frame, which builds the
		// view from Camera::position and Camera::rotation: when the scenario time reached the next multiple of the interval it points
		// the camera at the action and draws the facing and velocity marks (DebugDraw, before the finish frame finalizes them).
		// True when this step takes a picture.
		bool AimCamera(const Ctx& ctx);

		// Takes the picture AimCamera announced: asks Screenshot for the next presented frame and renders it, since nothing is
		// rendered during a scenario otherwise. Clears the debug marks afterwards, so they show in the picture frame only.
		void Take(const Ctx& ctx);

		// A film of one reaction, to judge how it looks (-reaction_look, Scenarios/Reaction.cpp): until StopFilm the camera
		// stays at `eye` looking at `target`, every step is rendered and every other one is saved as frame_0000.png and so
		// on in `directory`, 15 pictures a second.
		void Film(const std::string& directory, const glm::vec3& eye, const glm::vec3& target);
		void MoveFilm(const glm::vec3& target);   // the camera goes along and keeps its angle
		void StopFilm();
		// The length of the next game step. A film can run at the uneven frame times of real play instead of the fixed step of
		// the tests, which hides what shakes only then: -look_fps <frames a second> [-look_jitter <share>, default 0.25].
		float StepLength();
		int FilmFrames();   // pictures asked for so far
		// Sleeps until a thirtieth of a second has passed since the last call. A film renders no faster than that: it has no
		// use for a graphics card running flat out. The fixed steps of the game are not touched.
		void PaceRender();
	}
}

#endif
