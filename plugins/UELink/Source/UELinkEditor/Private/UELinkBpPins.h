// 蓝图里「文字 / JSON → 类型和默认值」（2.29.0 从 AgentPanelBlueprintEdit.cpp 拆出来）：
// 引脚类型的写法、引脚默认值、变量默认值。写不进去的要报出来，不能写成空的还算成功
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonValue.h"

class UBlueprint;
class UEdGraphPin;
struct FEdGraphPinType;

namespace UELinkBp
{
	/** Agent 写的类型文字 → 引脚类型：bool、float、Vector、枚举名、类名、class<类>、soft<类>，外面可套 array<> / set<> / map<键,值> */
	bool ParseType(const FString& Raw, FEdGraphPinType& T, FString& Error);
	/**
	 * 设引脚默认值，add_node 的 pins 和 set_pin 共用。向量、旋转收 {X,Y,Z}、[x,y,z] 和文本，其他结构体收 {字段: 值}，
	 * 枚举收名字或显示名，资源和类收路径。转不了、编辑器不认的返回 false，原来的默认值不动。OutText 是写进去之后的值；
	 * 和原来一样时不写，bOutSame 为真
	 */
	bool SetPinDefault(UEdGraphPin* Pin, const TSharedPtr<FJsonValue>& Value, FString& OutText, bool& bOutSame, FString& Error);
	/** 变量默认值 → 变量定义里存的文本：按骨架类上这个变量的真实类型转一遍，转不了返回 false。变量要已经在骨架类上 */
	bool VariableDefaultText(UBlueprint* BP, const FName Name, const TSharedPtr<FJsonValue>& Value, FString& OutText, FString& Error);
}
