// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FJsonObject;

/** 编辑器里打开地图进行到哪了（见 GameTestEditorMap::Poll）。 */
enum class EGameTestMapOpen : uint8
{
	Loading,
	Done,
	Failed,
};

/**
 * 编辑器里打开地图的共用入口（2.18.0）：level.load 和 pie.ensure（脚本关联的测试地图）都走它。
 * 真正打开走 UELink 的 `editor.map`（和关卡编辑器「打开关卡」同一个入口，压住加载中的对话框，不弹保存提示）。
 */
class GameTestEditorMap
{
public:
	/**
	 * 地图写法换成包名：包名、对象路径（/Game/A/B.B）、.umap 文件路径直接用；只写地图名或路径结尾时在资源注册表里找 World。
	 * 和 UELink editor.map 的认法一致；找不到、重名时返回 false，OutError 写清楚怎么办。非编辑器构建返回 false。
	 */
	static bool Resolve(const FString& InMap, FString& OutPackage, FString& OutError);

	/** UELink 有没有 editor.map（2.22.0 起）。 */
	static bool CanOpen();

	/**
	 * 发起打开（下一帧才真正加载）。OutResult 是 editor.map 的回包：`package`、`already`（已经是这张图，没有要等的）、`discarded`。
	 * bInDiscard=false 时当前关卡有没保存的改动会失败（OutError 列出哪些没保存），不丢用户的改动。
	 */
	static bool BeginOpen(const FString& InMap, bool bInDiscard, TSharedPtr<FJsonObject>& OutResult, FString& OutError);

	/** BeginOpen 之后每帧问一次：加载完了没有、成没成。OutMs 是加载用时（知道时）。 */
	static EGameTestMapOpen Poll(double& OutMs, FString& OutError);
};
