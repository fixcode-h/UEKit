// 资源路径和包的小工具（2.29.0 从 AgentPanelAssetOps.cpp 拆出来）：资源通用层、存盘（UELinkAssetSave.cpp）、
// 改名删除撤回（UELinkAssetMove.cpp）共用。带命名空间名调用，不要在文件顶层 using（合并编译会和别的文件撞名）
#pragma once

#include "CoreMinimal.h"
#include "Misc/OutputDevice.h"

class IAssetRegistry;
class UObject;
class UPackage;

namespace UELinkAssetPaths
{
	IAssetRegistry& AssetReg();

	/** 包名：/Game/A/B、/Game/A/B.B、/Game/A/B.B_C、/Game/A/B.B:Sub 都取 /Game/A/B */
	FString PackageNameOf(const FString& Path);
	/**
	 * 外面给的包名能不能拿去 FindPackage：它名字叫「找」，碰到点和冒号却会把前半截加载、甚至新建成包，
	 * 新建时名字有 //、以 / 结尾、叫 None 都是直接 Fatal，太长的断言。拿不准的一律当没有这个包
	 */
	bool CanLookUp(const FString& Package);
	/** /Game/Dir/Name 或 /Game/Dir/Name.Name → 包名和资源名；写法不对返回 false 写 Error */
	bool SplitAssetPath(const FString& Path, FString& Package, FString& Name, FString& Error);
	bool PackageExists(const FString& Package);
	/** 包对应的磁盘文件（没加载、还没存过盘也能算）；包名对不上任何挂载点时返回空 */
	FString FileOf(const FString& Package);
	/** 世界分区 / 一 Actor 一文件的关卡里，单个 Actor（或文件夹）自己的包 */
	bool IsExternalPackage(const FString& Package);
	/** 关卡的外部 Actor / 外部对象包都在哪两个目录下（包名前缀，带结尾的 /） */
	TArray<FString> ExternalRoots(const FString& MapPackage);

	/** 引用关系：bReferencers 为真是「谁用了它」，否则是「它用了谁」；只算包之间的引用 */
	void Related(FName Package, bool bReferencers, bool bHardOnly, TArray<FName>& Out);
	/** 包里的主资源（和包同名的那个，外部 Actor 包是那个 Actor）；没有返回空 */
	UObject* MainAssetOf(UPackage* Pkg);

	/** 要写到引擎自带内容下时写 Error 并返回 true（资源还没建出来，没有对象可查，按包名判断） */
	bool RejectEnginePath(const FString& Package, FString& Error);

	/** 列几个名字，多了写「…共 N 个」：错误信息里用，别太长 */
	FString NameList(const TArray<FString>& Names, int32 Max = 10);

	/**
	 * 引擎做事期间打的错误和警告：存盘、改名、删除失败时引擎只回 false，原因只写在日志里。
	 * 构造时挂上 GLog、析构时摘掉，别的线程的日志不收；也能直接当 FSavePackageArgs::Error 用
	 */
	class FEngineErrors final : public FOutputDevice
	{
	public:
		FEngineErrors();
		virtual ~FEngineErrors() override;
		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override;
		virtual bool CanBeUsedOnAnyThread() const override { return true; }
		virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
		/** 前几条错误（没有错误时用警告）拼成一句；什么都没打时返回 Fallback */
		FString Text(const TCHAR* Fallback) const;

	private:
		TArray<FString> ErrorLines;
		TArray<FString> WarningLines;
	};
}
