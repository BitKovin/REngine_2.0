#include "AiTestFilm.h"

#ifndef DISTRIBUTION

#include "AiTest.h"

#include <EngineMain.h>
#include <SDL2/SDL_timer.h>
#include <Camera.h>
#include <MathHelper.hpp>
#include <Screenshot.h>
#include <Time.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>

namespace AiTest::Film
{
	namespace
	{
		constexpr float PictureTime = 1.0f / 15.0f;

		bool running = false;
		std::string directory;
		glm::vec3 eye, target;
		int step = 0;
		int frames = 0;
		float nextPicture = 0.0f;   // seconds of the scene until then

		void Render()
		{
			PaceRender();
			EngineMain::MainInstance->Render();
			EngineMain::MainInstance->FinishRender();
		}

		void RemovePictures(const std::string& folder)
		{
			std::error_code error;
			for (const auto& entry : std::filesystem::directory_iterator(folder, error))
			{
				if (entry.path().extension() == ".png")
					std::filesystem::remove(entry.path(), error);
			}
		}

		float ArgumentOr(const char* name, float otherwise)
		{
			const auto& arguments = EngineMain::MainInstance->Arguments;
			const auto found = arguments.find(name);
			return found != arguments.end() && found->second.empty() == false ? static_cast<float>(std::atof(found->second[0].c_str())) : otherwise;
		}
	}

	void Start(const std::string& newDirectory, const glm::vec3& newEye, const glm::vec3& newTarget)
	{
		std::error_code error;
		std::filesystem::create_directories(newDirectory, error);
		RemovePictures(newDirectory);

		running = true;
		directory = newDirectory;
		eye = newEye;
		target = newTarget;
		step = 0;
		frames = 0;
		nextPicture = 0.0f;
	}

	void Move(const glm::vec3& newTarget)
	{
		eye += newTarget - target;
		target = newTarget;
	}

	void Stop()
	{
		if (running == false) return;
		running = false;

		// The last pictures are written while later frames are rendered.
		for (int i = 0; i < 3; i++)
			Render();
	}

	int Frames()
	{
		return frames;
	}

	float StepLength()
	{
		const float fps = running ? ArgumentOr("look_fps", 0.0f) : 0.0f;
		if (fps <= 0.0f)
			return StepSeconds;

		const float share = ArgumentOr("look_jitter", 0.25f);
		static std::mt19937 random(1);
		return std::uniform_real_distribution<float>(1.0f - share, 1.0f + share)(random) / std::max(10.0f, fps);
	}

	void AimCamera()
	{
		if (running == false) return;

		Camera::position = eye;
		Camera::rotation = MathHelper::FindLookAtRotation(eye, target);
		Camera::FOV = 45.0f;
	}

	void TakePicture()
	{
		if (running == false) return;

		// What is drawn lags the game: the first steps only render, or picture 0 would miss what the camera just turned to.
		nextPicture -= Time::DeltaTimeF;
		if (step++ >= 3 && nextPicture < 0.001f)
		{
			nextPicture = std::max(0.0f, nextPicture + PictureTime);
			char name[32];
			snprintf(name, sizeof(name), "/frame_%04d.png", frames++);
			Screenshot::Request(directory + name);
		}
		Render();
	}

	void PaceRender()
	{
		static Uint64 last = 0;
		const Uint64 since = SDL_GetTicks64() - last;
		if (since < 34)
			SDL_Delay(static_cast<Uint32>(34 - since));
		last = SDL_GetTicks64();
	}
}

#endif
