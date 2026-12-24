// 不让改动丢、不让改动漏记的两个操作（2.29.0）：
//   asset.rescue {packages?}   没保存的包另存一份到 Saved/UELink/Rescue/<时间>/，不碰原文件、不清脏标记
//   python.run {file}          执行一个 Python 脚本，回输出和这次改脏了哪些包（以前走控制台的 py 命令，改了什么没人知道）
// 编辑器和后台编辑器里都有。Python 不加模块依赖：没开 Python Editor Script Plugin 的项目照样能编译、加载 UELink，
// 所以经反射调它的 PythonScriptLibrary。
#include "AgentPanelBridge.h"
#include "AgentPanelBridgeUtil.h"
#include "AgentPanelEditorShared.h"
#include "AgentPanelLog.h"
#include "UELinkAssetPaths.h"

#include "CoreGlobals.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "Misc/DateTime.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/TransactionObjectEvent.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"

#include "UELinkCompat.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

// 不用匿名命名空间：单体编译时和别的文件的同名小函数会撞
namespace UELinkSafety
{
	/** 把一个包另存到 File：按自动保存的方式存，原包的脏标记、加载路径都不变 */
	bool SaveCopy(UPackage* Pkg, const FString& File, FString& Why)
	{
		if (!Pkg->IsFullyLoaded())
		{
			// 只加载了一部分的包存不了
			Pkg->FullyLoad();
		}
		UObject* Asset = UWorld::FindWorldInPackage(Pkg);
		if (!Asset)
		{
			Asset = Pkg->FindAssetInPackage();
		}
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true);
		const bool bNewlyCreated = Pkg->HasAnyPackageFlags(PKG_NewlyCreated);
		// 引擎存不成时只回 false，原因写在日志里，收下来带回去
		UELinkAssetPaths::FEngineErrors Errors;
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Standalone;
		Args.SaveFlags = SAVE_FromAutosave | SAVE_KeepDirty;
		Args.bWarnOfLongFilename = false;
		Args.bSlowTask = false;
		Args.Error = &Errors;
		const bool bSaved = UPackage::SavePackage(Pkg, Asset, *File, Args);
		// 只是留个底：原包还是没保存的，标记被引擎清掉了就还回去
		if (!Pkg->IsDirty())
		{
			Pkg->SetDirtyFlag(true);
		}
		if (bNewlyCreated && !Pkg->HasAnyPackageFlags(PKG_NewlyCreated))
		{
			Pkg->SetPackageFlags(PKG_NewlyCreated);
		}
		if (!bSaved)
		{
			Why = Errors.Text(TEXT("引擎没有存成，原因在 UE 的输出日志里"));
		}
		return bSaved;
	}

	/**
	 * 这个包里没保存的修改都算桥接做的：脚本自己开的事务会被记成「别人改过」，不清掉的话，脚本刚改的东西放弃不掉。
	 * 只对脚本动它之前没有用户手动改过的包调
	 */
	void ClaimEdits(const FString& Name)
	{
		ForgetEdits(Name);
		DirtyPackages().Add(Name);
	}

	/** Python 插件的函数库类；项目没开这个插件时为空 */
	UClass* PythonLibrary()
	{
		return FindObject<UClass>(nullptr, TEXT("/Script/PythonScriptPlugin.PythonScriptLibrary"));
	}

	/** 调 Python 函数库上一个回 bool 的静态函数；这个引擎版本没有它时返回 bMissing */
	bool CallPython(UClass* Library, const TCHAR* Name, const TSharedPtr<FJsonValue>& Args, bool bMissing)
	{
		UFunction* Func = Library->FindFunctionByName(FName(Name));
		UObject* Cdo = Library->GetDefaultObject();
		if (!Func || !Cdo)
		{
			return bMissing;
		}
		TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
		FString Ignored;
		bool bRet = false;
		return CallFunction(Cdo, Func, Args, Result, Ignored) && Result.IsValid() && Result->TryGetBoolField(TEXT("ret"), bRet) && bRet;
	}
}

