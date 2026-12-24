// bp.node_search / bp.edit 放节点用的动作库（2.29.0 从 AgentPanelBlueprintEdit.cpp 拆出来）：
// 和编辑器右键菜单同一个来源、同一套过滤（FBlueprintActionFilter），搜得到的就放得进去
#pragma once

#include "CoreMinimal.h"

class UBlueprint;
class UBlueprintNodeSpawner;
class UEdGraph;
class UEdGraphNode;
class UFunction;

namespace UELinkBp
{
	struct FSpawnerHit
	{
		UBlueprintNodeSpawner* Spawner = nullptr;
		/** 动作挂在哪个类或资源名下，过滤时要用 */
		const UObject* ActionOwner = nullptr;
		FString Name;
		FString Category;
		FString Owner;
		int32 Score = 0;
	};

	FString SpawnerKey(const UBlueprintNodeSpawner* Sp);
	/** 按名字、函数名、关键字搜，只留能放进这张图的，对得越准越靠前 */
	void SearchSpawners(UBlueprint* BP, UEdGraph* Graph, const FString& Query, TArray<FSpawnerHit>& Out);
	/** 按 node_search 给的键放一个节点。同名事件已经有了时引擎会直接返回原来那个，这时 bExisting 为真 */
	UEdGraphNode* SpawnByKey(UBlueprint* BP, UEdGraph* G, const FString& Key, bool& bExisting, FString& Error);
	/** 放一个函数调用节点，节点类由引擎选（数组、数据表、材质参数集这些函数有各自的节点类） */
	UEdGraphNode* SpawnCall(UEdGraph* G, UFunction* F, FString& Error);
	/** 常用宏（ForEachLoop、ForLoop、DoOnce、Gate、IsValid…）在引擎的标准宏库里 */
	UEdGraph* FindStandardMacro(const FString& Name);
	/** 「类名.函数名」或只写函数名（先在这个蓝图和父类上找，再到常用函数库里找） */
	UFunction* FindFunction(UBlueprint* BP, const FString& Spec, FString& Error);
}
