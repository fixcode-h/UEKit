// 兜底重载（require 或按文件，2.27；2.28 改成一批一起）：重新执行模块文件、新旧配对、把 Lua 堆里的旧引用换掉。
// 用法：建一个 FLuaReloadBatch，每个模块调一次 Load，全部 Load 完调一次 Finish。
#pragma once

#include "CoreMinimal.h"

#if AGENT_PANEL_WITH_LUA

#include "lua.hpp"

namespace AgentPanelLuaImpl
{
	/** 一个模块重载的结果 */
	struct FReloadPatch
	{
		/** 新旧模块里配上对的函数数（同一个键旧的、新的都是 Lua 函数且不是同一个；子表里的、模块本身就是函数的也算） */
		int32 Functions = 0;
		/**
		 * 其中和已加载的不一样的函数数（比去掉调试信息的字节码，函数体或起止行变了都算）：重新加载总会得到新的函数对象，
		 * Functions 不能说明代码变了；这个为 0 说明加载回来的和原来一模一样（luac 项目没先编译、名字对错了文件）
		 */
		int32 Changed = 0;
		/** 新模块第一个函数的来源（chunkname，@ 后面的文件），看加载的是 .lua 还是 luac、是哪份 */
		FString Source;
		/** 堆里换掉的旧函数引用数（类表、子类拷的、实例上存的、回调表里存的、upvalue） */
		int32 Patched = 0;
		/** 接回旧表的新表数（2.28，模块表本身、子表、元表）：旧表里的数据保留，新函数读写的也是旧表 */
		int32 Tables = 0;
	};

	/** Finish 走的那一遍堆 */
	struct FReloadWalk
	{
		/** 走了多少个表和函数；0 = 没有要换的，没走 */
		int32 Nodes = 0;
		double Ms = 0.0;
		/** 堆太大没走完，可能还有旧引用没换 */
		bool bTruncated = false;
	};

	/**
	 * 一批一起重载的模块（2.28）。以前一个模块走一遍整个 Lua 堆，一次重载二十个就走二十遍；现在先把每个模块重新执行、配好对，
	 * 合成一张对照表（旧函数 → 新函数、新表 → 旧表），最后只走一遍堆，用时和模块数基本无关。
	 *
	 * 新表也要换回旧表：重新执行文件会得到一张新的模块表，新函数里写的 `M.count` 用的是这张新表；只把新函数拷回旧表的话，
	 * 模块状态就分成两份——外面 require 到的是旧表，模块自己读写的是新表。所以旧表（和里面的子表）留着、数据不动，
	 * 凡是指向新表的地方都换成旧表。只有这次执行里新建的表才换：新代码引用的别的模块的表、全局表是大家共用的，换了会全乱。
	 *
	 * 构造时在 L 的栈上放几张工作表，析构时把栈恢复原样；这期间 L 的栈要由调用方保持平衡。
	 */
	class FLuaReloadBatch
	{
	public:
		explicit FLuaReloadBatch(lua_State* InState);
		~FLuaReloadBatch();
		FLuaReloadBatch(const FLuaReloadBatch&) = delete;
		FLuaReloadBatch& operator=(const FLuaReloadBatch&) = delete;

		/**
		 * 重新执行一个模块并配对：InFile 为空时清掉 package.loaded[InName] 再 require；给了就加载这个文件（.lua 或 luac），照 require 的约定拿模块。
		 * 返回它的序号（Patch 用）；失败返回 INDEX_NONE、OutError 写原因，旧模块原样放回去，前面已经重载好的不受影响。
		 */
		int32 Load(const FString& InName, const FString& InFile, FString& OutError);

		/** 全部模块执行完以后调一次：走一遍 Lua 堆，把旧引用换掉。没有要换的就不走。 */
		void Finish();

		const FReloadPatch& Patch(int32 InIndex) const { return Patches[InIndex]; }
		const FReloadWalk& GetWalk() const { return Walk; }

	private:
		/** 一对表是什么关系，决定字段怎么并 */
		enum class EPair : uint8
		{
			/** 模块表、模块里套着的表 */
			Fields,
			/** 元表：继承链（__index / __newindex）以新代码为准，别的文件里的元方法不全堆替换（类库的元方法常是大家共用的） */
			Meta,
		};

		/** 配对时一路带着的东西：这个模块配上的表（栈上的列表，奇数位旧、偶数位新）、各是什么关系、这次执行新建了哪些、第几个模块 */
		struct FPairing
		{
			int Pairs = 0;
			TArray<EPair> Kinds;
			const TSet<const void*>* Born = nullptr;
			/** 新函数的来源 → 模块自己的旧函数该有的来源；同一个键上别的来源的旧函数是别人的，不在堆里换 */
			TMap<FString, FString> Homes;
			int32 Index = 0;
		};

		void CollectFixed(int InLoaded);
		void PairModule(int InOld, int InNew, const TSet<const void*>& InBorn, int32 InIndex);
		void AddPair(int InOld, int InNew, EPair InKind, bool bInSwap, FPairing& InOut);
		bool TryPair(int InOld, int InNew, EPair InKind, FPairing& InOut);
		void MergeFields(int InOld, int InNew, EPair InKind, FPairing& InOut);
		void MergeMeta(int InOld, int InNew, bool bInModule, FPairing& InOut);
		void PairFunction(int InOld, int InNew, bool bInSwap, int32 InIndex);
		void RebindNew(const FPairing& InPairing);

		bool Visit(int InIdx);
		void Enqueue(int InIdx);
		void WalkQueue();
		void WalkTable(int InTable);
		void WalkFunction(int InFunction);
		void SwapKeys(int InTable, int32 InKeyCount);

		lua_State* State = nullptr;
		/** 构造前的栈顶 */
		int Base = 0;
		/** 栈上的工作表：对照表（旧函数 → 新函数、新表 → 旧表；走堆时没有要换的记 true，表示见过了）、待走的队列、待换的键、旧模块（走堆从它们开始） */
		int Marks = 0;
		int Queue = 0;
		int Keys = 0;
		int Roots = 0;
		int32 QueueCount = 0;
		int32 RootCount = 0;
		int32 MaxNodes = 0;
		int64 EntriesLeft = 0;
		/** 只走这次执行里新建的东西（RebindNew 用）；空 = 走整个堆 */
		const TSet<const void*>* OnlyBorn = nullptr;
		/** 要换掉的函数 / 表 → 第几个模块的 */
		TMap<const void*, int32> Owners;
		/** 不能当「旧表」去配对的：别的模块的表、按名字登记在注册表里的元表（UE 类的元表在这里） */
		TSet<const void*> Fixed;
		bool bFixedReady = false;
		TArray<FReloadPatch> Patches;
		FReloadWalk Walk;
	};
}

#endif
