// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FJsonObject;
struct FGameTestStepFailure;
struct FGameTestStepRecord;

/**
 * 失败时「附近」的对象（2.13.0，T6）：这一步用到的控件的兄弟控件（或要找的界面里有名字的控件）此刻的
 * 可见性、能不能点、文字，再对目标控件中心做一次命中测试看它有没有被挡住。帮助判断「按钮在，但被遮住 / 被禁用」。
 *
 * 完整清单写进失败目录的 nearby.json，payload.triage.nearby 只记 `{file, count, subject, covered?, disabled?}`。
 * 只读，只在游戏线程上用；世界没了返回空。
 */
namespace GameTestTriageNearby
{
	/** 一个界面里最多列几个控件：够看清周围，又不至于把整棵树抄一遍（整棵树在证据的 widgets.json 里）。 */
	constexpr int32 MaxItems = 40;

	GAMETEST_API TSharedPtr<FJsonObject> Capture(const FGameTestStepRecord& InRecord, const FGameTestStepFailure& InFailure);
}