bool AgentPanelEd::RescueDirty(const TArray<FString>& Packages, FString& OutDir, TArray<TPair<FString, FString>>& OutFiles, FString& Error)
{
	OutDir.Reset();
	OutFiles.Reset();
	TArray<UPackage*> List;
	TArray<FString> Failed;
	if (Packages.Num() == 0)
	{
		List = DirtyNow().Array();
		// 从没存过盘的新关卡最怕丢：磁盘上一份都没有
		List.Append(UnsavedNewLevels());
	}
	else
	{
		for (const FString& In : Packages)
		{
			const FString Name = UELinkAssetPaths::PackageNameOf(In);
			UPackage* Pkg = UELinkAssetPaths::CanLookUp(Name) ? FindPackage(nullptr, *Name) : nullptr;
			if (!Pkg)
			{
				Failed.Add(FString::Printf(TEXT("%s：没加载，没有没保存的改动（或者包名写错了）"), *In.Left(200)));
			}
			else if (Pkg->IsDirty())
			{
				// 没改过的跳过：磁盘上的就是最新的，不用留底
				List.AddUnique(Pkg);
			}
		}
	}
	for (UPackage* Pkg : List)
	{
		// 世界分区里删掉的 Actor 会留下一个空包，没有内容可存
		if (!Pkg || UPackage::IsEmptyPackage(Pkg))
		{
			continue;
		}
		if (OutDir.IsEmpty())
		{
			OutDir = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("UELink"), TEXT("Rescue"), FDateTime::Now().ToString(TEXT("%Y%m%d-%H%M%S"))));
		}
		const FString Name = Pkg->GetName();
		const FString Ext = Pkg->ContainsMap() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension();
		// 包名以 / 开头，去掉再拼：/Game/A/B → <目录>/Game/A/B.uasset
		const FString File = FPaths::Combine(OutDir, Name.RightChop(1) + Ext);
		FString Why;
		if (UELinkSafety::SaveCopy(Pkg, File, Why))
		{
			OutFiles.Emplace(Name, File);
		}
		else
		{
			Failed.Add(FString::Printf(TEXT("%s：%s"), *Name, *Why));
		}
	}
	if (Failed.Num())
	{
		Error = TEXT("有包没能另存：") + FString::Join(Failed, TEXT("；"));
		return false;
	}
	return true;
}

