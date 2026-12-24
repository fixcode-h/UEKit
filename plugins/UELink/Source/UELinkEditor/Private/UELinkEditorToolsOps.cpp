// 编辑器小工具（2.4.0 起，设计稿「UE 插件优化与扩展」二 P1 资源整理、二 P2 放删 Actor）：
//   asset.redirectors {path, fix?}                  列出文件夹下的重定向器；fix=true 时修复引用并删掉修好的重定向器
//   editor.spawn {class, location?, rotation?, ...}  在编辑器关卡里放一个 Actor（进撤销栈，回 tx）
//   editor.destroy {actors}                         删掉编辑器关卡里的 Actor（进撤销栈，回 tx）
// 只在编辑器进程里有（后台编辑器能列和修重定向器，放删 Actor 要开着的编辑器）。权限确认、P4 签出由面板服务端做。
#include "UELinkCompat.h"
#include "AgentPanelEditorShared.h"
#include "UELinkAssetPaths.h"
#include "UELinkWrite.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Engine/Brush.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptActor.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/FileManager.h"
#include "IAssetTools.h"
#include "Misc/PackageName.h"
#include "Subsystems/EditorActorSubsystem.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/WeakObjectPtrTemplates.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

// 不用匿名命名空间：单体编译时和 AgentPanelAssetOps.cpp 的同名小函数（Registry 等）会撞
namespace UELinkEditorTools
{
	IAssetRegistry& ToolsRegistry()
	{
		return FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	}

	/** 文件夹路径：去掉结尾的 /，必须是挂载点下的目录 */
	bool FolderArg(const TSharedPtr<FJsonObject>& A, FString& Path, FString& Error)
	{
		Path = Str(A, TEXT("path"));
		while (Path.Len() > 1 && Path.EndsWith(TEXT("/")))
		{
			Path.LeftChopInline(1);
		}
		int32 Dot = INDEX_NONE;
		if (!Path.StartsWith(TEXT("/")) || Path == TEXT("/") || Path.FindChar(TEXT('.'), Dot) || SafeName(Path).IsNone() || !FPackageName::IsValidPath(Path))
		{
			Error = FString::Printf(TEXT("文件夹路径不对：%s。要写成挂载点下的目录，如 /Game/Characters"), *Path);
			return false;
		}
		return true;
	}

	/** 一个重定向器：包名、文件、指向谁、谁还在引用它（这些包修复时会被改写、保存） */
	struct FRedirectorRow
	{
		FString Package;
		FString Path;
		FString File;
		FString Target;
		TArray<FName> Referencers;
	};

	TArray<FRedirectorRow> FindRedirectors(const FString& Folder, int32 Limit, int32& Total)
	{
		FARFilter Filter;
		Filter.PackagePaths.Add(FName(*Folder));
		Filter.bRecursivePaths = true;
		Filter.ClassPaths.Add(UObjectRedirector::StaticClass()->GetClassPathName());
		TArray<FAssetData> Found;
		ToolsRegistry().GetAssets(Filter, Found);
		Found.Sort([](const FAssetData& L, const FAssetData& R) { return L.PackageName.LexicalLess(R.PackageName); });
		Total = Found.Num();
		TArray<FRedirectorRow> Rows;
		for (const FAssetData& D : Found)
		{
			if (Rows.Num() >= Limit)
			{
				break;
			}
			FRedirectorRow Row;
			Row.Package = D.PackageName.ToString();
			Row.Path = D.GetObjectPathString();
			Row.File = UELinkAssetPaths::FileOf(Row.Package);
			// 指向谁：加载重定向器本身很便宜（只有一个指针），修复时反正也要加载
			if (UObjectRedirector* R = Cast<UObjectRedirector>(D.GetAsset()))
			{
				Row.Target = R->DestinationObject ? R->DestinationObject->GetPathName() : FString();
			}
			ToolsRegistry().GetReferencers(D.PackageName, Row.Referencers, UE::AssetRegistry::EDependencyCategory::Package);
			Rows.Add(MoveTemp(Row));
		}
		return Rows;
	}

