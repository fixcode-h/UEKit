// 资源通用层（和具体资源类型无关）：摘要、整份导出、引用关系、数据校验、新建、复制。改名 / 移动、删除、撤回在 UELinkAssetMove.cpp。
// 新建和复制只改内存并标脏，保存另走 asset.save；面板服务端负责权限、确认、操作记录和 P4。
#include "UELinkCompat.h"
#include "AgentPanelEditorShared.h"
#include "UELinkAssetPaths.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Curves/CurveBase.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/CurveTable.h"
#include "Engine/DataAsset.h"
#include "Engine/DataTable.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "HAL/FileManager.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/DataValidation.h"
#include "Misc/EngineVersion.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "ObjectTools.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Interface.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

namespace
{
	/** 逐层往外查，最多 Depth 层、Limit 个；每项带是第几层 */
	TArray<TSharedPtr<FJsonValue>> RelatedTree(const FName Root, bool bReferencers, bool bHardOnly, int32 Depth, int32 Limit, int32& Total)
	{
		TArray<TSharedPtr<FJsonValue>> Items;
		TSet<FName> Seen;
		Seen.Add(Root);
		TArray<FName> Layer;
		Layer.Add(Root);
		Total = 0;
		for (int32 Level = 1; Level <= Depth && Layer.Num(); ++Level)
		{
			TArray<FName> Next;
			for (const FName From : Layer)
			{
				TArray<FName> Found;
				UELinkAssetPaths::Related(From, bReferencers, bHardOnly, Found);
				for (const FName Pkg : Found)
				{
					if (Seen.Contains(Pkg))
					{
						continue;
					}
					Seen.Add(Pkg);
					Next.Add(Pkg);
					++Total;
					if (Items.Num() < Limit)
					{
						TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
						O->SetStringField(TEXT("package"), Pkg.ToString());
						O->SetNumberField(TEXT("level"), Level);
						if (Level > 1)
						{
							O->SetStringField(TEXT("via"), From.ToString());
						}
						Items.Add(JObj(O));
					}
				}
			}
			Layer = MoveTemp(Next);
		}
		return Items;
	}

