// 改蓝图前后的默认值（2.29.0）：撤销记录只管得到蓝图自己（变量定义、图、组件树）。类默认值、子蓝图和关卡实例上改过的值
// 在编译时整个重建，删变量、换类型、换父类以后再撤，变量回来了，值却没了。所以动手前先抄一份，撤掉并重新编译之后对一遍，没回去的写回去
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonValue.h"

class FProperty;
class UBlueprint;
class UObject;

namespace UELinkBp
{
	/** JSON 值的紧凑文本：比两个值一不一样、量长短用 */
	FString JsonLine(const TSharedPtr<FJsonValue>& V);

	/** 一批操作动过的默认值。只存路径和文本，不留对象指针：编译会把它们全换掉 */
	class FDefaultsKept
	{
	public:
		/** 写过一个属性。Component 空的是类默认值；同一个属性只记第一次，撤完要回到的是最早那个值 */
		void Wrote(UBlueprint* BP, const FString& Component, const FString& Path, const TSharedPtr<FJsonValue>& Prev);
		/** 删变量、改类型、改名之前调。变量还没编译进类时什么都不做 */
		void KeepVariable(UBlueprint* BP, const FName Name);
		/** 删组件之前调：关卡里的实例各自改过它的值。模板在组件树里，跟着撤销走，不用抄 */
		void KeepComponent(UBlueprint* BP, const FName Name);
		/** 换父类之前调：继承来的属性和 C++ 组件上设过的值 */
		void KeepParent(UBlueprint* BP);

		bool IsEmpty() const { return !Writes.Num() && !Values.Num(); }
		/** 抄过整个变量的：撤掉以后要先重新编译，生成的类上才有它们 */
		bool NeedsCompile() const { return Values.Num() > 0; }
		/** 撤掉（要编译的已经编译）之后调：和抄下来的比，没回去的写回去。返回写不回去的 */
		TArray<FString> Restore(UBlueprint* BP) const;
		/** 改成功、编译完之后调：同一批值现在是什么样，用户撤销以后又重做时照它 Restore */
		FDefaultsKept After(UBlueprint* BP) const;

	private:
		struct FWrote
		{
			FString Component;
			FString Path;
			TSharedPtr<FJsonValue> Prev;
		};
		struct FValue
		{
			FString Object;
			FName Prop;
			FString Text;
		};
		void Keep(UObject* Obj, FProperty* Prop, bool bAlways);
		void KeepAll(UObject* Obj, bool bAlways);

		TArray<FWrote> Writes;
		/** 写过的全部路径，包括整个值已经抄过、没进 Writes 的（After 用，不看 Prev） */
		TArray<FWrote> Touched;
		/** 类默认对象在最前，然后子蓝图，最后实例：照这个顺序写回去，跟着默认值走的不会盖掉自己改过的 */
		TArray<FValue> Values;
		TSet<FString> Seen;
		bool bReparented = false;
	};
}
