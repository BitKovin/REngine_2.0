// RenderCameraManager.cpp - cameras other than the main one that want a picture this frame (RENDERING_PLAN.md 5.5).
#include "RenderCameraManager.h"

#include "Renderer.h"

#include "../Time.hpp"
#include "../Logger.hpp"
#include "../Console/ConsoleRegister.h"

#include <algorithm>

void RenderCameraManager::Submit(RenderCamera* camera)
{
	// A camera submitted twice is kept once.
	if (std::find(submitted.begin(), submitted.end(), camera) == submitted.end())
		submitted.push_back(camera);
}

void RenderCameraManager::RenderAll()
{
	// The submitted cameras that want a picture this frame.
	std::vector<RenderCamera*> cameras;
	for (RenderCamera* camera : submitted)
	{
		if (camera->NeedsRender())
			cameras.push_back(camera);
	}

	// Oldest picture first; a camera that never rendered (last render time -1) comes first.
	std::sort(cameras.begin(), cameras.end(), [](RenderCamera* a, RenderCamera* b)
		{
			return a->GetLastRenderTime() < b->GetLastRenderTime();
		});

	// At most MaxCamerasPerFrame of them, each once.
	int rendered = 0;
	for (size_t i = 0; i < cameras.size() && (int)i < MaxCamerasPerFrame; i++)
	{
		RenderCamera* camera = cameras[i];
		Renderer::CurrentCamera = camera;
		Renderer::Instance->RenderView(camera);
		camera->Rendered();
		rendered++;
	}

	// The main camera draws next.
	Renderer::CurrentCamera = &Renderer::Instance->MainCamera;

	// render_camera_stats: once per real second, how many renders happened and each submitted camera's render count.
	if (LogStats)
	{
		static double lastStatsTime = -1.0;
		static int renderedSinceLog = 0;
		renderedSinceLog += rendered;

		if (lastStatsTime < 0.0 || Time::GameTimeNoPause - lastStatsTime >= 1.0)
		{
			Logger::Log("RenderCameras: submitted %d, rendered %d in the last second", (int)submitted.size(), renderedSinceLog);
			for (RenderCamera* camera : submitted)
				Logger::Log("  camera at (%.0f, %.0f, %.0f): RenderCount %d", camera->Position.x, camera->Position.y, camera->Position.z, camera->RenderCount);

			renderedSinceLog = 0;
			lastStatsTime = Time::GameTimeNoPause;
		}
	}
}

void RenderCameraManager::Clear()
{
	submitted.clear();
}

CONSOLE_FUNC("render_camera_stats", "render_camera_stats - toggles the once-per-second RenderCameraManager stats log")
{
	RenderCameraManager::LogStats = !RenderCameraManager::LogStats;
	Logger::Log("render_camera_stats: %s", RenderCameraManager::LogStats ? "on" : "off");
}
