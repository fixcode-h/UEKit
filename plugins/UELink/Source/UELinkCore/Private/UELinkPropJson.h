// 属性读写的内部小工具：FromJson（UELinkFromJson.cpp）、CallFunction（UELinkCallFunction.cpp）、WriteProperty（UELinkWrite.cpp）
// 和容器编辑（UELinkPropEdit.cpp）共用
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonValue.h"
#include "UObject/UnrealType.h"

namespace AgentPanel
{
	struct FResolved;
	struct FWriteResult;

	/** 紧凑 JSON 文本：量大小、写进报错用 */
	FString JsonText(const TSharedPtr<FJsonValue>& V);

	/** 一个属性值的临时存放：先在这里改，全部成功才拷回对象，失败时对象一个字节都没动过 */
	struct FTempValue
	{
		FProperty* Prop;
		void* Mem;

		explicit FTempValue(FProperty* InProp, const void* CopyFrom = nullptr) : Prop(InProp), Mem(InProp->AllocateAndInitializeValue())
		{
			if (CopyFrom)
			{
				Prop->CopyCompleteValue(Mem, CopyFrom);
			}
		}
		~FTempValue() { Prop->DestroyAndFreeValue(Mem); }
		FTempValue(const FTempValue&) = delete;
		FTempValue& operator=(const FTempValue&) = delete;
		void* Get() const { return Mem; }
	};

	/**
	 * 从 JSON 转出来的新值里，文字（FText）只有字面内容，没有本地化的命名空间和 key：和原来一样的换回原来那个，换了内容的配好 key
	 * （UELinkTextKeys.cpp）。要改的那段来自字符串表、或者 NSLOCTEXT 这类写法读不懂时写 Error 并返回 false
	 */
	bool KeepTextIds(FProperty* Prop, const void* Old, void* New, FString& Error);

	/** 同一个属性的两个值一样不一样（C++ 定长数组逐项比） */
	bool SamePropValue(const FProperty* Prop, const void* A, const void* B);

	/**
	 * 资源和编辑器关卡里的对象动手前的检查：只读属性、预览场景、值在另一个包里（要直接改那个资源）、引擎自带内容。
	 * 不能改时写 Error 并返回 false；WriteProperty 和 set 的容器写法共用
	 */
	bool CheckWritable(UObject* Target, const FResolved& R, FString& Error);

	/**
	 * 把转换好的值写进资源或编辑器关卡里的对象：通知编辑器、传给还等于旧值的子蓝图和实例、写完按路径重新读回 Out.Value。
	 * 不开事务、不标脏
	 */
	void CommitValue(const FResolved& R, const void* NewValue, EPropertyChangeType::Type Change, FWriteResult& Out);
}