	/** 导出时一个对象的内容：路径、类和全部属性（对象引用只给路径） */
	TSharedPtr<FJsonObject> ExportObject(UObject* Obj, const UObject* Root, int32 MaxChars)
	{
		TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("path"), Obj->GetPathName());
		O->SetStringField(TEXT("name"), Obj->GetName());
		O->SetStringField(TEXT("class"), Obj->GetClass()->GetName());
		if (Obj != Root && Obj->GetOuter() && Obj->GetOuter() != Root)
		{
			O->SetStringField(TEXT("outer"), Obj->GetOuter()->GetPathName());
		}
		O->SetArrayField(TEXT("props"), ListProps(Obj->GetClass(), Obj, FString(), MaxChars, Obj));
		return O;
	}

	int32 OuterDepth(const UObject* Obj, const UObject* Root)
	{
		int32 Depth = 0;
		for (const UObject* O = Obj; O && O != Root; O = O->GetOuter())
		{
			++Depth;
		}
		return Depth;
	}

	/** 新建蓝图时按父类定蓝图类型；控件蓝图、动画蓝图有自己的资源类，这里不建 */
	bool BlueprintTypeFor(UClass* Parent, EBlueprintType& Type, FString& Error)
	{
		static const TCHAR* Special[] = { TEXT("/Script/UMG.UserWidget"), TEXT("/Script/Engine.AnimInstance") };
		for (const TCHAR* Path : Special)
		{
			UClass* C = FindObject<UClass>(nullptr, Path);
			if (C && Parent->IsChildOf(C))
			{
				Error = FString::Printf(TEXT("父类是 %s：控件蓝图和动画蓝图现在还不能用这个工具新建，请在编辑器里建好再改"), *Parent->GetName());
				return false;
			}
		}
		if (!FKismetEditorUtilities::CanCreateBlueprintOfClass(Parent))
		{
			Error = FString::Printf(TEXT("%s 不能当蓝图的父类（没有标 Blueprintable）"), *Parent->GetName());
			return false;
		}
		Type = BPTYPE_Normal;
		if (Parent == UInterface::StaticClass())
		{
			Type = BPTYPE_Interface;
		}
		else if (Parent->IsChildOf(UBlueprintFunctionLibrary::StaticClass()))
		{
			Type = BPTYPE_FunctionLibrary;
		}
		return true;
	}

	/** 一个资源的数据校验（引擎的 IsDataValid，项目写的校验器也会跑）；蓝图再带一份编译结果 */
	TSharedPtr<FJsonObject> ValidateOne(UObject* Obj)
	{
		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		FDataValidationContext Context;
		// 走 const 版本：5.4 起非 const 的 IsDataValid(FDataValidationContext&) 弃用（会报 C4996），const 版各版本都有
		const EDataValidationResult Result = static_cast<const UObject*>(Obj)->IsDataValid(Context);
		Out->SetStringField(TEXT("result"), Result == EDataValidationResult::Invalid ? TEXT("invalid") : Result == EDataValidationResult::Valid ? TEXT("valid") : TEXT("notValidated"));
		TArray<TSharedPtr<FJsonValue>> Issues;
		for (const FDataValidationContext::FIssue& I : Context.GetIssues())
		{
			TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetStringField(TEXT("severity"), I.Severity == EMessageSeverity::Error ? TEXT("error") : TEXT("warning"));
			O->SetStringField(TEXT("text"), I.Message.ToString());
			Issues.Add(JObj(O));
		}
		Out->SetArrayField(TEXT("issues"), Issues);
		if (UBlueprint* BP = Cast<UBlueprint>(Obj))
		{
			Out->SetObjectField(TEXT("compile"), CompileReport(BP, false));
		}
		return Out;
	}

	/** 批量校验：每个资源回结果、错误和警告条数、前 5 条；完整结果写 Saved/UELink/validate/<时间>.json（ADR 0067：长内容写文件回路径） */
	bool ValidateMany(const TArray<TSharedPtr<FJsonValue>>& Paths, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		if (Paths.Num() == 0 || Paths.Num() > 200)
		{
			Error = Paths.Num() == 0 ? TEXT("paths 是空的") : TEXT("一次最多查 200 个资源，请分批");
			return false;
		}
		TArray<TSharedPtr<FJsonValue>> Items;
		TArray<TSharedPtr<FJsonValue>> Full;
		int32 Errors = 0;
		int32 Warnings = 0;
		for (const TSharedPtr<FJsonValue>& P : Paths)
		{
			const FString Path = P->AsString();
			TSharedPtr<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("path"), Path);
			FString LoadError;
			UObject* Obj = LoadAsset(Path, LoadError);
			if (!Obj)
			{
				Item->SetStringField(TEXT("result"), TEXT("missing"));
				Item->SetStringField(TEXT("error"), LoadError);
				Item->SetNumberField(TEXT("errors"), 1);
				Item->SetNumberField(TEXT("warnings"), 0);
				++Errors;
				Items.Add(JObj(Item));
				Full.Add(JObj(Item));
				continue;
			}
			const TSharedPtr<FJsonObject> R = ValidateOne(Obj);
			int32 E = 0;
			int32 W = 0;
			TArray<TSharedPtr<FJsonValue>> Top;
			for (const TSharedPtr<FJsonValue>& I : R->GetArrayField(TEXT("issues")))
			{
				const TSharedPtr<FJsonObject> IssueObj = I.IsValid() ? I->AsObject() : nullptr;
				const bool bErr = IssueObj.IsValid() && IssueObj->GetStringField(TEXT("severity")) == TEXT("error");
				E += bErr ? 1 : 0;
				W += bErr ? 0 : 1;
				if (Top.Num() < 5)
				{
					Top.Add(I);
				}
			}
			const TSharedPtr<FJsonObject>* Compile = nullptr;
			if (R->TryGetObjectField(TEXT("compile"), Compile))
			{
				int32 CE = 0;
				int32 CW = 0;
				(*Compile)->TryGetNumberField(TEXT("errors"), CE);
				(*Compile)->TryGetNumberField(TEXT("warnings"), CW);
				E += CE;
				W += CW;
			}
			Errors += E;
			Warnings += W;
			Item->SetStringField(TEXT("result"), R->GetStringField(TEXT("result")));
			Item->SetNumberField(TEXT("errors"), E);
			Item->SetNumberField(TEXT("warnings"), W);
			Item->SetArrayField(TEXT("issues"), Top);
			Items.Add(JObj(Item));
			R->SetStringField(TEXT("path"), Path);
			Full.Add(JObj(R));
		}
		Out->SetArrayField(TEXT("items"), Items);
		Out->SetNumberField(TEXT("errors"), Errors);
		Out->SetNumberField(TEXT("warnings"), Warnings);
		TSharedPtr<FJsonObject> Report = MakeShared<FJsonObject>();
		Report->SetArrayField(TEXT("items"), Full);
		FString Text;
		const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
		FJsonSerializer::Serialize(Report.ToSharedRef(), Writer);
		const FString File = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UELink/validate") / (FDateTime::Now().ToString(TEXT("%Y%m%d-%H%M%S")) + TEXT(".json")));
		if (FFileHelper::SaveStringToFile(Text, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			Out->SetStringField(TEXT("report"), File);
		}
		return true;
	}

}

