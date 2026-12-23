#pragma once

// The preview of the animation tools: the game started with -anim_preview shows one character in an empty scene and is
// driven by the console command `anim <command> <json>`, over -console_stdin by the app that started it. Every command
// gets one line back, "[anim_preview] {json}" with "ok" and, when it failed, "error". The preview reads the files it is
// told to and writes none.

namespace AnimStudio
{
	// Takes over the frame when the game runs with -anim_preview; does nothing without it.
	void InitPreviewFromArguments();
}