	TSharedPtr<FJsonObject> RowJson(const FRedirectorRow& Row)
	{
		TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("path"), Row.Path);
		O->SetStringField(TEXT("package"), Row.Package);
		O->SetStringField(TEXT("file"), Row.File);
		O->SetBoolField(TEXT("readOnly"), IFileManager::Get().IsReadOnly(*Row.File));
		if (!Row.Target.IsEmpty())
		{
			O->SetStringField(TEXT("target"), Row.Target);
		}
		else
		{
			// 目标没了的重定向器修不了（引擎会跳过），列出来让人自己看
			O->SetBoolField(TEXT("broken"), true);
		}
		TArray<TSharedPtr<FJsonValue>> Refs;
		for (const FName R : Row.Referencers)
		{
			TSharedPtr<FJsonObject> Ref = MakeShared<FJsonObject>();
			const FString Pkg = R.ToString();
			const FString File = UELinkAssetPaths::FileOf(Pkg);
			Ref->SetStringField(TEXT("package"), Pkg);
			Ref->SetStringField(TEXT("file"), File);
			Ref->SetBoolField(TEXT("readOnly"), IFileManager::Get().IsReadOnly(*File));
			// 有没保存的修改：修复时引擎会把它一起存盘，客户端先问清楚
			const UPackage* RefPkg = FindPackage(nullptr, *Pkg);
			if (RefPkg && RefPkg->IsDirty())
			{
				Ref->SetBoolField(TEXT("dirty"), true);
			}
			Refs.Add(JObj(Ref));
		}
		O->SetArrayField(TEXT("referencers"), Refs);
		return O;
	}

	/** 引用方文件现在的修改时间：修完再比一次就知道引擎写了哪些（它自己存盘，不告诉外面存了谁） */
	TMap<FString, FDateTime> FileTimes(const TArray<FRedirectorRow>& Rows)
	{
		TMap<FString, FDateTime> Out;
		for (const FRedirectorRow& Row : Rows)
		{
			for (const FName R : Row.Referencers)
			{
				const FString Pkg = R.ToString();
				if (!Out.Contains(Pkg))
				{
					Out.Add(Pkg, IFileManager::Get().GetTimeStamp(*UELinkAssetPaths::FileOf(Pkg)));
				}
			}
		}
		return Out;
	}

	/** 编辑器世界：PIE 开着时拒绝（放删 Actor 改的是关卡本身，PIE 里的改动停了就没了，容易搞混） */
	UWorld* EditorWorld(FString& Error)
	{
		if (!GEditor || IsRunningCommandlet())
		{
			Error = TEXT("放、删 Actor 要在开着的编辑器里做（后台编辑器没有打开的关卡）");
			return nullptr;
		}
		if (GEditor->PlayWorld || GEditor->IsPlaySessionRequestQueued())
		{
			Error = TEXT("PIE 正在运行：先停 PIE 再改关卡（PIE 里的改动停了就没了）");
			return nullptr;
		}
		UWorld* World = GEditor->GetEditorWorldContext().World();
		if (!World)
		{
			Error = TEXT("编辑器里没有打开的关卡");
		}
		return World;
	}

	/** [x, y, z] → FVector；没给时 Out 不变。写错了报错：当成没给的话 Actor 会悄悄放到原点 */
	bool VecArg(const TSharedPtr<FJsonObject>& A, const TCHAR* Key, FVector& Out, FString& Error)
	{
		const TSharedPtr<FJsonValue> Given = A->TryGetField(Key);
		if (!Given.IsValid() || Given->IsNull())
		{
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		double N[3] = { 0, 0, 0 };
		bool bOk = Given->TryGetArray(Arr) && Arr && Arr->Num() == 3;
		for (int32 i = 0; i < 3 && bOk; ++i)
		{
			bOk = (*Arr)[i].IsValid() && (*Arr)[i]->TryGetNumber(N[i]);
		}
		if (!bOk)
		{
			Error = FString::Printf(TEXT("%s 要写成三个数的数组，如 [0, 0, 100]，没有放"), Key);
			return false;
		}
		Out = FVector(N[0], N[1], N[2]);
		return true;
	}

	/** 关卡：空为当前关卡；否则按关卡包名（/Game/Maps/Sub）或短名（Sub）在已加载的关卡里找 */
	ULevel* FindLevel(UWorld* World, const FString& Name, FString& Error)
	{
		if (Name.IsEmpty())
		{
			return World->GetCurrentLevel();
		}
		TArray<FString> Names;
		for (ULevel* L : World->GetLevels())
		{
			if (!L)
			{
				continue;
			}
			const FString Pkg = L->GetOutermost()->GetName();
			if (Pkg.Equals(Name, ESearchCase::IgnoreCase) || FPackageName::GetShortName(Pkg).Equals(Name, ESearchCase::IgnoreCase))
			{
				return L;
			}
			Names.Add(Pkg);
		}
		Error = FString::Printf(TEXT("编辑器里没有加载关卡 %s（已加载：%s）"), *Name, *FString::Join(Names, TEXT("、")));
		return nullptr;
	}

	TSharedPtr<FJsonObject> ActorJson(const AActor* Actor)
	{
		TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("path"), Actor->GetPathName());
		O->SetStringField(TEXT("name"), Actor->GetName());
		O->SetStringField(TEXT("label"), Actor->GetActorLabel());
		O->SetStringField(TEXT("class"), Actor->GetClass()->GetName());
		O->SetStringField(TEXT("level"), Actor->GetLevel() ? Actor->GetLevel()->GetOutermost()->GetName() : FString());
		const FVector L = Actor->GetActorLocation();
		TArray<TSharedPtr<FJsonValue>> Loc;
		Loc.Add(MakeShared<FJsonValueNumber>(L.X));
		Loc.Add(MakeShared<FJsonValueNumber>(L.Y));
		Loc.Add(MakeShared<FJsonValueNumber>(L.Z));
		O->SetArrayField(TEXT("location"), Loc);
		return O;
	}
}

