#include "Core/GameTestClock.h"

#include "HAL/PlatformTime.h"
#include <atomic>

namespace
{
	/** 只在游戏线程上读写 */
	double GClockLastRealSeconds = 0.0;
	/** 日志回调在别的线程上读 */
	std::atomic<double> GClockPausedSeconds{0.0};
}

double GameTestClock::Now()
{
	const double Real = FPlatformTime::Seconds();
	if (IsInGameThread())
	{
		const double Gap = GClockLastRealSeconds > 0.0 ? Real - GClockLastRealSeconds : 0.0;
		if (Gap > StallSeconds)
		{
			// 留一帧的量：卡住前后那一帧本来就要算进去
			GClockPausedSeconds.store(GClockPausedSeconds.load() + Gap - 0.1);
		}
		GClockLastRealSeconds = Real;
	}
	return Real - GClockPausedSeconds.load();
}

double GameTestClock::PausedSeconds()
{
	return GClockPausedSeconds.load();
}
