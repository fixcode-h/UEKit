// 改蓝图前后的检查（2.29.0）：名字能不能用、节点能不能放进这张图、成员和节点有没有人在用，
// 以及「这一步删了哪些节点、断了哪些线」——编译通过不代表没改坏，执行链断掉编译器不报
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

class UBlueprint;
class UEdGraph;
class UEdGraphNode;
class UEdGraphPin;
class UFunction;

namespace UELinkBp
{
	/**
	 * 新名字能不能用：空的、带不能用的字符、和已有的变量 / 函数 / 组件 / 事件或父类成员重名的返回 false。
	 * Old 是改名前的名字（没有就给 NAME_None）。骨架类要先是最新的，不然刚加的认不出、刚删的还算占着
	 */
	bool CheckNewName(UBlueprint* BP, const FString& New, const FName Old, FString& Error);
	/** 只看名字的写法（空的、有不能用的字符），不看重不重名：参数名、会自动改名的自定义事件用 */
	bool CheckNameText(const FString& Name, FString& Error);

	/** 这张图能不能改：分发器签名图、接口蓝图的图、数学表达式这类只读图不让动，改了签名会让所有绑定方报错 */
	bool CheckGraphEditable(UBlueprint* BP, UEdGraph* G, FString& Error);
	/** 建节点之前：这个节点类是不是给这种图用的（动画节点塞进普通蓝图，引擎会按动画蓝图强转，直接崩） */
	bool CheckNodeClass(const UClass* NodeClass, const UEdGraph* G, FString& Error);
	/** 建好之后：节点自己认不认这张图（事件进了函数图），不认就从图里拿掉并返回 false */
	bool CheckPlaced(UEdGraphNode* N, UEdGraph* G, FString& Error);
	/** 函数能不能在这张图里调：不给蓝图用的、函数图里的延迟节点（Delay）、只收纯函数的图 */
	bool CheckCallable(const UFunction* F, const UEdGraph* G, FString& Error);

	/** 函数最早声明在哪一层：父蓝图重写过的事件，事件节点上记的是最早那个类，照父蓝图找会以为没人重写过。F 可以为空 */
	UFunction* DeclaredFunction(UFunction* F);

	/** 「节点id.引脚名」，和 bp.edit 收的写法一样，结果里的 from / to 能直接拿去再连 */
	FString PinRef(const UEdGraphPin* Pin);
	/** 这个引脚现在的全部连线：[{from, to}] */
	TArray<TSharedPtr<FJsonValue>> LinksOf(UEdGraphPin* Pin);
	/**
	 * 连两个引脚。会断掉原来的执行线、断了以后那一段没人执行时默认返回 false；bReplace 才顶掉。
	 * 新接上的这一头顺着执行线还能走到原来那个节点时（插在中间）不算断。顶掉的都写进 Res 的 broke。
	 * FreshEntries 是这一批里新建的函数的入口：入口到返回节点那根线是引擎自动连的，可以直接顶
	 */
	bool ConnectPins(UEdGraphPin* From, UEdGraphPin* To, bool bReplace, const TSet<const UEdGraphNode*>& FreshEntries, TSharedPtr<FJsonObject>& Res, FString& Error);

	/** 谁在用一个成员 */
	struct FUses
	{
		/** 本蓝图里的节点 */
		TArray<UEdGraphNode*> Mine;
		/** 别的（已加载的）蓝图里的，每条「蓝图路径 的 图名 节点id 标题」 */
		TArray<FString> Others;
		bool Any() const { return Mine.Num() > 0 || Others.Num() > 0; }
		/** 每条「图名 节点id 标题」，别的蓝图里的前面带路径 */
		TArray<FString> Lines() const;
		/** 列成一句，太多时只列前面的 */
		FString Text() const;
	};
	/** 变量、组件、事件分发器：读写它的节点、绑定节点、组件事件 */
	FUses MemberUses(UBlueprint* BP, const FName Name);
	/** 函数或宏：调用它、把它绑到委托上的节点（不算它自己图里的），子蓝图里重写它的也算 */
	FUses GraphUses(UBlueprint* BP, UEdGraph* G);
	/** 自定义事件：同上。父类也有这个事件时是空的（删掉以后落回父类的） */
	FUses EventUses(UBlueprint* BP, const FName Name);
	/** 这个节点的输出还接着哪些节点（不算 Group 里要一起删的）；没有时是空的 */
	FString Downstream(const UEdGraphNode* N, const TSet<const UEdGraphNode*>& Group);
	/** 删一个节点；它在执行链中间（执行线一进一出）时把前面的接到后面去，后面那段不会变成没人调用的 */
	void RemoveHealed(UBlueprint* BP, UEdGraphNode* N);

	/** 改之前拍一张节点和连线，改完 Report 比出差别 */
	class FGraphShot
	{
	public:
		/** Skip 是马上要整张删掉的图：里面的节点不用一个个报。InOnly 给了就只看这一张图（只动一个节点时不用拍整个蓝图） */
		explicit FGraphShot(UBlueprint* BP, const UEdGraph* Skip = nullptr, const UEdGraph* InOnly = nullptr);
		/** 和现在比：没了的节点写 removedNodes，断了的线写 brokenLinks，新接上的写 reconnected；没有的字段不写 */
		void Report(UBlueprint* BP, TSharedPtr<FJsonObject>& Res) const;

	private:
		struct FShotNode
		{
			FString Graph;
			FString Id;
			FString Title;
		};
		struct FShotLink
		{
			const UEdGraphNode* A = nullptr;
			const UEdGraphNode* B = nullptr;
			FString From;
			FString To;
		};
		const UEdGraph* Only = nullptr;
		TMap<const UEdGraphNode*, FShotNode> Nodes;
		TMap<FString, FShotLink> Links;
	};
}
