// asset.dirty / asset.save / asset.revert（2.29.0 重写）。要点：
// - 逐个包记成功失败：以前一个失败整批就只回一句错，已经存好的面板也不知道，P4 里漏加新文件。
// - 存盘走编辑器「保存」同一条路（UEditorLoadingAndSavingUtils::SavePackages）：关卡有保存前后的处理，
//   以前裸调 UPackage::SavePackage 存关卡会跳过它们；世界分区里删掉的 Actor 要删文件，裸存时文件还在，重开地图 Actor 又回来了。
// - 放弃改动时脏标记和记录留到确认重新加载成功才清：以前先清再重载，失败时改动还在内存里却不再算没保存。
#include "UELinkAssetSave.h"
#include "AgentPanelEditorShared.h"
#include "UELinkAssetPaths.h"
#include "UELinkCompat.h"
#include "UELinkWrite.h"

#include "CoreGlobals.h"
#include "Editor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "ObjectTools.h"
#include "PackageTools.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectHash.h"
#include "UObject/WeakObjectPtr.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

namespace UELinkAssetSave
{
	/** 现在有哪些没保存的（包名，排好序） */
	TArray<FString> UnsavedNames()
	{
		TArray<FString> Out;
		for (UPackage* Pkg : DirtyNow())
		{
			if (Pkg)
			{
				Out.Add(Pkg->GetName());
			}
		}
		Out.Sort();
		return Out;
	}

	FString UnsavedText()
	{
		const TArray<FString> Names = UnsavedNames();
		return Names.Num() ? TEXT("现在没保存的有：") + UELinkAssetPaths::NameList(Names, 20) : FString(TEXT("现在没有没保存的资源"));
	}