void AgentPanelEd::RegisterSafetyOps()
{
	FAgentPanelBridge& B = FAgentPanelBridge::Get();

	// ---------- 没保存的改动留个底 ----------
	B.AddOp(TEXT("asset.rescue"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		TArray<FString> Packages;
		const TSharedPtr<FJsonValue> Given = A->TryGetField(TEXT("packages"));
		if (Given.IsValid() && !Given->IsNull())
		{
			const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
			if (!Given->TryGetArray(Arr) || !Arr)
			{
				Error = TEXT("packages 要写成包名的数组；不写就是全部没保存的包");
				return false;
			}
			for (const TSharedPtr<FJsonValue>& V : *Arr)
			{
				FString S;
				if (V.IsValid() && V->TryGetString(S) && !S.TrimStartAndEnd().IsEmpty())
				{
					Packages.Add(S);
				}
			}
		}
		FString Dir;
		TArray<TPair<FString, FString>> Files;
		const bool bOk = RescueDirty(Packages, Dir, Files, Error);
		// 有没存成的也把存成的带回去
		TArray<TSharedPtr<FJsonValue>> Items;
		for (const TPair<FString, FString>& F : Files)
		{
			TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetStringField(TEXT("package"), F.Key);
			O->SetStringField(TEXT("file"), F.Value);
			Items.Add(JObj(O));
		}
		Out->SetStringField(TEXT("dir"), Dir);
		Out->SetArrayField(TEXT("files"), Items);
		return bOk;
	});

	// ---------- 执行 Python 脚本 ----------
	B.AddOp(TEXT("python.run"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		FString File = Str(A, TEXT("file")).TrimStartAndEnd();
		if (File.IsEmpty())
		{
			Error = TEXT("要给 file（.py 脚本的路径，相对路径按项目目录算）");
			return false;
		}
		File = FPaths::ConvertRelativePathToFull(FPaths::IsRelative(File) ? FPaths::Combine(FPaths::ProjectDir(), File) : File);
		// 命令行里路径用正斜杠：反斜杠加引号会被当成转义
		FPaths::NormalizeFilename(File);
		int32 Quote = INDEX_NONE;
		if (!File.EndsWith(TEXT(".py")) || File.FindChar(TEXT('"'), Quote))
		{
			Error = FString::Printf(TEXT("file 要是 .py 脚本的路径：%s"), *File);
			return false;
		}
		if (!IFileManager::Get().FileExists(*File))
		{
			Error = FString::Printf(TEXT("脚本文件不存在：%s"), *File);
			return false;
		}
		UClass* Library = UELinkSafety::PythonLibrary();
		if (!Library || !Library->FindFunctionByName(FName(TEXT("ExecutePythonCommand"))))
		{
			Error = TEXT("项目没有启用 Python Editor Script Plugin：在编辑器的「编辑 → 插件」里打开，重启编辑器后再试");
			return false;
		}
		if (!RequireNoActiveTx(Error))
		{
			return false;
		}
		// 新一点的引擎可以推迟、关掉 Python 的初始化（后台编辑器里默认可能就没起），旧引擎没有这两个函数、加载插件时就初始化好了
		if (!UELinkSafety::CallPython(Library, TEXT("IsPythonInitialized"), nullptr, true))
		{
			UELinkSafety::CallPython(Library, TEXT("ForceEnablePythonAtRuntime"), nullptr, false);
			if (!UELinkSafety::CallPython(Library, TEXT("IsPythonInitialized"), nullptr, true))
			{
				Error = TEXT("引擎的 Python 没有初始化：看一下 UE 输出日志里 LogPython 的报错");
				return false;
			}
		}

		RememberOthersDirty();
		const TSet<UPackage*> Before = DirtyNow();
		// 脚本执行中可能触发垃圾回收，之后按名字比；OursBefore 是已经脏着、但里面没有用户手动改的
		TSet<FString> NamesBefore;
		TSet<FString> OursBefore;
		for (const UPackage* Pkg : Before)
		{
			NamesBefore.Add(Pkg->GetName());
			if (!OthersEdited(Pkg->GetName()))
			{
				OursBefore.Add(Pkg->GetName());
			}
		}
		// 执行前就脏的包前后比不出来：脚本里每一步事务结束时，引擎对改到的对象各报一次，据此知道动了哪些包
		TSet<FString> Touched;
		const FDelegateHandle Watch = FCoreUObjectDelegates::OnObjectTransacted.AddLambda([&Touched](UObject* Obj, const FTransactionObjectEvent& Event)
		{
			if (Obj && Event.GetEventType() == ETransactionObjectEventType::Finalized)
			{
				Touched.Add(Obj->GetOutermost()->GetName());
			}
		});
		const uint64 LogBefore = FAgentPanelLog::Get().LastSeq();
		bool bRan = false;
		{
			// 脚本里弹对话框没人点，编辑器会一直卡着：让引擎的对话框走默认答案
			TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			TArray<TSharedPtr<FJsonValue>> Args;
			Args.Add(JStr(FString::Printf(TEXT("\"%s\""), *File)));
			bRan = UELinkSafety::CallPython(Library, TEXT("ExecutePythonCommand"), MakeShared<FJsonValueArray>(Args), false);
		}
		FCoreUObjectDelegates::OnObjectTransacted.Remove(Watch);

		// 输出：执行期间的日志（print 进 LogPython），太多时留最后的（报错在末尾）
		TArray<FAgentPanelLog::FEntry> Entries;
		int64 Dropped = 0;
		FAgentPanelLog::Get().EntriesSince(LogBefore, 400, Entries, Dropped);
		TArray<TSharedPtr<FJsonValue>> Lines;
		if (Dropped > 0)
		{
			Lines.Add(JStr(FString::Printf(TEXT("（前面还有 %lld 行没列）"), Dropped)));
		}
		for (const FAgentPanelLog::FEntry& E : Entries)
		{
			Lines.Add(JStr(FString::Printf(TEXT("%s: %s"), *E.Category.ToString(), *E.Text)));
		}
		Out->SetArrayField(TEXT("output"), Lines);
		if (!bRan)
		{
			// 脚本报了错：前面几句可能已经改了东西，所以照常回 dirtied，让客户端能撤
			Out->SetBoolField(TEXT("failed"), true);
		}

		TrackNewDirty(Before, Out);
		TArray<TSharedPtr<FJsonValue>> Dirtied;
		const TArray<TSharedPtr<FJsonValue>>* NewDirty = nullptr;
		if (Out->TryGetArrayField(TEXT("dirtied"), NewDirty) && NewDirty)
		{
			Dirtied = *NewDirty;
		}
		for (const TSharedPtr<FJsonValue>& V : Dirtied)
		{
			FString Name;
			if (V.IsValid() && V->TryGetString(Name))
			{
				UELinkSafety::ClaimEdits(Name);
			}
		}
		for (const FString& Name : Touched)
		{
			const UPackage* Pkg = NamesBefore.Contains(Name) ? FindPackage(nullptr, *Name) : nullptr;
			if (!Pkg || !Pkg->IsDirty())
			{
				continue;
			}
			if (OursBefore.Contains(Name))
			{
				UELinkSafety::ClaimEdits(Name);
			}
			DirtyPackages().Add(Name);
			Dirtied.Add(JStr(Name));
		}
		Out->SetArrayField(TEXT("dirtied"), Dirtied);
		return true;
	});
}
