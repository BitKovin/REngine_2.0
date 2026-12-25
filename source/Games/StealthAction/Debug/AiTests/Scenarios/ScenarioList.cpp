// Every scenario the suite knows; each tier registers its own in its file.

#include "../AiTest.h"

#ifndef DISTRIBUTION

namespace AiTest
{
	void RegisterNpcScenarios();

	void RegisterAllScenarios()
	{
		RegisterNpcScenarios();
	}
}

#endif
