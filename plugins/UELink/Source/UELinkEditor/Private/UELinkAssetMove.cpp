// asset.rename / asset.delete / asset.undo。
// 改名和别的写操作不一样：引擎会当场把新文件、所有引用方写盘，再删掉旧文件，不进撤销栈。所以动手前把会出问题的都查出来
// （只读的、引用方里用户没保存的、本来就编不过的），真做时有一条不满足就不做；做完按文件时间列出实际写了哪些，面板据此放进 P4。
// 删除也撤不回，先查只读：引擎删只读文件会弹框问，没人点编辑器就卡住。
#include "UELinkAssetMove.h"
#include "AgentPanelEditorShared.h"
#include "UELinkAssetPaths.h"
#include "UELinkCompat.h"
#include "UELinkWrite.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Engine/Blueprint.h"
#include "Engine/DataTable.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "HAL/FileManager.h"
#include "IAssetTools.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/TransactionObjectEvent.h"
#include "Modules/ModuleManager.h"
#include "ObjectTools.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/WeakObjectPtr.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

namespace UELinkAssetMove
{
	TArray<TSharedPtr<FJsonValue>> StrList(const TArray<FString>& List)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		for (const FString& S : List)
		{
			Out.Add(JStr(S));
		}
		return Out;
	}

	/** 蓝图资源，或者它生成的类（路径写了 _C）对应的蓝图；都不是返回空 */
	UBlueprint* BlueprintOf(UObject* Asset)
	{
		if (UBlueprint* BP = Cast<UBlueprint>(Asset))
		{
			return BP;
		}
		const UClass* Class = Cast<UClass>(Asset);
		return Class ? UBlueprint::GetBlueprintFromClass(Class) : nullptr;
	}

	/** 路径指的资源本身：给了 _C（生成的类）时换回蓝图；给的是资源里面的对象时拒绝，引擎的改名删除只认资源 */
	UObject* AssetOf(const FString& Path, FString& Error)
	{
		UObject* Obj = LoadAsset(Path, Error);
		if (!Obj)
		{
			return nullptr;
		}
		if (UBlueprint* BP = BlueprintOf(Obj))
		{
			Obj = BP;
		}
		// 世界分区里的 Actor 也自称是资源，但它的外层是关卡：引擎的资源删除、改名不管这种
		if (!Obj->IsAsset() || !Cast<UPackage>(Obj->GetOuter()))
		{
			Error = FString::Printf(TEXT("%s 不是资源（是 %s），要写资源的路径：/Game/目录/名字。关卡里的 Actor 用 ue_editor action=destroy 删"), *Path, *Obj->GetClass()->GetName());
			return nullptr;
		}
		// 改过名的旧路径会经重定向器加载到新位置的资源：照做就动到别的资源上了
		const FString Real = Obj->GetOutermost()->GetName();
		const FString Asked = UELinkAssetPaths::PackageNameOf(Path);
		if (Asked.StartsWith(TEXT("/")) && !Real.Equals(Asked, ESearchCase::IgnoreCase))
		{
			Error = FString::Printf(TEXT("%s 是改名留下的重定向器，指向 %s，没有动：要动那个资源就写它的路径；要清掉重定向器，在面板 UE 页的资源里右键文件夹「修复重定向器」"), *Asked, *Real);
			return nullptr;
		}
		return Obj;
	}

	/** 资源自己的文件；Actor 各自存成文件的关卡，连那些文件一起算（改名、删除时引擎会一起动） */
	TArray<FString> OwnFiles(const FString& Package)
	{
		TArray<FString> Out;
		const FString File = UELinkAssetPaths::FileOf(Package);
		if (!File.IsEmpty() && IFileManager::Get().FileExists(*File))
		{
			Out.Add(File);
		}
		if (!File.EndsWith(FPackageName::GetMapPackageExtension()))
		{
			return Out;
		}
		for (const FString& Root : UELinkAssetPaths::ExternalRoots(Package))
		{
			FString Dir;
			if (!FPackageName::TryConvertLongPackageNameToFilename(Root, Dir))
			{
				continue;
			}
			TArray<FString> Found;
			IFileManager::Get().FindFilesRecursive(Found, *Dir, TEXT("*.uasset"), true, false);
			for (const FString& F : Found)
			{
				Out.Add(FPaths::ConvertRelativePathToFull(F));
			}
		}
		return Out;
	}

	void AddReadOnly(const TArray<FString>& Files, TArray<FString>& Out)
	{
		for (const FString& F : Files)
		{
			if (IFileManager::Get().IsReadOnly(*F))
			{
				Out.AddUnique(F);
			}
		}
	}

	/**
	 * 这个资源里有没有不是面板改的、还没保存的修改（关卡连它各自存成文件的 Actor 一起看）。
	 * 改名会当场把它们写盘，删除会把它们一起丢掉，两样都撤不回来，要让用户先知道
	 */
	bool HasOthersEdits(const FString& Package)
	{
		if (OthersEdited(Package))
		{
			return true;
		}
		if (!UELinkAssetPaths::FileOf(Package).EndsWith(FPackageName::GetMapPackageExtension()))
		{
			return false;
		}
		const TArray<FString> Roots = UELinkAssetPaths::ExternalRoots(Package);
		for (const UPackage* Pkg : DirtyNow())
		{
			const FString Name = Pkg ? Pkg->GetName() : FString();
			if (Roots.ContainsByPredicate([&Name](const FString& Root) { return Name.StartsWith(Root); }) && OthersEdited(Name))
			{
				return true;
			}
		}
		return false;
	}

	// ---------- 改名 ----------

	/** 改名前查出来的情况，演练和真做都回 */
	struct FRenameCheck
	{
		TArray<FString> ReadOnly;
		TArray<FString> RefFiles;
		TArray<FString> DirtyRefs;
		TArray<FString> BrokenRefs;
		/** 要改名的这个蓝图自己编译不过，而且改了没保存：磁盘上还是好的，改名会把坏的写进去 */
		bool bBrokenSelf = false;
		/** 要改名的资源里有用户没保存的修改：不挡，面板真做前会问用户 */
		bool bOthersEdited = false;

		/** 要人处理了才能做的；只读的面板签出后就能做，不算 */
		bool Blocked() const { return DirtyRefs.Num() > 0 || BrokenRefs.Num() > 0 || bBrokenSelf; }
		bool Clean() const { return ReadOnly.Num() == 0 && !Blocked(); }

		void Write(TSharedPtr<FJsonObject>& Out) const
		{
			Out->SetArrayField(TEXT("readOnlyFiles"), StrList(ReadOnly));
			Out->SetArrayField(TEXT("referencerFiles"), StrList(RefFiles));
			Out->SetArrayField(TEXT("dirtyReferencers"), StrList(DirtyRefs));
			Out->SetArrayField(TEXT("brokenReferencers"), StrList(BrokenRefs));
			if (bBrokenSelf)
			{
				Out->SetBoolField(TEXT("brokenSelf"), true);
			}
			if (bOthersEdited)
			{
				Out->SetBoolField(TEXT("othersEdited"), true);
				Out->SetStringField(TEXT("note"), TEXT("这个资源里有不是面板改的、还没保存的修改（多半是用户在编辑器里手动做的）：改名会当场把它们一起写盘，先告诉用户"));
			}
		}

		FString Why() const
		{
			TArray<FString> Parts;
			if (ReadOnly.Num())
			{
				Parts.Add(FString::Printf(TEXT("有 %d 个文件只读，先签出：%s"), ReadOnly.Num(), *UELinkAssetPaths::NameList(ReadOnly)));
			}
			if (DirtyRefs.Num())
			{
				Parts.Add(FString::Printf(TEXT("引用它的 %s 有没保存的改动，改名会把这些改动一起写盘：先保存或放弃它们（不是你改的先问用户）"), *UELinkAssetPaths::NameList(DirtyRefs)));
			}
			if (BrokenRefs.Num())
			{
				Parts.Add(FString::Printf(TEXT("引用它的蓝图 %s 编译不过，改名会把编不过的状态写盘：先修好（ue_compile 看错误）"), *UELinkAssetPaths::NameList(BrokenRefs)));
			}
			if (bBrokenSelf)
			{
				Parts.Add(TEXT("它自己编译不过、改动还没保存，改名会把编不过的状态写盘：先修好（ue_compile 看错误）或者放弃它的改动"));
			}
			return FString::Join(Parts, TEXT("；"));
		}
	};

	/** 这个包是编不过的蓝图。编过且没改动的不重编，引用方多时省时间 */
	bool IsBrokenBlueprint(const FString& Package)
	{
		TArray<FAssetData> Assets;
		UELinkAssetPaths::AssetReg().GetAssetsByPackageName(FName(*Package), Assets);
		for (const FAssetData& Data : Assets)
		{
			// 有「生成的类」标签的才是蓝图，别的不用加载
			FString Generated;
			if (!Data.GetTagValue(FName(TEXT("GeneratedClass")), Generated))
			{
				continue;
			}
			FString Ignored;
			UBlueprint* BP = LoadBlueprint(Data.GetObjectPathString(), Ignored);
			if (!BP || BP->Status == BS_UpToDate || BP->Status == BS_UpToDateWithWarnings)
			{
				continue;
			}
			CompileQuiet(BP);
			if (BP->Status == BS_Error)
			{
				return true;
			}
		}
		return false;
	}

	FRenameCheck CheckRename(const FString& Package, const TArray<FName>& Refs)
	{
		FRenameCheck Check;
		AddReadOnly(OwnFiles(Package), Check.ReadOnly);
		const TSet<UPackage*> Before = DirtyNow();
		Check.bOthersEdited = HasOthersEdits(Package);
		const UPackage* Self = FindPackage(nullptr, *Package);
		Check.bBrokenSelf = Self && Self->IsDirty() && IsBrokenBlueprint(Package);
		for (const FName Ref : Refs)
		{
			const FString Name = Ref.ToString();
			if (Name.StartsWith(TEXT("/Script/")))
			{
				continue;
			}
			const FString File = UELinkAssetPaths::FileOf(Name);
			const bool bOnDisk = !File.IsEmpty() && IFileManager::Get().FileExists(*File);
			if (bOnDisk)
			{
				Check.RefFiles.Add(File);
			}
			// 从没存过盘的引用方也算：引擎改名时会把它一起存成文件
			const UPackage* Pkg = FindPackage(nullptr, *Name);
			if (Pkg && Pkg->IsDirty())
			{
				Check.DirtyRefs.Add(Name);
			}
			else if (bOnDisk && IsBrokenBlueprint(Name))
			{
				Check.BrokenRefs.Add(Name);
			}
		}
		AddReadOnly(Check.RefFiles, Check.ReadOnly);
		// 上面只是看编不编得过：加载和编译顺带标脏的还原掉，内容没有变，不然演练一次就多出一批「没保存」
		for (UPackage* Pkg : DirtyNow())
		{
			if (Pkg && !Before.Contains(Pkg))
			{
				Pkg->SetDirtyFlag(false);
			}
		}
		return Check;
	}

	bool Rename(const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		if (!RequireNoPIE(TEXT("改名 / 移动资源"), Error) || !RequireNoActiveTx(Error))
		{
			return false;
		}
		UObject* Obj = AssetOf(Str(A, TEXT("path")), Error);
		if (!Obj || RejectEngineContent(Obj, Error))
		{
			return false;
		}
		if (Obj->IsA<UObjectRedirector>())
		{
			Error = FString::Printf(TEXT("%s 是改名留下的重定向器，不能再改名：要清掉它，在面板 UE 页的资源里右键文件夹「修复重定向器」"), *Obj->GetPathName());
			return false;
		}
		FString Package;
		FString Name;
		if (!UELinkAssetPaths::SplitAssetPath(Str(A, TEXT("to")), Package, Name, Error) || UELinkAssetPaths::RejectEnginePath(Package, Error))
		{
			return false;
		}
		if (UELinkAssetPaths::PackageExists(Package))
		{
			Error = FString::Printf(TEXT("%s 已经存在"), *Package);
			return false;
		}
		const FString OldPackage = Obj->GetOutermost()->GetName();
		const FString OldName = Obj->GetName();
		const FString OldFile = UELinkAssetPaths::FileOf(OldPackage);
		TArray<FName> Refs;
		UELinkAssetPaths::Related(FName(*OldPackage), true, false, Refs);
		TArray<TSharedPtr<FJsonValue>> RefList;
		for (int32 i = 0; i < Refs.Num() && i < 100; ++i)
		{
			RefList.Add(JStr(Refs[i].ToString()));
		}
		Out->SetArrayField(TEXT("referencers"), RefList);
		Out->SetNumberField(TEXT("referencerTotal"), Refs.Num());
		Out->SetStringField(TEXT("path"), Package + TEXT(".") + Name);
		Out->SetStringField(TEXT("oldFile"), OldFile);
		RememberOthersDirty();
		const FRenameCheck Check = CheckRename(OldPackage, Refs);
		Check.Write(Out);
		if (Bool(A, TEXT("dryRun"), false))
		{
			Out->SetBoolField(TEXT("dryRun"), true);
			// 批量演练看见 blocked 就整批不做，免得改到一半停下（改名撤不回）
			if (Check.Blocked())
			{
				Out->SetBoolField(TEXT("blocked"), true);
			}
			return true;
		}
		if (!Check.Clean())
		{
			Error = FString::Printf(TEXT("没有改名：%s"), *Check.Why());
			return false;
		}

		// 改名前后比文件时间，列出引擎到底写了哪些
		TArray<FString> OldFiles = OwnFiles(OldPackage);
		const bool bOldOnDisk = OldFiles.Num() > 0;
		OldFiles.Append(Check.RefFiles);
		TMap<FString, FDateTime> Stamps;
		for (const FString& F : OldFiles)
		{
			Stamps.Add(F, IFileManager::Get().GetTimeStamp(*F));
		}
		const TSet<UPackage*> Before = DirtyNow();
		const TWeakObjectPtr<UObject> Weak(Obj);
		bool bOk = false;
		FString Reason;
		{
			TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			UELinkAssetPaths::FEngineErrors Tap;
			IAssetTools& Tools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
			TArray<FAssetRenameData> Renames;
			Renames.Emplace(Obj, FPackageName::GetLongPackagePath(Package), Name);
			bOk = Tools.RenameAssets(Renames);
			Reason = Tap.Text(TEXT("详细原因在 UE 的输出日志里，用 ue_log 看"));
		}
		TArray<FString> Written = OwnFiles(Package);
		for (const TPair<FString, FDateTime>& Pair : Stamps)
		{
			if (IFileManager::Get().FileExists(*Pair.Key) && IFileManager::Get().GetTimeStamp(*Pair.Key) != Pair.Value)
			{
				Written.AddUnique(Pair.Key);
			}
		}
		Out->SetArrayField(TEXT("written"), StrList(Written));
		TrackNewDirty(Before, Out);
		if (!bOk)
		{
			Error = TEXT("引擎没有改名成功：") + Reason + (Written.Num() ? TEXT("。已经写了盘的文件在 written 里") : TEXT(""));
			return false;
		}
		const bool bOldFileLeft = IFileManager::Get().FileExists(*OldFile);
		UPackage* OldPkg = FindPackage(nullptr, *OldPackage);
		const bool bRedirector = bOldFileLeft || (OldPkg && FindObject<UObjectRedirector>(OldPkg, *OldName) != nullptr);
		if (OldPkg && OldPkg->IsDirty() && bRedirector)
		{
			// 留下的重定向器还没写盘
			DirtyPackages().Add(OldPackage);
		}
		else
		{
			ForgetEdits(OldPackage);
		}
		const UPackage* NewPkg = Weak.IsValid() ? Weak->GetOutermost() : FindPackage(nullptr, *Package);
		if (NewPkg && NewPkg->IsDirty())
		{
			DirtyPackages().Add(Package);
		}
		else
		{
			ForgetEdits(Package);
		}
		Out->SetStringField(TEXT("path"), Weak.IsValid() ? Weak->GetPathName() : Package + TEXT(".") + Name);
		Out->SetStringField(TEXT("package"), Package);
		Out->SetStringField(TEXT("file"), UELinkAssetPaths::FileOf(Package));
		Out->SetBoolField(TEXT("oldRemoved"), bOldOnDisk && !bOldFileLeft);
		// 旧文件还在说明留了重定向器（被合集收着，或有引用方没改到）
		Out->SetBoolField(TEXT("redirector"), bRedirector);
		return true;
	}

	// ---------- 删除 ----------

	/** 一批里互相引用的资源会在第一个那里一起删掉，后面轮到它们时按这份记录回「已经删了」（包名 → 文件） */
	TMap<FString, FString>& BatchGone()
	{
		static TMap<FString, FString> Map;
		return Map;
	}

	/** 资源已经没了：文件不在，包里也没有资源（包本身可能还没回收） */
	bool IsGone(const FString& Package, const FString& File)
	{
		UPackage* Pkg = FindPackage(nullptr, *Package);
		return !IFileManager::Get().FileExists(*File) && (!Pkg || UPackage::IsEmptyPackage(Pkg));
	}

	/** 单个 Actor 自己的包归到它所在的关卡（在 Maps 里才归）：删关卡时引擎会连它们一起删，不能算成别人在用 */
	FString OwnerMapOf(const FString& Package, const TSet<FString>& Maps)
	{
		if (UELinkAssetPaths::IsExternalPackage(Package))
		{
			for (const FString& Map : Maps)
			{
				if (UELinkAssetPaths::ExternalRoots(Map).ContainsByPredicate([&Package](const FString& Root) { return Package.StartsWith(Root); }))
				{
					return Map;
				}
			}
		}
		return Package;
	}

	/** 引用 Package 的包，分成同一批也要删的和别的 */
	void SplitRefs(const FString& Package, const TSet<FString>& Batch, TArray<FString>& Inside, TArray<FString>& Outside)
	{
		TSet<FString> Deleting = Batch;
		Deleting.Add(Package);
		TArray<FName> Refs;
		UELinkAssetPaths::Related(FName(*Package), true, false, Refs);
		for (const FName Ref : Refs)
		{
			const FString Name = OwnerMapOf(Ref.ToString(), Deleting);
			if (Name == Package)
			{
				continue;
			}
			// 刚删掉的（同一批里排在前面的），资源注册表可能还没更新完
			if (IsGone(Name, UELinkAssetPaths::FileOf(Name)))
			{
				continue;
			}
			(Batch.Contains(Name) ? Inside : Outside).AddUnique(Name);
		}
	}

	bool Delete(const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		if (!RequireNoPIE(TEXT("删除资源"), Error) || !RequireNoActiveTx(Error))
		{
			return false;
		}
		const FString Path = Str(A, TEXT("path"));
		const bool bDryRun = Bool(A, TEXT("dryRun"), false);
		const bool bForce = Bool(A, TEXT("force"), false);
		// 批量把整批路径放在 batchPaths 里：同一批也要删的不算引用方，不然互相引用的一组永远删不掉
		TSet<FString> Batch;
		const TArray<TSharedPtr<FJsonValue>>* BatchArr = nullptr;
		if (A->TryGetArrayField(TEXT("batchPaths"), BatchArr) && BatchArr)
		{
			for (const TSharedPtr<FJsonValue>& V : *BatchArr)
			{
				FString One;
				if (V.IsValid() && V->TryGetString(One) && !One.IsEmpty())
				{
					Batch.Add(UELinkAssetPaths::PackageNameOf(One));
				}
			}
		}
		if (Batch.Num() && !bDryRun)
		{
			const FString Want = UELinkAssetPaths::PackageNameOf(Path);
			FString GoneFile;
			if (BatchGone().RemoveAndCopyValue(Want, GoneFile) && IsGone(Want, GoneFile))
			{
				Out->SetStringField(TEXT("package"), Want);
				Out->SetStringField(TEXT("file"), GoneFile);
				Out->SetArrayField(TEXT("referencers"), TArray<TSharedPtr<FJsonValue>>());
				Out->SetNumberField(TEXT("referencerTotal"), 0);
				Out->SetArrayField(TEXT("readOnlyFiles"), TArray<TSharedPtr<FJsonValue>>());
				Out->SetBoolField(TEXT("fileRemoved"), true);
				Out->SetStringField(TEXT("note"), TEXT("和同一批里互相引用的资源一起删掉了"));
				return true;
			}
		}

		UObject* Obj = AssetOf(Path, Error);
		if (!Obj || RejectEngineContent(Obj, Error))
		{
			return false;
		}
		const FString PackageName = Obj->GetOutermost()->GetName();
		const FString File = UELinkAssetPaths::FileOf(PackageName);
		TArray<FString> Inside;
		TArray<FString> Outside;
		SplitRefs(PackageName, Batch, Inside, Outside);
		TArray<FString> ReadOnly;
		AddReadOnly(OwnFiles(PackageName), ReadOnly);
		Out->SetStringField(TEXT("package"), PackageName);
		Out->SetStringField(TEXT("file"), File);
		Out->SetBoolField(TEXT("onDisk"), IFileManager::Get().FileExists(*File));
		TArray<TSharedPtr<FJsonValue>> RefList;
		for (int32 i = 0; i < Outside.Num() && i < 100; ++i)
		{
			RefList.Add(JStr(Outside[i]));
		}
		Out->SetArrayField(TEXT("referencers"), RefList);
		Out->SetNumberField(TEXT("referencerTotal"), Outside.Num());
		Out->SetArrayField(TEXT("readOnlyFiles"), StrList(ReadOnly));
		if (HasOthersEdits(PackageName))
		{
			Out->SetBoolField(TEXT("othersEdited"), true);
		}
		if (bDryRun)
		{
			Out->SetBoolField(TEXT("dryRun"), true);
			Out->SetBoolField(TEXT("blocked"), Outside.Num() > 0 && !bForce);
			return true;
		}
		if (Outside.Num() && !bForce)
		{
			Error = FString::Printf(TEXT("%s 还被 %d 个资源引用，没有删：%s。先改掉引用，或确认后用 force=true 强删"), *PackageName, Outside.Num(), *UELinkAssetPaths::NameList(Outside));
			return false;
		}

		// 和它互相牵着、又都在这一批里的，要一起交给引擎：一个个删时，后面那个还引用着前面这个，引擎不肯删
		TArray<FString> Group;
		Group.Add(PackageName);
		for (int32 i = 0; i < Group.Num(); ++i)
		{
			const FString Member = Group[i];
			TArray<FString> MemberInside;
			TArray<FString> MemberOutside;
			SplitRefs(Member, Batch, MemberInside, MemberOutside);
			if (MemberOutside.Num() && !bForce)
			{
				Error = FString::Printf(TEXT("没有删：和 %s 一起删的 %s 还被 %s 引用"), *PackageName, *Member, *UELinkAssetPaths::NameList(MemberOutside));
				return false;
			}
			for (const FString& Next : MemberInside)
			{
				Group.AddUnique(Next);
			}
		}
		TArray<UObject*> List;
		TMap<FString, FString> GroupFiles;
		for (const FString& Member : Group)
		{
			UObject* MemberObj = Member == PackageName ? Obj : AssetOf(Member, Error);
			if (!MemberObj || RejectEngineContent(MemberObj, Error))
			{
				return false;
			}
			List.Add(MemberObj);
			GroupFiles.Add(Member, UELinkAssetPaths::FileOf(Member));
			AddReadOnly(OwnFiles(Member), ReadOnly);
		}
		if (ReadOnly.Num())
		{
			Out->SetArrayField(TEXT("readOnlyFiles"), StrList(ReadOnly));
			Error = FString::Printf(TEXT("没有删：有 %d 个文件只读，先签出：%s"), ReadOnly.Num(), *UELinkAssetPaths::NameList(ReadOnly));
			return false;
		}

		RememberOthersDirty();
		const TSet<UPackage*> Before = DirtyNow();
		FString Reason;
		{
			// 引擎发现还有东西在用时会弹「删除资源」窗口，没人点就卡住：按取消走，下面看实际删没删掉
			TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			UELinkAssetPaths::FEngineErrors Tap;
			if (bForce)
			{
				ObjectTools::ForceDeleteObjects(List, false);
			}
			else
			{
				ObjectTools::DeleteObjects(List, false);
			}
			Reason = Tap.Text(TEXT("可能还有打开的编辑器、没保存的资源或撤销历史在用它，详细原因在 UE 的输出日志里"));
		}
		bool bSelfGone = false;
		TArray<FString> OthersGone;
		for (const TPair<FString, FString>& Pair : GroupFiles)
		{
			if (!IsGone(Pair.Key, Pair.Value))
			{
				continue;
			}
			ForgetEdits(Pair.Key);
			if (Pair.Key == PackageName)
			{
				bSelfGone = true;
			}
			else
			{
				BatchGone().Add(Pair.Key, Pair.Value);
				OthersGone.Add(Pair.Key);
			}
		}
		TrackNewDirty(Before, Out);
		Out->SetBoolField(TEXT("fileRemoved"), !IFileManager::Get().FileExists(*File));
		if (!bSelfGone)
		{
			// 一起交给引擎的那几个可能已经删掉了，删除撤不回，要说出来
			Error = TEXT("引擎没有删成功：") + Reason + (OthersGone.Num() ? TEXT("。同一批里已经删掉的：") + UELinkAssetPaths::NameList(OthersGone) : FString());
			return false;
		}
		return true;
	}

	// ---------- 撤回一步 ----------

	/** 撤回 TxId 会撤掉的全部事务：从栈顶往下连着的、标题里是这个 Id 的（分成几段记的 UndoTx 会一起撤，只看栈顶一段会漏） */
	TArray<const FTransaction*> StepsOf(const FString& TxId)
	{
		TArray<const FTransaction*> Out;
		const UTransactor* Trans = GEditor ? ToRawPtr(GEditor->Trans) : nullptr;
		if (!Trans || TxId.IsEmpty())
		{
			return Out;
		}
		const FString Head = FString::Printf(TEXT("AgentPanel %s:"), *TxId);
		for (int32 i = Trans->GetQueueLength() - Trans->GetUndoCount() - 1; i >= 0; --i)
		{
			const FTransaction* Step = Trans->GetTransaction(i);
			if (!Step || !Step->GetTitle().ToString().StartsWith(Head, ESearchCase::CaseSensitive))
			{
				break;
			}
			Out.Add(Step);
		}
		return Out;
	}

	/**
	 * PIE 里能不能撤这一步：动了蓝图结构（图、变量、组件树）的撤回后要重编，不能撤；只改默认值、组件属性的能撤。
	 * DataTable 不能撤：撤回时引擎把整张表的行内存清掉重建，运行中的代码手里的行指针就指向释放了的内存。
	 * 分不清时算不能。只用虚函数 ContainsObject 一个个问：直接取对象列表的 GetTransactionObjects 不知道引擎有没有导出给别的模块
	 */
	bool SafeDuringPie(UObject* Asset, const FString& TxId)
	{
		if (!Asset)
		{
			return false;
		}
		if (Asset->IsA<UDataTable>())
		{
			return false;
		}
		UBlueprint* BP = BlueprintOf(Asset);
		if (!BP)
		{
			return true;
		}
		const TArray<const FTransaction*> Steps = StepsOf(TxId);
		const auto Has = [&Steps](const UObject* Obj) { return Steps.ContainsByPredicate([Obj](const FTransaction* Step) { return Step->ContainsObject(Obj); }); };
		if (Steps.Num() == 0 || Has(BP))
		{
			return false;
		}
		TArray<UObject*> Parts;
		GetObjectsWithOuter(BP, Parts, UELINK_OUTER_NESTED(true));
		for (const UObject* Part : Parts)
		{
			if (Has(Part))
			{
				return false;
			}
		}
		// 组件树、组件模板的外层是生成的类；默认值是类默认对象和它里面的组件
		TArray<UObject*> Values;
		if (UClass* Class = BP->GeneratedClass)
		{
			GetObjectsWithOuter(Class, Values, UELINK_OUTER_NESTED(true));
			if (UObject* Cdo = Class->GetDefaultObject(false))
			{
				TArray<UObject*> Inner;
				GetObjectsWithOuter(Cdo, Inner, UELINK_OUTER_NESTED(true));
				Values.Append(Inner);
				Values.Add(Cdo);
			}
		}
		bool bFound = false;
		for (const UObject* Value : Values)
		{
			if (Has(Value))
			{
				if (Value->IsA<USCS_Node>() || Value->IsA<USimpleConstructionScript>())
				{
					return false;
				}
				bFound = true;
			}
		}
		return bFound;
	}

	bool Undo(const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		if (!RequireNoActiveTx(Error))
		{
			return false;
		}
		UObject* Asset = nullptr;
		const FString Path = Str(A, TEXT("path"));
		if (!Path.IsEmpty())
		{
			FString Ignored;
			Asset = LoadAsset(Path, Ignored);
		}
		FString PieError;
		const bool bTable = Asset && Asset->IsA<UDataTable>();
		if (!RequireNoPIE(bTable ? TEXT("撤回 DataTable 的修改") : TEXT("撤回蓝图修改"), PieError) && !SafeDuringPie(Asset, Str(A, TEXT("tx"))))
		{
			// 只改值不用停：把原值写回去是原地写
			Error = PieError + (bTable ? TEXT("；急着恢复一格的值，可以直接用 datatable.set 把原来的值写回去") : TEXT(""));
			return false;
		}
		const TWeakObjectPtr<UPackage> AssetPkg(Asset ? Asset->GetOutermost() : nullptr);
		const TWeakObjectPtr<UBlueprint> Blueprint(BlueprintOf(Asset));
		const TWeakObjectPtr<UDataTable> AssetTable(Cast<UDataTable>(Asset));
		const TSet<UPackage*> Before = DirtyNow();
		const TSet<FString> PanelBefore = DirtyPackages();
		// 撤回时引擎对每个还原了的对象报一次，据此知道碰到了哪些包、哪些表
		TArray<TWeakObjectPtr<UPackage>> Touched;
		TArray<TWeakObjectPtr<UDataTable>> Tables;
		const FDelegateHandle Watch = FCoreUObjectDelegates::OnObjectTransacted.AddLambda([&Touched, &Tables](UObject* Obj, const FTransactionObjectEvent& Event)
		{
			if (!Obj || Event.GetEventType() != ETransactionObjectEventType::UndoRedo)
			{
				return;
			}
			Touched.AddUnique(TWeakObjectPtr<UPackage>(Obj->GetOutermost()));
			if (UDataTable* Table = Cast<UDataTable>(Obj))
			{
				Tables.AddUnique(TWeakObjectPtr<UDataTable>(Table));
			}
		});
		bool bUndone = false;
		{
			TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			bUndone = UndoTx(Str(A, TEXT("tx")), Error);
		}
		FCoreUObjectDelegates::OnObjectTransacted.Remove(Watch);
		if (!bUndone && Touched.Num() == 0)
		{
			return false;
		}
		if (Touched.Num() == 0 && AssetPkg.IsValid())
		{
			Touched.Add(AssetPkg);
		}
		if (AssetTable.IsValid())
		{
			// 引擎没报到这张表时也照样通知它
			Tables.AddUnique(AssetTable);
		}
		for (const TWeakObjectPtr<UDataTable>& DT : Tables)
		{
			if (DT.IsValid())
			{
				// 行数据是直接换回去的，表自己不知道：通知一声，打开的表格和运行时缓存才跟上
				DT->HandleDataTableChanged();
			}
		}
		// 蓝图撤回后重新编译，让生成的类跟上。PIE 里能走到这里的只有改默认值这类，不用编，也不能编
		FString NoPie;
		if (Blueprint.IsValid() && RequireNoPIE(TEXT("编译蓝图"), NoPie))
		{
			Out->SetObjectField(TEXT("compile"), CompileReport(Blueprint.Get(), true));
		}
		bool bNeedSave = false;
		for (const TWeakObjectPtr<UPackage>& Weak : Touched)
		{
			UPackage* Pkg = Weak.Get();
			if (!Pkg || Pkg == GetTransientPackage() || Pkg->HasAnyPackageFlags(PKG_CompiledIn | PKG_PlayInEditor))
			{
				continue;
			}
			const FString Name = Pkg->GetName();
			// 撤之前已经存过盘了（没脏，或者脏的不是面板改的）：撤完磁盘上还是撤之前的版本
			const bool bWasUnsaved = Before.Contains(Pkg) && PanelBefore.Contains(Name);
			if (Name.StartsWith(TEXT("/Temp/")) || bWasUnsaved || !IFileManager::Get().FileExists(*UELinkAssetPaths::FileOf(Name)))
			{
				continue;
			}
			// 引擎撤销时会按当时的样子还原脏标记，存过盘的会变回「没改过」，这里标回来
			Pkg->SetDirtyFlag(true);
			DirtyPackages().Add(Name);
			bNeedSave = true;
		}
		TrackNewDirty(Before, Out);
		Out->SetBoolField(TEXT("needSave"), bNeedSave);
		// 分成几段的只撤掉一部分时 Error 里写了：上面照样标脏，撤掉的那部分才不会漏存
		Out->SetBoolField(TEXT("undone"), bUndone);
		return bUndone;
	}

	void RegisterOps()
	{
		FAgentPanelBridge& B = FAgentPanelBridge::Get();
		B.AddOp(TEXT("asset.rename"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error) { return Rename(A, Out, Error); });
		B.AddOp(TEXT("asset.delete"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error) { return Delete(A, Out, Error); });
		B.AddOp(TEXT("asset.undo"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error) { return Undo(A, Out, Error); });
	}
}