void AgentPanelEd::RegisterEditorToolsOps()
{
	// 只在函数里打开：写在文件顶层会在单体编译时漏给后面的文件，和它们的同名函数冲突
	using namespace UELinkEditorTools;
	FAgentPanelBridge& B = FAgentPanelBridge::Get();

	// ---------- 重定向器：列出 / 修复（AssetTools.FixupReferencers，和内容浏览器右键「修复重定向器」同一个入口） ----------
	B.AddOp(TEXT("asset.redirectors"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		FString Folder;
		if (!FolderArg(A, Folder, Error))
		{
			return false;
		}
		const int32 Limit = FMath::Clamp(Int(A, TEXT("limit"), 200), 1, 1000);
		int32 Total = 0;
		const TArray<FRedirectorRow> Rows = FindRedirectors(Folder, Limit, Total);
		TArray<TSharedPtr<FJsonValue>> Items;
		for (const FRedirectorRow& Row : Rows)
		{
			Items.Add(JObj(RowJson(Row)));
		}
		Out->SetStringField(TEXT("path"), Folder);
		Out->SetArrayField(TEXT("items"), Items);
		Out->SetNumberField(TEXT("total"), Total);
		if (Total > Rows.Num())
		{
			Out->SetBoolField(TEXT("more"), true);
		}
		if (!Bool(A, TEXT("fix"), false) || Rows.Num() == 0)
		{
			return true;
		}
		if (Total > Rows.Num())
		{
			Error = FString::Printf(TEXT("%s 下有 %d 个重定向器，一次最多修 %d 个：选更小的文件夹分批修"), *Folder, Total, Limit);
			return false;
		}
		if (IsEnginePackage(Folder + TEXT("/Asset")))
		{
			Error = FString::Printf(TEXT("%s 是引擎自带的内容，改了会影响本机所有项目，不在这里修"), *Folder);
			return false;
		}
		// 修复会重存引用方、删资源：正在运行的游戏可能还拿着它们
		if (!RequireNoPIE(TEXT("修复重定向器"), Error) || !RequireNoActiveTx(Error))
		{
			return false;
		}

		TArray<UObjectRedirector*> List;
		for (const FRedirectorRow& Row : Rows)
		{
			FString Ignored;
			if (UObjectRedirector* R = Cast<UObjectRedirector>(LoadAsset(Row.Path, Ignored)))
			{
				if (R->DestinationObject)
				{
					List.Add(R);
				}
			}
		}
		if (List.Num() == 0)
		{
			Error = TEXT("这些重定向器指向的资源都不在了，没法修复：在内容浏览器里看一下再手动删");
			return false;
		}
		RememberOthersDirty();
		const TSet<UPackage*> Before = DirtyNow();
		const TMap<FString, FDateTime> TimesBefore = FileTimes(Rows);
		IAssetTools& Tools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
		{
			// 有存不了的、删不掉的时引擎会弹框，没人点就一直卡着
			TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			// 不弹签出对话框：P4 项目由面板先签出引用方（只读文件签出后可写），引擎这边直接改写保存
			Tools.FixupReferencers(List, false, ERedirectFixupMode::DeleteFixedUpRedirectors);
		}
		TrackNewDirty(Before, Out);

		// 引擎当场写盘的引用方文件：客户端按它收尾（版本管理里标记修改）。写了盘的包里没有没保存的修改了
		TArray<TSharedPtr<FJsonValue>> Written;
		for (const TPair<FString, FDateTime>& T : TimesBefore)
		{
			const FString RefFile = UELinkAssetPaths::FileOf(T.Key);
			if (IFileManager::Get().GetTimeStamp(*RefFile) == T.Value)
			{
				continue;
			}
			Written.Add(JStr(RefFile));
			const UPackage* RefPkg = FindPackage(nullptr, *T.Key);
			if (!RefPkg || !RefPkg->IsDirty())
			{
				ForgetEdits(T.Key);
			}
		}
		Out->SetArrayField(TEXT("written"), Written);

		// 修完再看一遍：还在的就是没修掉的（引用方保存失败、被别的进程占着……原因在 UE 的输出日志里）
		TArray<TSharedPtr<FJsonValue>> Fixed;
		TArray<TSharedPtr<FJsonValue>> Left;
		for (const FRedirectorRow& Row : Rows)
		{
			const bool bGone = !FPackageName::DoesPackageExist(Row.Package) && !IFileManager::Get().FileExists(*Row.File);
			TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetStringField(TEXT("package"), Row.Package);
			O->SetStringField(TEXT("file"), Row.File);
			(bGone ? Fixed : Left).Add(JObj(O));
			if (bGone)
			{
				ForgetEdits(Row.Package);
			}
		}
		Out->SetArrayField(TEXT("fixed"), Fixed);
		Out->SetArrayField(TEXT("left"), Left);
		if (Left.Num())
		{
			Out->SetStringField(TEXT("note"), TEXT("有重定向器没删掉：引用方没能保存（文件只读、被占用）或者目标已经不在，详细原因在 UE 的输出日志里"));
		}
		return true;
	});

	// ---------- 在编辑器关卡里放一个 Actor ----------
	B.AddOp(TEXT("editor.spawn"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UWorld* World = EditorWorld(Error);
		if (!World)
		{
			return false;
		}
		const FString ClassName = Str(A, TEXT("class"));
		UClass* Class = FindClassByName(ClassName);
		if (!Class || !Class->IsChildOf(AActor::StaticClass()))
		{
			Error = Class
				? FString::Printf(TEXT("%s 不是 Actor 类，放不进关卡"), *ClassName)
				: FString::Printf(TEXT("找不到类 %s：写原生类名（StaticMeshActor、PointLight）或蓝图路径（/Game/BP/BP_Enemy）"), *ClassName);
			return false;
		}
		if (Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NotPlaceable))
		{
			Error = FString::Printf(TEXT("%s 是抽象、已弃用或不能放进关卡的类"), *Class->GetName());
			return false;
		}
		ULevel* Level = FindLevel(World, Str(A, TEXT("level")), Error);
		if (!Level || RejectEngineContent(Level, Error) || !RequireNoActiveTx(Error))
		{
			return false;
		}
		FVector Location = FVector::ZeroVector;
		FVector Rot = FVector::ZeroVector;
		FVector Scale = FVector::OneVector;
		if (!VecArg(A, TEXT("location"), Location, Error) || !VecArg(A, TEXT("rotation"), Rot, Error) || !VecArg(A, TEXT("scale"), Scale, Error))
		{
			return false;
		}
		const FTransform Transform(FRotator(Rot.X, Rot.Y, Rot.Z), Location, Scale);

		const TSet<UPackage*> Before = DirtyNow();
		const bool bLevelWasDirty = Level->GetOutermost()->IsDirty();
		FTx Tx(FString::Printf(TEXT("放 %s"), *Class->GetName()));
		// 一 Actor 一文件的关卡（世界分区默认）新 Actor 存在自己的包里：关卡只进撤销记录，不标脏，免得 .umap 跟着白改一次
		Level->Modify(!Level->IsUsingExternalActors());
		TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
		// AddActor 和从内容浏览器拖进视口走同一套（放置后处理、选中新 Actor）
		AActor* Actor = GEditor->AddActor(Level, Class, Transform, true, RF_Transactional, Bool(A, TEXT("select"), true));
		if (!Actor)
		{
			FString TxError;
			// 撤干净了就把动手时标脏的关卡还回去，不然会冒出一个其实没变的「没保存」
			if (Tx.Finish(false, TxError) && !bLevelWasDirty)
			{
				Level->GetOutermost()->SetDirtyFlag(false);
			}
			Error = FString::Printf(TEXT("引擎没有放成功：%s（详细原因在 UE 的输出日志里）"), *Class->GetName());
			return false;
		}
		const FString Label = Str(A, TEXT("label"));
		if (!Label.IsEmpty())
		{
			Actor->SetActorLabel(Label);
		}
		const FString Folder = Str(A, TEXT("folder"));
		if (!SafeName(Folder).IsNone())
		{
			Actor->SetFolderPath(SafeName(Folder));
		}
		NoteDirty(Actor);
		TrackNewDirty(Before, Out);
		FString TxError;
		if (!Tx.Finish(true, TxError))
		{
			Error = TxError;
			return false;
		}
		Out->SetObjectField(TEXT("actor"), ActorJson(Actor));
		// 撤销记录没留下来时 Id 是空的，不给一个撤不回的 tx
		if (!Tx.Id.IsEmpty())
		{
			Out->SetStringField(TEXT("tx"), Tx.Id);
		}
		return true;
	});

	// ---------- 删掉编辑器关卡里的 Actor ----------
	B.AddOp(TEXT("editor.destroy"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UWorld* World = EditorWorld(Error);
		if (!World)
		{
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		if (!A->TryGetArrayField(TEXT("actors"), Arr) || Arr->Num() == 0)
		{
			Error = TEXT("actors 要给 Actor 路径的数组（ue_find kind=actor 找到的 path）");
			return false;
		}
		if (Arr->Num() > 100)
		{
			Error = TEXT("一次最多删 100 个 Actor");
			return false;
		}
		TArray<AActor*> Actors;
		TArray<TSharedPtr<FJsonValue>> Missing;
		TArray<TSharedPtr<FJsonValue>> Gone;
		for (const TSharedPtr<FJsonValue>& V : *Arr)
		{
			FString Path;
			if (!V.IsValid() || !V->TryGetString(Path))
			{
				continue;
			}
			AActor* Actor = SafeName(Path).IsNone() ? nullptr : FindObject<AActor>(nullptr, *Path);
			if (!Actor || Actor->GetWorld() != World || !IsValid(Actor))
			{
				Missing.Add(JStr(Path.Left(300)));
				continue;
			}
			// 同一个写了两遍：交给引擎删两次会出错
			if (Actors.Contains(Actor))
			{
				continue;
			}
			// 每个关卡自带的这几个在大纲里删不掉，这里也不删：没了它们关卡就坏了，后面一用到编辑器就崩
			ULevel* Owner = Actor->GetLevel();
			if (Actor->IsA<AWorldSettings>() || Actor->IsA<ALevelScriptActor>() || (Owner && Owner->GetDefaultBrush() == Actor))
			{
				Error = FString::Printf(TEXT("%s 是关卡自带的（%s），不能删，这一批都没动"), *Actor->GetName(), *Actor->GetClass()->GetName());
				return false;
			}
			Actors.Add(Actor);
			Gone.Add(JObj(ActorJson(Actor)));
		}
		if (Actors.Num() == 0)
		{
			Error = TEXT("编辑器关卡里一个都没找到（PIE 里的 Actor 不能用这个删）");
			return false;
		}
		UEditorActorSubsystem* Sub = GEditor->GetEditorSubsystem<UEditorActorSubsystem>();
		if (!Sub)
		{
			Error = TEXT("编辑器的 Actor 子系统没加载");
			return false;
		}
		if (!RequireNoActiveTx(Error))
		{
			return false;
		}
		// 这次会改到的包：Actor 自己的包（一 Actor 一文件的关卡）或它所在的关卡。只有它们记进「面板改过」，
		// 用户先前自己改的别的关卡不算，免得 ue_save 一并存掉
		TSet<FString> Changed;
		for (const AActor* Actor : Actors)
		{
			if (Actor->GetLevel() && RejectEngineContent(Actor->GetLevel(), Error))
			{
				return false;
			}
			Changed.Add(Actor->GetOutermost()->GetName());
		}
		FTx Tx(FString::Printf(TEXT("删 %d 个 Actor"), Actors.Num()));
		const TSet<UPackage*> Before = DirtyNow();
		// 动手前没有未保存修改的包：没删成时把脏标记还回去
		TArray<TWeakObjectPtr<UPackage>> Clean;
		for (AActor* Actor : Actors)
		{
			if (ULevel* L = Actor->GetLevel())
			{
				for (UPackage* Pkg : {L->GetOutermost(), Actor->GetOutermost()})
				{
					if (!Pkg->IsDirty())
					{
						Clean.Add(Pkg);
					}
				}
			}
		}
		// 先记完再标脏：同一个关卡里有好几个 Actor 时，标过第一个就分不出原来脏不脏了
		for (AActor* Actor : Actors)
		{
			if (ULevel* L = Actor->GetLevel())
			{
				L->Modify(!L->IsUsingExternalActors());
			}
		}
		TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
		if (!Sub->DestroyActors(Actors))
		{
			FString TxError;
			if (Tx.Finish(false, TxError))
			{
				for (const TWeakObjectPtr<UPackage>& Weak : Clean)
				{
					if (UPackage* Pkg = Weak.Get())
					{
						Pkg->SetDirtyFlag(false);
					}
				}
			}
			Error = TEXT("引擎没有删成功（详细原因在 UE 的输出日志里）");
			if (!TxError.IsEmpty())
			{
				Error += TEXT("。") + TxError;
			}
			return false;
		}
		for (const FString& Name : Changed)
		{
			const UPackage* Pkg = FindPackage(nullptr, *Name);
			if (Pkg && Pkg->IsDirty())
			{
				DirtyPackages().Add(Name);
			}
		}
		TrackNewDirty(Before, Out);
		FString TxError;
		if (!Tx.Finish(true, TxError))
		{
			Error = TxError;
			return false;
		}
		Out->SetArrayField(TEXT("destroyed"), Gone);
		if (Missing.Num())
		{
			Out->SetArrayField(TEXT("missing"), Missing);
		}
		// 撤销记录没留下来时 Id 是空的，不给一个撤不回的 tx
		if (!Tx.Id.IsEmpty())
		{
			Out->SetStringField(TEXT("tx"), Tx.Id);
		}
		return true;
	});
}
