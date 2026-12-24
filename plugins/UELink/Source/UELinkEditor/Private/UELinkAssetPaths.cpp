// 资源路径和包的小工具，说明见 UELinkAssetPaths.h
#include "UELinkAssetPaths.h"
#include "UELinkWrite.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "CoreGlobals.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace UELinkAssetPaths
{
	IAssetRegistry& AssetReg()
	{
		return FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	}

	FString PackageNameOf(const FString& Path)
	{
		FString Package = Path.TrimStartAndEnd();
		int32 Dot = INDEX_NONE;
		if (Package.FindChar(TEXT('.'), Dot))
		{
			Package = Package.Left(Dot);
		}
		return Package;
	}

	bool CanLookUp(const FString& Package)
	{
		return Package.StartsWith(TEXT("/")) && Package.Len() <= 500 && !Package.EndsWith(TEXT("/")) && !Package.Contains(TEXT("//")) && !Package.Contains(TEXT(":")) && !Package.Contains(TEXT("."));
	}

	bool SplitAssetPath(const FString& Path, FString& Package, FString& Name, FString& Error)
	{
		Package = PackageNameOf(Path);
		// 太长的名字做成 FName 会直接断言
		if (Package.Len() > 500)
		{
			Error = TEXT("资源路径太长了，要写成 /Game/目录/名字");
			return false;
		}
		FText Why;
		if (!FPackageName::IsValidLongPackageName(Package, false, &Why))
		{
			Error = FString::Printf(TEXT("资源路径不对：%s（%s）。要写成 /Game/目录/名字"), *Path, *Why.ToString());
			return false;
		}
		Name = FPackageName::GetShortName(Package);
		return true;
	}

	bool PackageExists(const FString& Package)
	{
		if (FPackageName::DoesPackageExist(Package))
		{
			return true;
		}
		// 丢掉的新资源会留下一个空包，等垃圾回收才没：里面什么都没有就不算占着名字，不然放弃之后没法用原来的名字重建。
		// 还有同名对象（已经作废、没回收的也算）时仍算存在：在它上面再建一个，引擎会直接断言
		UPackage* Pkg = FindPackage(nullptr, *Package);
		if (!Pkg)
		{
			return false;
		}
		const FString Name = FPackageName::GetShortName(Package);
		return !UPackage::IsEmptyPackage(Pkg) || FindObject<UObject>(Pkg, *Name) != nullptr || FindObject<UObject>(Pkg, *(Name + TEXT("_C"))) != nullptr;
	}

	FString FileOf(const FString& Package)
	{
		FString File;
		if (FPackageName::DoesPackageExist(Package, &File))
		{
			return FPaths::ConvertRelativePathToFull(File);
		}
		const UPackage* Pkg = FindPackage(nullptr, *Package);
		const FString Ext = Pkg && Pkg->ContainsMap() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension();
		// 用 Try 版：LongPackageNameToFilename 碰到没挂载的根会直接 Fatal，编辑器就没了
		if (!FPackageName::TryConvertLongPackageNameToFilename(Package, File, Ext))
		{
			return FString();
		}
		return FPaths::ConvertRelativePathToFull(File);
	}

	bool IsExternalPackage(const FString& Package)
	{
		return Package.Contains(TEXT("/__ExternalActors__/")) || Package.Contains(TEXT("/__ExternalObjects__/"));
	}

	TArray<FString> ExternalRoots(const FString& MapPackage)
	{
		// /Game/Maps/Town → /Game/__ExternalActors__/Maps/Town/（引擎固定的放法）
		TArray<FString> Out;
		const int32 Slash = MapPackage.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1);
		if (MapPackage.StartsWith(TEXT("/")) && Slash != INDEX_NONE)
		{
			const FString Root = MapPackage.Left(Slash);
			const FString Rest = MapPackage.Mid(Slash);
			Out.Add(Root + TEXT("/__ExternalActors__") + Rest + TEXT("/"));
			Out.Add(Root + TEXT("/__ExternalObjects__") + Rest + TEXT("/"));
		}
		return Out;
	}

	void Related(FName Package, bool bReferencers, bool bHardOnly, TArray<FName>& Out)
	{
		UE::AssetRegistry::FDependencyQuery Query;
		if (bHardOnly)
		{
			Query.Required = UE::AssetRegistry::EDependencyProperty::Hard;
		}
		if (bReferencers)
		{
			AssetReg().GetReferencers(Package, Out, UE::AssetRegistry::EDependencyCategory::Package, Query);
		}
		else
		{
			AssetReg().GetDependencies(Package, Out, UE::AssetRegistry::EDependencyCategory::Package, Query);
		}
		Out.Remove(Package);
	}

	UObject* MainAssetOf(UPackage* Pkg)
	{
		if (!Pkg)
		{
			return nullptr;
		}
		const FString Name = FPackageName::GetShortName(Pkg->GetName());
		if (UObject* Obj = FindObject<UObject>(Pkg, *Name))
		{
			return Obj;
		}
		// 外部 Actor 的外层是关卡、不是这个包，按名字找不到
		return Pkg->FindAssetInPackage(RF_NoFlags);
	}

	bool RejectEnginePath(const FString& Package, FString& Error)
	{
		if (!AgentPanel::IsEnginePackage(Package))
		{
			return false;
		}
		Error = FString::Printf(TEXT("%s 在引擎自带内容里，写进去会影响本机所有项目：换成 /Game 下的路径"), *Package);
		return true;
	}

	FString NameList(const TArray<FString>& Names, int32 Max)
	{
		TArray<FString> Shown;
		for (int32 i = 0; i < Names.Num() && i < Max; ++i)
		{
			Shown.Add(Names[i]);
		}
		FString Text = FString::Join(Shown, TEXT("、"));
		if (Names.Num() > Shown.Num())
		{
			Text += FString::Printf(TEXT(" …共 %d 个"), Names.Num());
		}
		return Text;
	}

	FEngineErrors::FEngineErrors()
	{
		if (GLog)
		{
			GLog->AddOutputDevice(this);
		}
	}

	FEngineErrors::~FEngineErrors()
	{
		if (GLog)
		{
			GLog->RemoveOutputDevice(this);
		}
	}

	void FEngineErrors::Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category)
	{
		// 只收游戏线程的：存盘、改名都在游戏线程上做，别的线程打的多半不相干；这样也不用加锁
		if (V == nullptr || !IsInGameThread())
		{
			return;
		}
		const ELogVerbosity::Type Level = static_cast<ELogVerbosity::Type>(Verbosity & ELogVerbosity::VerbosityMask);
		if (Level == ELogVerbosity::Error || Level == ELogVerbosity::Fatal)
		{
			ErrorLines.AddUnique(FString(V).Left(300));
		}
		else if (Level == ELogVerbosity::Warning)
		{
			WarningLines.AddUnique(FString(V).Left(300));
		}
	}

	FString FEngineErrors::Text(const TCHAR* Fallback) const
	{
		const TArray<FString>& From = ErrorLines.Num() ? ErrorLines : WarningLines;
		if (From.Num() == 0)
		{
			return FString(Fallback);
		}
		TArray<FString> Shown;
		for (int32 i = 0; i < From.Num() && i < 3; ++i)
		{
			Shown.Add(From[i]);
		}
		return FString::Join(Shown, TEXT("；"));
	}
}