	/** packages 参数：包名、对象路径都认。没给时 bGiven 为 false；给了就必须是非空数组（空数组以前被当成「一个都不动」却回成功） */
	bool ReadPackages(const TSharedPtr<FJsonObject>& A, bool& bGiven, TArray<FString>& Out, FString& Error)
	{
		bGiven = A.IsValid() && A->HasField(TEXT("packages"));
		if (!bGiven)
		{
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		if (!A->TryGetArrayField(TEXT("packages"), Arr) || !Arr || Arr->Num() == 0)
		{
			Error = TEXT("packages 是空的，什么都没做：写明是哪几个包（[\"/Game/目录/名字\"]）。") + UnsavedText();
			return false;
		}
		for (int32 i = 0; i < Arr->Num(); ++i)
		{
			const TSharedPtr<FJsonValue>& V = (*Arr)[i];
			FString Text;
			if (V.IsValid())
			{
				V->TryGetString(Text);
			}
			const FString Name = UELinkAssetPaths::PackageNameOf(Text);
			// 写坏的名字拿去找包会让引擎直接崩
			if (!UELinkAssetPaths::CanLookUp(Name))
			{
				Error = FString::Printf(TEXT("packages 第 %d 项不是包名：%s。要写成 /Game/目录/名字"), i + 1, *Text.Left(200));
				return false;
			}
			Out.AddUnique(Name);
		}
		return true;
	}

	// ---------- 列出没保存的 ----------

	TSharedPtr<FJsonObject> DirtyItem(UPackage* Pkg, bool bByPanel, bool bNewLevel)
	{
		const FString Name = Pkg->GetName();
		TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		const FString File = bNewLevel ? FString() : UELinkAssetPaths::FileOf(Name);
		const bool bOnDisk = !File.IsEmpty() && IFileManager::Get().FileExists(*File);
		O->SetStringField(TEXT("package"), Name);
		O->SetStringField(TEXT("file"), File);
		O->SetBoolField(TEXT("readOnly"), bOnDisk && IFileManager::Get().IsReadOnly(*File));
		// 还没存过盘的新资源：P4 项目保存后要 p4 add
		O->SetBoolField(TEXT("isNew"), !bOnDisk);
		O->SetBoolField(TEXT("byPanel"), bByPanel);
		O->SetBoolField(TEXT("othersEdited"), OthersEdited(Name));
		if (const UObject* Asset = UELinkAssetPaths::MainAssetOf(Pkg))
		{
			O->SetStringField(TEXT("class"), Asset->GetClass()->GetName());
		}
		if (bNewLevel)
		{
			O->SetBoolField(TEXT("unsavedNew"), true);
		}
		return O;
	}

	bool ListDirty(const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		TSet<FString> ByPanel;
		for (const FString& Name : DirtyPackages().Array())
		{
			const UPackage* Pkg = FindPackage(nullptr, *Name);
			if (Pkg && Pkg->IsDirty())
			{
				ByPanel.Add(Name);
			}
			else
			{
				// 用户在编辑器里自己存过，或者包已经不在了：记录跟着清掉，不然「别人改过」一直挂着
				ForgetEdits(Name);
			}
		}
		const bool bAll = Bool(A, TEXT("all"), false);
		TSet<FString> Wanted = ByPanel;
		if (bAll)
		{
			Wanted.Append(UnsavedNames());
		}
		TArray<FString> Names = Wanted.Array();
		Names.Sort();
		TArray<TSharedPtr<FJsonValue>> Items;
		for (const FString& Name : Names)
		{
			// 没存过盘的新关卡只在 all 时列，下面单独加：它没有文件，不能和别的一起签出、保存
			if (Name.StartsWith(TEXT("/Temp/")))
			{
				continue;
			}
			if (UPackage* Pkg = FindPackage(nullptr, *Name))
			{
				Items.Add(JObj(DirtyItem(Pkg, ByPanel.Contains(Name), false)));
			}
		}
		if (bAll)
		{
			for (UPackage* Pkg : UnsavedNewLevels())
			{
				if (Pkg)
				{
					Items.Add(JObj(DirtyItem(Pkg, ByPanel.Contains(Pkg->GetName()), true)));
				}
			}
		}
		Out->SetArrayField(TEXT("items"), Items);
		return true;
	}

	// ---------- 存盘 ----------

	/** 一次保存的结果：成功、删掉文件、失败各一份 */
	struct FSaveReport
	{
		TArray<TSharedPtr<FJsonValue>> Files;
		TArray<TSharedPtr<FJsonValue>> Packages;
		TArray<TSharedPtr<FJsonValue>> Removed;
		TArray<TSharedPtr<FJsonValue>> RemovedPackages;
		TArray<TSharedPtr<FJsonValue>> Failed;
		TArray<FString> FailText;

		void Fail(const FString& Package, const FString& File, const FString& Why)
		{
			TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetStringField(TEXT("package"), Package);
			O->SetStringField(TEXT("file"), File);
			O->SetStringField(TEXT("error"), Why);
			Failed.Add(JObj(O));
			FailText.Add(Package + TEXT("（") + Why + TEXT("）"));
		}
	};

	/** 动手存之前就知道存不了的；File 写磁盘文件 */
	bool CanSave(const FString& Name, const UPackage* Pkg, FString& File, FString& Why)
	{
		if (IsEnginePackage(Name))
		{
			Why = TEXT("引擎自带内容，存了会影响本机所有项目：先用 ue_asset action=duplicate 复制到 /Game 再改");
			return false;
		}
		if (Name.StartsWith(TEXT("/Temp/")))
		{
			Why = TEXT("从没存过盘的新关卡：先在编辑器里「另存为」到 /Game 下");
			return false;
		}
		if (!Pkg)
		{
			Why = TEXT("没加载进编辑器，没有要保存的改动（或者包名写错了）");
			return false;
		}
		File = UELinkAssetPaths::FileOf(Name);
		if (File.IsEmpty() || Pkg->HasAnyPackageFlags(PKG_CompiledIn | PKG_PlayInEditor))
		{
			Why = TEXT("不是磁盘上的资源，存不了");
			return false;
		}
		if (IFileManager::Get().IsReadOnly(*File))
		{
			// 面板保存前会先 p4 edit；还是只读说明没签出成功，不去改文件属性
			Why = TEXT("文件只读，没签出");
			return false;
		}
		return true;
	}

	bool SaveOne(UPackage* Pkg, const FString& File, FString& Why)
	{
		const TWeakObjectPtr<UPackage> Weak(Pkg);
		const FDateTime Before = IFileManager::Get().GetTimeStamp(*File);
		// 引擎说成功、或者脏标记清掉了，再看文件是不是真的动过：只信返回值的话，被引擎悄悄跳过的也会报成存好了
		const auto Written = [&Weak, &File, &Before](bool bSaidOk) -> bool
		{
			const bool bTouched = IFileManager::Get().GetTimeStamp(*File) != Before;
			const bool bClean = Weak.IsValid() && !Weak->IsDirty();
			return IFileManager::Get().FileExists(*File) && ((bSaidOk && (bTouched || bClean)) || (bTouched && bClean));
		};
		UELinkAssetPaths::FEngineErrors Tap;
		const bool bMap = UWorld::FindWorldInPackage(Pkg) != nullptr;
		TArray<UPackage*> One;
		One.Add(Pkg);
		if (Written(UEditorLoadingAndSavingUtils::SavePackages(One, false)))
		{
			return true;
		}
		// 编辑器自己连着源码管理、又认为没签出时会不肯存，而面板已经用自己的方式签出了（文件可写）：普通资源退回直接写文件。
		// 关卡不退：直接写会跳过关卡保存前后的处理；单个 Actor 的包也不退：它的存法和普通资源不一样，写错了 Actor 就没了
		if (!bMap && Weak.IsValid() && !UELinkAssetPaths::IsExternalPackage(Weak->GetName()))
		{
			FSavePackageArgs Args;
			Args.TopLevelFlags = RF_Public | RF_Standalone;
			Args.Error = &Tap;
			if (Written(UPackage::SavePackage(Weak.Get(), nullptr, *File, Args)))
			{
				return true;
			}
		}
		Why = TEXT("引擎没有存成：") + Tap.Text(TEXT("没说原因，在 UE 输出日志里搜 LogSavePackage、LogFileHelpers"));
		return false;
	}

	/** 世界分区里删掉（或挪走）的 Actor 留下的空包：保存就是删掉它的文件。都是脏的空包（Save 里查过），不会误删只是没加载的 Actor */
	void RemoveEmptyExternals(const TArray<FString>& Names, FSaveReport& R)
	{
		TArray<UPackage*> Pkgs;
		TMap<FString, FString> Files;
		for (const FString& Name : Names)
		{
			UPackage* Pkg = FindPackage(nullptr, *Name);
			const FString File = UELinkAssetPaths::FileOf(Name);
			if (IFileManager::Get().FileExists(*File))
			{
				Files.Add(Name, File);
				if (Pkg)
				{
					Pkgs.Add(Pkg);
				}
				continue;
			}
			// 放进来又删掉、从没存过盘：磁盘上没有要删的
			if (Pkg)
			{
				Pkg->SetDirtyFlag(false);
			}
			ForgetEdits(Name);
			R.RemovedPackages.Add(JStr(Name));
		}
		if (Files.Num() == 0)
		{
			return;
		}
		UELinkAssetPaths::FEngineErrors Tap;
		if (Pkgs.Num())
		{
			// 和编辑器「全部保存」同一条路：引擎看见空的 Actor 包会删掉它的文件，并通知世界分区这个 Actor 没了
			UEditorLoadingAndSavingUtils::SavePackages(Pkgs, false);
		}
		for (const TPair<FString, FString>& Pair : Files)
		{
			UPackage* Left = FindPackage(nullptr, *Pair.Key);
			if (IFileManager::Get().FileExists(*Pair.Value))
			{
				// 引擎没删（编辑器自己连着源码管理、认为没签出时会这样）：文件前面查过可写，直接删。先放掉引擎占着的文件句柄
				if (Left)
				{
					ResetLoaders(Left);
				}
				IFileManager::Get().Delete(*Pair.Value, false, false, true);
			}
			const bool bLeft = IFileManager::Get().FileExists(*Pair.Value);
			if (Left)
			{
				Left->SetDirtyFlag(bLeft);
			}
			if (bLeft)
			{
				R.Fail(Pair.Key, Pair.Value, TEXT("Actor 已经从关卡里删掉，但它的文件没删成，重开地图它会回来：") + Tap.Text(TEXT("看 UE 输出日志")));
				continue;
			}
			ForgetEdits(Pair.Key);
			R.Removed.Add(JStr(Pair.Value));
			R.RemovedPackages.Add(JStr(Pair.Key));
		}
	}

	/** 存了关卡，但它的 Actor 各自成文件、还有没存的：不提的话 Agent 以为整张图都存好了 */
	FString ExternalLeftNote(const TArray<FString>& Maps)
	{
		const TArray<FString> Unsaved = UnsavedNames();
		TArray<FString> Notes;
		for (const FString& Map : Maps)
		{
			const TArray<FString> Roots = UELinkAssetPaths::ExternalRoots(Map);
			int32 Count = 0;
			for (const FString& Name : Unsaved)
			{
				Count += Roots.ContainsByPredicate([&Name](const FString& Root) { return Name.StartsWith(Root); }) ? 1 : 0;
			}
			if (Count)
			{
				Notes.Add(FString::Printf(TEXT("%s 的 Actor 各自存成文件，还有 %d 个没存：用 asset.dirty all=true 看是哪几个包，一起存"), *Map, Count));
			}
		}
		return FString::Join(Notes, TEXT("；"));
	}

	bool Save(const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		bool bGiven = false;
		TArray<FString> Names;
		if (!ReadPackages(A, bGiven, Names, Error))
		{
			return false;
		}
		FString Note;
		if (!bGiven)
		{
			for (const FString& Name : DirtyPackages().Array())
			{
				const UPackage* Pkg = FindPackage(nullptr, *Name);
				if (Pkg && Pkg->IsDirty())
				{
					Names.Add(Name);
				}
				else
				{
					ForgetEdits(Name);
				}
			}
			if (Names.Num() == 0)
			{
				Note = TEXT("没有面板改过、还没保存的资源，什么都没存。") + UnsavedText();
			}
		}

		FSaveReport R;
		TArray<FString> Empties;
		TArray<FString> Maps;
		{
			// 保存中的对话框（签出、覆盖、保存失败）没人点，编辑器就一直卡着：让引擎按默认选项走，失败写进结果
			TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			for (const FString& Name : Names)
			{
				UPackage* Pkg = FindPackage(nullptr, *Name);
				FString File;
				FString Why;
				if (!CanSave(Name, Pkg, File, Why))
				{
					R.Fail(Name, File, Why);
					continue;
				}
				if (UPackage::IsEmptyPackage(Pkg))
				{
					if (UELinkAssetPaths::IsExternalPackage(Name) && Pkg->IsDirty())
					{
						Empties.Add(Name);
					}
					else if (UELinkAssetPaths::IsExternalPackage(Name))
					{
						// 没改过却是空的：Actor 只是被世界分区卸载了，文件还要，不能当成「删掉了」
						R.Fail(Name, File, TEXT("里面的 Actor 没加载，也没有没保存的改动，不用存"));
					}
					else
					{
						R.Fail(Name, File, TEXT("包里已经没有资源了（改名或删除留下的空包），没有可存的"));
					}
					continue;
				}
				const bool bMap = UWorld::FindWorldInPackage(Pkg) != nullptr;
				if (!SaveOne(Pkg, File, Why))
				{
					R.Fail(Name, File, Why);
					continue;
				}
				ForgetEdits(Name);
				R.Files.Add(JStr(File));
				R.Packages.Add(JStr(Name));
				if (bMap)
				{
					Maps.Add(Name);
				}
			}
			if (Empties.Num())
			{
				RemoveEmptyExternals(Empties, R);
			}
		}
		Out->SetArrayField(TEXT("saved"), R.Files);
		Out->SetArrayField(TEXT("savedPackages"), R.Packages);
		Out->SetArrayField(TEXT("failed"), R.Failed);
		Out->SetArrayField(TEXT("removed"), R.Removed);
		if (R.RemovedPackages.Num())
		{
			Out->SetArrayField(TEXT("removedPackages"), R.RemovedPackages);
		}
		if (Maps.Num())
		{
			Note = ExternalLeftNote(Maps);
		}
		if (!Note.IsEmpty())
		{
			Out->SetStringField(TEXT("note"), Note);
		}
		if (R.Failed.Num())
		{
			Error = FString::Printf(TEXT("有 %d 个没保存成功：%s"), R.Failed.Num(), *UELinkAssetPaths::NameList(R.FailText));
			if (R.Files.Num() || R.Removed.Num())
			{
				Error += FString::Printf(TEXT("。其余 %d 个已经写盘"), R.Files.Num() + R.Removed.Num());
			}
			return false;
		}
		return true;
	}

	// ---------- 放弃改动 ----------

	/** 要从磁盘重新加载的一个包：Old 用弱指针，重载后旧包可能已经回收，新包还可能正好分到同一个地址 */
	struct FReloadItem
	{
		FString Name;
		TWeakObjectPtr<UPackage> Old;
		bool bWasDirty = false;
	};

	/** 能不能重新加载；不能时写原因 */
	bool CanReload(const FString& Name, UPackage* Pkg, const TArray<FString>& Names, FString& Why)
	{
		if (UELinkAssetPaths::IsExternalPackage(Name))
		{
			Why = TEXT("世界分区里的单个 Actor 不能单独重新加载：要丢掉就重新打开这张图（ue_editor action=open_map reload=true unsaved=discard），图里别的没保存的改动会一起丢");
			return false;
		}
		const UWorld* World = UWorld::FindWorldInPackage(Pkg);
		if (!World)
		{
			return true;
		}
		if (World->PersistentLevel && World->PersistentLevel->IsUsingExternalActors())
		{
			Why = TEXT("这张图的 Actor 各自存成文件，只重新加载关卡包会对不上：用 ue_editor action=open_map reload=true unsaved=discard 整张重开");
			return false;
		}
		// 重新加载主关卡会把整个世界拆掉重开，子关卡里没保存的跟着没了
		TArray<FString> Lost;
		for (const ULevel* Level : World->GetLevels())
		{
			const UPackage* LevelPkg = Level ? Level->GetPackage() : nullptr;
			if (LevelPkg && LevelPkg != Pkg && LevelPkg->IsDirty() && !Names.Contains(LevelPkg->GetName()))
			{
				Lost.Add(LevelPkg->GetName());
			}
		}
		if (Lost.Num())
		{
			Why = TEXT("重新加载会把子关卡没保存的改动一起丢掉：") + UELinkAssetPaths::NameList(Lost) + TEXT("。先保存它们，或者也写进 packages");
			return false;
		}
		return true;
	}

	/** 从没存过盘的新资源：磁盘上没有可重新加载的，直接删掉内存里的 */
	bool DropNew(const FString& Name, UPackage* Pkg, FString& Why)
	{
		if (UWorld::FindWorldInPackage(Pkg))
		{
			Why = TEXT("是没存过盘的新关卡，不能这样丢：打开别的地图时选不保存，或在内容浏览器里删掉");
			return false;
		}
		TArray<UObject*> Objs;
		GetObjectsWithOuter(Pkg, Objs, UELINK_OUTER_NESTED(false));
		Objs.RemoveAll([](const UObject* O) { return !O || !O->IsAsset(); });
		UELinkAssetPaths::FEngineErrors Tap;
		if (Objs.Num())
		{
			// 强删：引用它的（同一批里刚建的别的资源、打开的编辑器）会断开；连带改脏的包在结果的 dirtied 里
			ObjectTools::ForceDeleteObjects(Objs, false);
		}
		UPackage* Now = FindPackage(nullptr, *Name);
		if (Now && !UPackage::IsEmptyPackage(Now))
		{
			Why = TEXT("引擎没有删掉这个新资源：") + Tap.Text(TEXT("可能正被别的东西用着，看 UE 输出日志"));
			return false;
		}
		if (Now)
		{
			Now->SetDirtyFlag(false);
		}
		return true;
	}

	bool Revert(const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		if (!RequireNoPIE(TEXT("放弃改动"), Error) || !RequireNoActiveTx(Error))
		{
			return false;
		}
		bool bGiven = false;
		TArray<FString> Names;
		if (!ReadPackages(A, bGiven, Names, Error))
		{
			return false;
		}
		if (!bGiven)
		{
			Error = TEXT("要写明放弃哪几个包（packages），放弃了撤不回来。") + UnsavedText();
			return false;
		}
		if (!Bool(A, TEXT("force"), false))
		{
			TArray<FString> Others;
			TArray<TSharedPtr<FJsonValue>> OtherList;
			for (const FString& Name : Names)
			{
				const UPackage* Pkg = FindPackage(nullptr, *Name);
				if (Pkg && Pkg->IsDirty() && OthersEdited(Name))
				{
					Others.Add(Name);
					OtherList.Add(JStr(Name));
				}
			}
			if (Others.Num())
			{
				Out->SetArrayField(TEXT("othersEdited"), OtherList);
				Error = FString::Printf(TEXT("没有放弃：%s 里有不是面板改的、还没保存的修改（多半是用户在编辑器里手动做的），放弃会一起丢掉、撤不回来。先问用户；用户确认不要了再带 force=true"), *UELinkAssetPaths::NameList(Others));
				return false;
			}
		}

		TArray<TSharedPtr<FJsonValue>> Reverted;
		TArray<TSharedPtr<FJsonValue>> Removed;
		TArray<TSharedPtr<FJsonValue>> Failed;
		TArray<FString> FailText;
		const auto Fail = [&Failed, &FailText](const FString& Package, const FString& Why)
		{
			TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetStringField(TEXT("package"), Package);
			O->SetStringField(TEXT("error"), Why);
			Failed.Add(JObj(O));
			FailText.Add(Package + TEXT("（") + Why + TEXT("）"));
		};

		RememberOthersDirty();
		const TSet<UPackage*> Before = DirtyNow();
		TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
		TArray<FReloadItem> Reloads;
		TArray<FString> Drops;
		for (const FString& Name : Names)
		{
			UPackage* Pkg = FindPackage(nullptr, *Name);
			const FString File = UELinkAssetPaths::FileOf(Name);
			const bool bOnDisk = !File.IsEmpty() && IFileManager::Get().FileExists(*File);
			if (!Pkg)
			{
				if (bOnDisk)
				{
					// 没加载：内存里没有改动，已经就是磁盘上的样子
					ForgetEdits(Name);
					Reverted.Add(JStr(Name));
				}
				else
				{
					Fail(Name, TEXT("没有这个包，看看是不是写错了"));
				}
				continue;
			}
			if (Name.StartsWith(TEXT("/Temp/")))
			{
				Fail(Name, TEXT("是没存过盘的新关卡：打开别的地图时用 unsaved=discard 丢掉"));
				continue;
			}
			if (Pkg->HasAnyPackageFlags(PKG_CompiledIn | PKG_PlayInEditor))
			{
				Fail(Name, TEXT("不是磁盘上的资源"));
				continue;
			}
			FString Why;
			if (!CanReload(Name, Pkg, Names, Why))
			{
				Fail(Name, Why);
				continue;
			}
			if (!bOnDisk)
			{
				Drops.Add(Name);
				continue;
			}
			FReloadItem Item;
			Item.Name = Name;
			Item.Old = Pkg;
			Item.bWasDirty = Pkg->IsDirty();
			Reloads.Add(Item);
		}

		// 先重新加载、再丢新资源：被重载的可能正引用着新资源，反过来做会先把它们改脏
		if (Reloads.Num())
		{
			TArray<UPackage*> Pkgs;
			for (const FReloadItem& Item : Reloads)
			{
				// 引擎重载主关卡时看见脏标记会先问要不要保存；没重载成的下面标回来，记录也一直留着
				if (UPackage* Pkg = Item.Old.Get())
				{
					Pkg->SetDirtyFlag(false);
					Pkgs.Add(Pkg);
				}
			}
			FText ErrorText;
			const bool bAny = UPackageTools::ReloadPackages(Pkgs, ErrorText, EReloadPackagesInteractionMode::AssumePositive);
			for (const FReloadItem& Item : Reloads)
			{
				UPackage* Now = FindPackage(nullptr, *Item.Name);
				// 重载成功时同名的是一个新包；只要了一个时也认引擎的返回值
				if (Now && (Now != Item.Old.Get() || (bAny && Reloads.Num() == 1)))
				{
					// 加载时引擎顺手升级旧数据会标脏，这时内存里没有用户的改动
					Now->SetDirtyFlag(false);
					ForgetEdits(Item.Name);
					Reverted.Add(JStr(Item.Name));
					continue;
				}
				if (Now && Item.bWasDirty)
				{
					Now->SetDirtyFlag(true);
				}
				Fail(Item.Name, ErrorText.IsEmpty() ? FString(TEXT("引擎没有重新加载成功，改动还在内存里")) : TEXT("改动还在内存里：") + ErrorText.ToString().Left(300));
			}
		}
		for (const FString& Name : Drops)
		{
			// 前面的重载、删除可能触发回收，按名字重新找
			UPackage* Pkg = FindPackage(nullptr, *Name);
			FString Why;
			if (Pkg && !DropNew(Name, Pkg, Why))
			{
				Fail(Name, Why);
				continue;
			}
			ForgetEdits(Name);
			Removed.Add(JStr(Name));
		}
		TrackNewDirty(Before, Out);
		Out->SetArrayField(TEXT("reverted"), Reverted);
		Out->SetArrayField(TEXT("removed"), Removed);
		Out->SetArrayField(TEXT("failed"), Failed);
		if (Failed.Num())
		{
			Error = FString::Printf(TEXT("有 %d 个没放弃成，改动还在：%s"), Failed.Num(), *UELinkAssetPaths::NameList(FailText));
			return false;
		}
		return true;
	}

	void RegisterOps()
	{
		FAgentPanelBridge& B = FAgentPanelBridge::Get();
		B.AddOp(TEXT("asset.dirty"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error) { return ListDirty(A, Out, Error); });
		B.AddOp(TEXT("asset.save"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error) { return Save(A, Out, Error); });
		B.AddOp(TEXT("asset.revert"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error) { return Revert(A, Out, Error); });
	}
}