void AgentPanelEd::RegisterAssetOps()
{
	FAgentPanelBridge& B = FAgentPanelBridge::Get();

	// ---------- 摘要：类、文件、标签、子对象、引用数量 ----------
	B.AddOp(TEXT("asset.describe"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UObject* Obj = LoadAsset(Str(A, TEXT("path")), Error);
		if (!Obj)
		{
			return false;
		}
		UPackage* Pkg = Obj->GetOutermost();
		Out->SetStringField(TEXT("path"), Obj->GetPathName());
		Out->SetStringField(TEXT("name"), Obj->GetName());
		Out->SetStringField(TEXT("class"), Obj->GetClass()->GetName());
		TArray<TSharedPtr<FJsonValue>> Chain;
		for (UClass* C = Obj->GetClass()->GetSuperClass(); C && Chain.Num() < 12; C = C->GetSuperClass())
		{
			Chain.Add(JStr(C->GetName()));
		}
		Out->SetArrayField(TEXT("classChain"), Chain);
		Out->SetStringField(TEXT("package"), Pkg->GetName());
		const FString File = PackageFile(Pkg);
		Out->SetStringField(TEXT("file"), File);
		const int64 Size = IFileManager::Get().FileSize(*File);
		Out->SetBoolField(TEXT("onDisk"), Size >= 0);
		if (Size >= 0)
		{
			Out->SetNumberField(TEXT("size"), static_cast<double>(Size));
			Out->SetBoolField(TEXT("readOnly"), IFileManager::Get().IsReadOnly(*File));
		}
		Out->SetBoolField(TEXT("dirty"), Pkg->IsDirty());

		// 蓝图：父类和编译状态放在摘要里，细节用 bp.outline
		if (UBlueprint* BP = Cast<UBlueprint>(Obj))
		{
			TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetStringField(TEXT("parent"), BP->ParentClass ? BP->ParentClass->GetPathName() : FString());
			O->SetStringField(TEXT("status"), StatusText(BP));
			O->SetStringField(TEXT("generatedClass"), BP->GeneratedClass ? BP->GeneratedClass->GetPathName() : FString());
			O->SetNumberField(TEXT("graphs"), AllGraphs(BP).Num());
			O->SetNumberField(TEXT("variables"), BP->NewVariables.Num());
			Out->SetObjectField(TEXT("blueprint"), O);
		}
		if (UDataTable* DT = Cast<UDataTable>(Obj))
		{
			TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetStringField(TEXT("rowStruct"), DT->GetRowStruct() ? DT->GetRowStruct()->GetPathName() : FString());
			O->SetNumberField(TEXT("rows"), DT->GetRowMap().Num());
			Out->SetObjectField(TEXT("dataTable"), O);
		}

		// 资源注册表里的标签（不用加载资源就能搜的那些）
		TSharedPtr<FJsonObject> Tags = MakeShared<FJsonObject>();
		const FAssetData Data = UELinkAssetPaths::AssetReg().GetAssetByObjectPath(FSoftObjectPath(Obj));
		if (Data.IsValid())
		{
			Data.TagsAndValues.ForEach([&Tags](const TPair<FName, FAssetTagValueRef>& Pair)
			{
				const FString Value = Pair.Value.AsString();
				// 蓝图内搜索的索引数据很长、不是给人看的
				if (Value.Len() <= 300)
				{
					Tags->SetStringField(Pair.Key.ToString(), Value);
				}
			});
		}
		Out->SetObjectField(TEXT("tags"), Tags);

		// 子对象大纲（内嵌的实例化对象、组件模板等），只列名字和类
		TArray<UObject*> Subs;
		GetObjectsWithOuter(Obj, Subs, UELINK_OUTER_NESTED(false));
		TArray<TSharedPtr<FJsonValue>> SubList;
		for (UObject* S : Subs)
		{
			if (S && !S->HasAnyFlags(RF_Transient) && SubList.Num() < 60)
			{
				SubList.Add(JObj(Brief(S)));
			}
		}
		Out->SetArrayField(TEXT("subobjects"), SubList);
		Out->SetNumberField(TEXT("subobjectCount"), Subs.Num());

		TArray<FName> Deps;
		TArray<FName> Refs;
		UELinkAssetPaths::Related(Pkg->GetFName(), false, false, Deps);
		UELinkAssetPaths::Related(Pkg->GetFName(), true, false, Refs);
		Out->SetNumberField(TEXT("dependencies"), Deps.Num());
		Out->SetNumberField(TEXT("referencers"), Refs.Num());
		return true;
	});

	// ---------- 引用关系 ----------
	B.AddOp(TEXT("asset.refs"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		FString Package;
		FString Name;
		if (!UELinkAssetPaths::SplitAssetPath(Str(A, TEXT("path")), Package, Name, Error))
		{
			return false;
		}
		if (!UELinkAssetPaths::PackageExists(Package))
		{
			Error = FString::Printf(TEXT("找不到资源 %s"), *Package);
			return false;
		}
		const FString Direction = Str(A, TEXT("direction"), TEXT("both"));
		const bool bHard = Bool(A, TEXT("hard"), false);
		const int32 Depth = FMath::Clamp(Int(A, TEXT("depth"), 1), 1, 4);
		const int32 Limit = FMath::Clamp(Int(A, TEXT("limit"), 100), 1, 1000);
		Out->SetStringField(TEXT("package"), Package);
		if (Direction != TEXT("referencers"))
		{
			int32 Total = 0;
			Out->SetArrayField(TEXT("dependencies"), RelatedTree(FName(*Package), false, bHard, Depth, Limit, Total));
			Out->SetNumberField(TEXT("dependencyTotal"), Total);
		}
		if (Direction != TEXT("dependencies"))
		{
			int32 Total = 0;
			Out->SetArrayField(TEXT("referencers"), RelatedTree(FName(*Package), true, bHard, Depth, Limit, Total));
			Out->SetNumberField(TEXT("referencerTotal"), Total);
		}
		return true;
	});

	// ---------- 整份导出：自己的属性 + 内嵌子对象的属性；蓝图导出类默认值和组件模板（图表用 bp.graph） ----------
	B.AddOp(TEXT("asset.export"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UObject* Asset = LoadAsset(Str(A, TEXT("path")), Error);
		if (!Asset)
		{
			return false;
		}
		const bool bToFile = Bool(A, TEXT("file"), false);
		const int32 MaxChars = bToFile ? 0 : FMath::Clamp(Int(A, TEXT("maxChars"), 2000), 200, 20000);
		const int32 Depth = FMath::Clamp(Int(A, TEXT("depth"), 2), 0, 8);
		const int32 Offset = FMath::Max(Int(A, TEXT("offset"), 0), 0);
		const int32 Limit = bToFile ? MAX_int32 : FMath::Clamp(Int(A, TEXT("limit"), 20), 1, 200);

		UObject* Root = Asset;
		TArray<UObject*> Subs;
		if (UBlueprint* BP = Cast<UBlueprint>(Asset))
		{
			if (!BP->GeneratedClass)
			{
				Error = TEXT("这个蓝图还没有生成的类（没编译过），先编译");
				return false;
			}
			Root = BP->GeneratedClass->GetDefaultObject();
			Out->SetStringField(TEXT("note"), TEXT("蓝图导出的是类默认值和组件模板；变量定义、函数和图表用 ue_blueprint 的 outline / graph"));
			Root->GetDefaultSubobjects(Subs);
			if (BP->SimpleConstructionScript)
			{
				for (USCS_Node* N : BP->SimpleConstructionScript->GetAllNodes())
				{
					if (N && N->ComponentTemplate)
					{
						Subs.AddUnique(N->ComponentTemplate);
					}
				}
			}
		}
		else
		{
			TArray<UObject*> All;
			GetObjectsWithOuter(Asset, All, UELINK_OUTER_NESTED(true));
			for (UObject* S : All)
			{
				if (S && !S->HasAnyFlags(RF_Transient) && OuterDepth(S, Asset) <= Depth)
				{
					Subs.Add(S);
				}
			}
		}

		Out->SetNumberField(TEXT("format"), 1);
		Out->SetStringField(TEXT("engine"), FEngineVersion::Current().ToString(EVersionComponent::Patch));
		Out->SetStringField(TEXT("asset"), Asset->GetPathName());
		Out->SetStringField(TEXT("assetClass"), Asset->GetClass()->GetName());
		if (Offset == 0)
		{
			Out->SetObjectField(TEXT("root"), ExportObject(Root, Root, MaxChars));
		}
		TArray<TSharedPtr<FJsonValue>> List;
		for (int32 i = Offset; i < Subs.Num() && List.Num() < Limit; ++i)
		{
			List.Add(JObj(ExportObject(Subs[i], Root, MaxChars)));
		}
		Out->SetArrayField(TEXT("subobjects"), List);
		Out->SetNumberField(TEXT("subobjectTotal"), Subs.Num());
		if (Offset + List.Num() < Subs.Num())
		{
			Out->SetNumberField(TEXT("next"), Offset + List.Num());
		}

		if (bToFile)
		{
			// 写成文件：整份不截断，放在 Saved/AgentPanel/export/ 下，回包里只给文件路径
			FString Text;
			const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
			FJsonSerializer::Serialize(Out.ToSharedRef(), Writer);
			const FString File = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("AgentPanel") / TEXT("export") / (Asset->GetName() + TEXT(".json")));
			if (!FFileHelper::SaveStringToFile(Text, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				Error = FString::Printf(TEXT("写不了文件 %s"), *File);
				return false;
			}
			Out = MakeShared<FJsonObject>();
			Out->SetStringField(TEXT("file"), File);
			Out->SetNumberField(TEXT("chars"), Text.Len());
			Out->SetNumberField(TEXT("subobjectTotal"), Subs.Num());
		}
		return true;
	});

	// ---------- 数据校验：资源自己的 IsDataValid；蓝图另报编译状态 ----------
	B.AddOp(TEXT("asset.validate"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		// 2.4 起 paths 一次查多个（提交前检查）：回每个资源的条数和前几条，完整结果写文件只回路径
		const TArray<TSharedPtr<FJsonValue>>* Paths = nullptr;
		if (A->TryGetArrayField(TEXT("paths"), Paths))
		{
			return ValidateMany(*Paths, Out, Error);
		}
		UObject* Obj = LoadAsset(Str(A, TEXT("path")), Error);
		if (!Obj)
		{
			return false;
		}
		const TSharedPtr<FJsonObject> R = ValidateOne(Obj);
		for (const auto& Pair : R->Values)
		{
			Out->SetField(UELINK_JSON_KEY(Pair.Key), Pair.Value);
		}
		return true;
	});

	// ---------- 新建：蓝图（parent）、DataTable（rowStruct）、DataAsset 子类、曲线、曲线表 ----------
	B.AddOp(TEXT("asset.create"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		FString Package;
		FString Name;
		if (!UELinkAssetPaths::SplitAssetPath(Str(A, TEXT("path")), Package, Name, Error) || UELinkAssetPaths::RejectEnginePath(Package, Error))
		{
			return false;
		}
		if (UELinkAssetPaths::PackageExists(Package))
		{
			Error = FString::Printf(TEXT("%s 已经存在"), *Package);
			return false;
		}
		const FString ClassName = Str(A, TEXT("class"), TEXT("Blueprint"));
		const bool bDryRun = Bool(A, TEXT("dryRun"), false);
		const bool bBlueprint = ClassName.Equals(TEXT("Blueprint"), ESearchCase::IgnoreCase);
		UClass* Class = bBlueprint ? UBlueprint::StaticClass() : FindClassByName(ClassName);
		if (!Class)
		{
			Error = FString::Printf(TEXT("找不到类 %s"), *ClassName);
			return false;
		}

		UClass* Parent = nullptr;
		EBlueprintType BPType = BPTYPE_Normal;
		UScriptStruct* RowStruct = nullptr;
		if (bBlueprint)
		{
			const FString ParentName = Str(A, TEXT("parent"), TEXT("Actor"));
			Parent = FindClassByName(ParentName);
			if (!Parent)
			{
				Error = FString::Printf(TEXT("找不到父类 %s"), *ParentName);
				return false;
			}
			if (!BlueprintTypeFor(Parent, BPType, Error))
			{
				return false;
			}
		}
		else if (Class->IsChildOf(UDataTable::StaticClass()))
		{
			const FString StructName = Str(A, TEXT("rowStruct"));
			RowStruct = FindStructByName(StructName);
			if (!RowStruct)
			{
				Error = FString::Printf(TEXT("新建 DataTable 要给行结构 rowStruct，找不到：%s"), *StructName);
				return false;
			}
		}
		else if (Class->HasAnyClassFlags(CLASS_Abstract) || !(Class->IsChildOf(UDataAsset::StaticClass()) || Class->IsChildOf(UCurveBase::StaticClass()) || Class->IsChildOf(UCurveTable::StaticClass())))
		{
			Error = FString::Printf(TEXT("现在能新建的类型：Blueprint（给 parent）、DataTable（给 rowStruct）、DataAsset 的非抽象子类、曲线和曲线表；%s 不在其中"), *Class->GetName());
			return false;
		}
		Out->SetStringField(TEXT("path"), Package + TEXT(".") + Name);
		Out->SetStringField(TEXT("class"), Class->GetName());
		if (bDryRun)
		{
			Out->SetBoolField(TEXT("dryRun"), true);
			return true;
		}
		if (!RequireNoActiveTx(Error))
		{
			return false;
		}

		RememberOthersDirty();
		UPackage* Pkg = CreatePackage(*Package);
		UObject* Created = nullptr;
		if (bBlueprint)
		{
			Created = FKismetEditorUtilities::CreateBlueprint(Parent, Pkg, FName(*Name), BPType, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(), FName(TEXT("AgentPanel")));
		}
		else
		{
			Created = NewObject<UObject>(Pkg, Class, FName(*Name), RF_Public | RF_Standalone | RF_Transactional);
			if (UDataTable* DT = Cast<UDataTable>(Created))
			{
				DT->RowStruct = RowStruct;
			}
		}
		if (!Created)
		{
			Error = TEXT("引擎没有建出这个资源");
			return false;
		}
		FAssetRegistryModule::AssetCreated(Created);
		NoteDirty(Created);
		Out->SetStringField(TEXT("path"), Created->GetPathName());
		Out->SetStringField(TEXT("package"), Pkg->GetName());
		Out->SetStringField(TEXT("file"), PackageFile(Pkg));
		return true;
	});

	// ---------- 复制到新路径 ----------
	B.AddOp(TEXT("asset.duplicate"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UObject* Src = LoadAsset(Str(A, TEXT("path")), Error);
		if (!Src)
		{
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
		Out->SetStringField(TEXT("path"), Package + TEXT(".") + Name);
		if (Bool(A, TEXT("dryRun"), false))
		{
			Out->SetBoolField(TEXT("dryRun"), true);
			return true;
		}
		if (!RequireNoActiveTx(Error))
		{
			return false;
		}
		RememberOthersDirty();
		ObjectTools::FPackageGroupName PGN;
		PGN.PackageName = Package;
		PGN.GroupName = FString();
		PGN.ObjectName = Name;
		TSet<UPackage*> Refused;
		UObject* Copy = ObjectTools::DuplicateSingleObject(Src, PGN, Refused, false);
		if (!Copy)
		{
			Error = TEXT("引擎没有复制成功");
			return false;
		}
		FAssetRegistryModule::AssetCreated(Copy);
		NoteDirty(Copy);
		Out->SetStringField(TEXT("path"), Copy->GetPathName());
		Out->SetStringField(TEXT("package"), Copy->GetOutermost()->GetName());
		Out->SetStringField(TEXT("file"), PackageFile(Copy->GetOutermost()));
		return true;
	});
}
