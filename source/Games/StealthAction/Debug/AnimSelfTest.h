#pragma once

// -anim_selftest: runs the checks of the animation tools (AnimStudio/SelfTest.h) on this game's files and models and
// exits, with 0 when all of them pass.
//
//   StealthAction.exe -headless -no_map -anim_selftest

#ifndef DISTRIBUTION

void InitAnimSelfTestFromArguments();

#endif
