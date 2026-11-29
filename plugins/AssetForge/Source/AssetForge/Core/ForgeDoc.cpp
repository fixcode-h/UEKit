// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/ForgeDoc.h"
#include "AssetForgeCompat.h"

#include "Core/ForgeStyles.h"

namespace ForgeDoc
{

namespace
{
	const TCHAR* const GFieldKind = TEXT("kind");
	const TCHAR* const GFieldSchemaVersion = TEXT("schemaVersion");
	const TCHAR* const GFieldRevision = TEXT("revision");
	const TCHAR* const GFieldAsset = TEXT("asset");
	const TCHAR* const GFieldParent = TEXT("parent");
	const TCHAR* const GFieldRoot = TEXT("root");
	const TCHAR* const GFieldClass = TEXT("class");
	const TCHAR* const GFieldName = TEXT("name");
	const TCHAR* const GFieldRef = TEXT("ref");
	const TCHAR* const GFieldProps = TEXT("props");
	const TCHAR* const GFieldSlot = TEXT("slot");
	const TCHAR* const GFieldChildren = TEXT("children");
	const TCHAR* const GFieldStyle = TEXT("style");
	const TCHAR* const GFieldStyles = TEXT("styles");
	/** 编辑器用的 JSON Schema 指针：写回时由管道按配置位置重新算，读的时候忽略。 */
	const TCHAR* const GFieldSchemaRef = TEXT("$schema");

	FString MakeChildPath(const FString& InParentPath, const FString& InField)
	{
		return InParentPath.IsEmpty() ? InField : FString::Printf(TEXT("%s.%s"), *InParentPath, *InField);
	}

	bool ReadRequiredString(const TSharedPtr<FJsonObject>& InJson, const TCHAR* InField, const FString& InPath, FString& OutValue, TArray<FForgeDiagnostic>& OutDiagnostics)
	{
		if (InJson->TryGetStringField(InField, OutValue) && !OutValue.IsEmpty())
		{
			return true;
		}

		OutDiagnostics.Emplace(
			EForgeSeverity::Error,
			MakeChildPath(InPath, InField),
			FString::Printf(TEXT("缺少必需字段 `%s`，或它不是非空字符串"), InField));
		return false;
	}

	bool ReadRequiredInt(const TSharedPtr<FJsonObject>& InJson, const TCHAR* InField, const FString& InPath, int32& OutValue, TArray<FForgeDiagnostic>& OutDiagnostics)
	{
		if (InJson->TryGetNumberField(InField, OutValue))
		{
			return true;
		}

		OutDiagnostics.Emplace(
			EForgeSeverity::Error,
			MakeChildPath(InPath, InField),
			FString::Printf(TEXT("缺少必需字段 `%s`，或它不是整数"), InField));
		return false;
	}
}

bool ParseNode(const TSharedPtr<FJsonObject>& InJson, const FString& InNodePath, FForgeNode& OutNode, TArray<FForgeDiagnostic>& OutDiagnostics)
{
	if (!InJson.IsValid())
	{
		OutDiagnostics.Emplace(EForgeSeverity::Error, InNodePath, TEXT("节点必须是 JSON 对象"));
		return false;
	}

	bool bOk = true;
	bOk &= ReadRequiredString(InJson, GFieldName, InNodePath, OutNode.Name, OutDiagnostics);

	InJson->TryGetStringField(GFieldRef, OutNode.Ref);

	if (InJson->HasField(GFieldRef))
	{
		// 给了 ref 就可以省掉 class：那个类名由被引用的配置解析出来（见 ForgePipeline::ResolveRefs）。
		InJson->TryGetStringField(GFieldClass, OutNode.ClassName);
	}
	else
	{
		bOk &= ReadRequiredString(InJson, GFieldClass, InNodePath, OutNode.ClassName, OutDiagnostics);
	}

	if (const TSharedPtr<FJsonObject>* PropsObject = nullptr; InJson->TryGetObjectField(GFieldProps, PropsObject))
	{
		OutNode.Props = *PropsObject;
	}

	if (const TSharedPtr<FJsonObject>* SlotObject = nullptr; InJson->TryGetObjectField(GFieldSlot, SlotObject))
	{
		OutNode.Slot = *SlotObject;
	}

	// 样式引用只在这里认名字；展开要等整份文档的 styles 读完（见 Parse），单独解析节点时名字原样留着。
	if (const TSharedPtr<FJsonValue>* StyleValue = InJson->Values.Find(FForgeJsonKey(FString(GFieldStyle))); StyleValue != nullptr)
	{
		bOk &= ForgeStyles::ParseStyleRefs(*StyleValue, MakeChildPath(InNodePath, GFieldStyle), OutNode.Styles, OutDiagnostics);
	}

	if (const TArray<TSharedPtr<FJsonValue>>* ChildrenArray = nullptr; InJson->TryGetArrayField(GFieldChildren, ChildrenArray))
	{
		int32 Index = 0;
		for (const TSharedPtr<FJsonValue>& ChildValue : *ChildrenArray)
		{
			const FString ChildPath = FString::Printf(TEXT("%s.children[%d]"), *InNodePath, Index);
			++Index;

			const TSharedPtr<FJsonObject>* ChildObject = nullptr;
			if (!ChildValue.IsValid() || !ChildValue->TryGetObject(ChildObject) || !ChildObject->IsValid())
			{
				OutDiagnostics.Emplace(EForgeSeverity::Error, ChildPath, TEXT("子节点必须是 JSON 对象"));
				bOk = false;
				continue;
			}

			FForgeNode Child;
			bOk &= ParseNode(*ChildObject, ChildPath, Child, OutDiagnostics);
			OutNode.Children.Add(MoveTemp(Child));
		}
	}

	// 未识别的字段收进 Extra：通用层只保证不丢，由各 kind 自己解释。
	if (const TSharedPtr<FJsonObject> Extra = MakeShared<FJsonObject>(); Extra.IsValid())
	{
		for (const auto& Pair : InJson->Values)
		{
			const FString KeyString(ASSETFORGE_JSON_KEY(Pair.Key));
			if (KeyString != GFieldClass
				&& KeyString != GFieldName
				&& KeyString != GFieldRef
				&& KeyString != GFieldProps
				&& KeyString != GFieldSlot
				&& KeyString != GFieldStyle
				&& KeyString != GFieldChildren)
			{
				Extra->SetField(KeyString, Pair.Value);
			}
		}

		if (Extra->Values.Num() > 0)
		{
			OutNode.Extra = Extra;
		}
	}

	// 兄弟重名只给警告，不拦：name 是不是匹配键由**各 kind 自己**决定。
	// UMG 用它做匹配键（重名必须报错，那边会再查一遍）；行为树的节点没有稳定名字，
	// 同级的两个 Wait 是常态，位置才是它的身份。
	TSet<FString> SeenNames;
	for (const FForgeNode& Child : OutNode.Children)
	{
		bool bAlreadyPresent = false;
		SeenNames.Add(Child.Name, &bAlreadyPresent);
		if (bAlreadyPresent)
		{
			OutDiagnostics.Emplace(
				EForgeSeverity::Warning,
				FString::Printf(TEXT("%s.children"), *InNodePath),
				FString::Printf(
					TEXT("同一父节点下出现重名 `%s`；若这个 kind 用 name 做匹配键就会匹配错，请确认它按位置匹配"),
					*Child.Name));
		}
	}

	return bOk;
}

TSharedPtr<FJsonObject> NodeToJson(const FForgeNode& InNode)
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(GFieldClass, InNode.ClassName);
	Json->SetStringField(GFieldName, InNode.Name);

	if (!InNode.Ref.IsEmpty())
	{
		Json->SetStringField(GFieldRef, InNode.Ref);
	}

	if (InNode.Styles.Num() == 1)
	{
		Json->SetStringField(GFieldStyle, InNode.Styles[0]);
	}
	else if (InNode.Styles.Num() > 1)
	{
		TArray<TSharedPtr<FJsonValue>> StyleNames;
		for (const FString& StyleName : InNode.Styles)
		{
			StyleNames.Add(MakeShared<FJsonValueString>(StyleName));
		}
		Json->SetArrayField(GFieldStyle, StyleNames);
	}

	if (InNode.Props.IsValid() && InNode.Props->Values.Num() > 0)
	{
		Json->SetObjectField(GFieldProps, InNode.Props);
	}

	if (InNode.Slot.IsValid() && InNode.Slot->Values.Num() > 0)
	{
		Json->SetObjectField(GFieldSlot, InNode.Slot);
	}

	if (InNode.Extra.IsValid())
	{
		for (const auto& Pair : InNode.Extra->Values)
		{
			const FString KeyString(ASSETFORGE_JSON_KEY(Pair.Key));
			if (!Json->HasField(KeyString))
			{
				Json->SetField(KeyString, Pair.Value);
			}
		}
	}

	if (InNode.Children.Num() > 0)
	{
		TArray<TSharedPtr<FJsonValue>> ChildrenArray;
		ChildrenArray.Reserve(InNode.Children.Num());
		for (const FForgeNode& Child : InNode.Children)
		{
			ChildrenArray.Add(MakeShared<FJsonValueObject>(NodeToJson(Child)));
		}
		Json->SetArrayField(GFieldChildren, ChildrenArray);
	}

	return Json;
}

bool Parse(const TSharedPtr<FJsonObject>& InJson, const FString& InSourcePath, FForgeDocument& OutDocument, TArray<FForgeDiagnostic>& OutDiagnostics)
{
	if (!InJson.IsValid())
	{
		OutDiagnostics.Emplace(EForgeSeverity::Error, TEXT(""), TEXT("配置文件的顶层必须是 JSON 对象"));
		return false;
	}

	OutDocument.SourcePath = InSourcePath;

	bool bOk = true;
	bOk &= ReadRequiredString(InJson, GFieldKind, TEXT(""), OutDocument.Kind, OutDiagnostics);
	bOk &= ReadRequiredInt(InJson, GFieldSchemaVersion, TEXT(""), OutDocument.SchemaVersion, OutDiagnostics);
	bOk &= ReadRequiredString(InJson, GFieldAsset, TEXT(""), OutDocument.Asset, OutDiagnostics);

	// revision 与 parent 缺失不致命：revision 只用于警告，parent 在资产已存在时可由现有资产推断。
	InJson->TryGetNumberField(GFieldRevision, OutDocument.Revision);
	InJson->TryGetStringField(GFieldParent, OutDocument.Parent);

	if (!bOk)
	{
		return false;
	}

	if (OutDocument.SchemaVersion != CurrentSchemaVersion)
	{
		OutDiagnostics.Emplace(
			EForgeSeverity::Error,
			GFieldSchemaVersion,
			FString::Printf(
				TEXT("schemaVersion=%d 不是本插件支持的版本（当前 %d）；升级插件或迁移配置，不要靠猜测继续"),
				OutDocument.SchemaVersion,
				CurrentSchemaVersion));
		return false;
	}

	const TSharedPtr<FJsonObject>* RootObject = nullptr;
	if (!InJson->TryGetObjectField(GFieldRoot, RootObject) || !RootObject->IsValid())
	{
		OutDiagnostics.Emplace(EForgeSeverity::Error, GFieldRoot, TEXT("缺少必需字段 `root`，或它不是 JSON 对象"));
		return false;
	}

	bOk &= ParseNode(*RootObject, GFieldRoot, OutDocument.Root, OutDiagnostics);

	// 样式在这里展开进 Props / Slot：后面的导入、演练、差异看到的就是「手抄了样式」的文档，都不用认样式。
	if (InJson->HasField(GFieldStyles))
	{
		const TSharedPtr<FJsonObject>* StylesObject = nullptr;
		if (!InJson->TryGetObjectField(GFieldStyles, StylesObject) || StylesObject == nullptr || !StylesObject->IsValid())
		{
			OutDiagnostics.Emplace(EForgeSeverity::Error, GFieldStyles, TEXT("styles 必须是对象：{ \"样式名\": { \"props\": {…}, \"slot\": {…} } }"));
			bOk = false;
		}
		else if (ForgeStyles::ValidateStyles(*StylesObject, OutDiagnostics))
		{
			OutDocument.Styles = *StylesObject;
		}
		else
		{
			bOk = false;
		}
	}
	if (bOk)
	{
		bOk &= ForgeStyles::ExpandTree(OutDocument.Root, GFieldRoot, OutDocument.Styles, OutDiagnostics);
	}

	// 未识别字段原样留着：回写时不丢信息，也便于将来加字段时向前兼容。
	const TSharedPtr<FJsonObject> Extra = MakeShared<FJsonObject>();
	for (const auto& Pair : InJson->Values)
	{
		// UE 5.8 的 FJsonObject::Values 以 UE::FSharedString 为键，跨到 FString 才能比较与写回。
		const FString KeyString(ASSETFORGE_JSON_KEY(Pair.Key));
		if (KeyString != GFieldKind
			&& KeyString != GFieldSchemaVersion
			&& KeyString != GFieldRevision
			&& KeyString != GFieldAsset
			&& KeyString != GFieldParent
			&& KeyString != GFieldRoot
			&& KeyString != GFieldStyles
			&& KeyString != GFieldSchemaRef)
		{
			Extra->SetField(KeyString, Pair.Value);
		}
	}
	if (Extra->Values.Num() > 0)
	{
		OutDocument.Extra = Extra;
	}

	return bOk;
}

TSharedPtr<FJsonObject> ToJson(const FForgeDocument& InDocument)
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(GFieldKind, InDocument.Kind);
	Json->SetNumberField(GFieldSchemaVersion, InDocument.SchemaVersion);
	Json->SetNumberField(GFieldRevision, InDocument.Revision);
	Json->SetStringField(GFieldAsset, InDocument.Asset);

	if (!InDocument.Parent.IsEmpty())
	{
		Json->SetStringField(GFieldParent, InDocument.Parent);
	}

	// 写回时还原样式：styles 原样写，引用了样式的节点去掉和样式相同的属性（不改 InDocument 本身）。
	if (InDocument.Styles.IsValid())
	{
		Json->SetObjectField(GFieldStyles, InDocument.Styles);
		Json->SetObjectField(GFieldRoot, NodeToJson(ForgeStyles::StripTree(InDocument.Root, InDocument.Styles)));
	}
	else
	{
		Json->SetObjectField(GFieldRoot, NodeToJson(InDocument.Root));
	}

	if (InDocument.Extra.IsValid())
	{
		for (const auto& Pair : InDocument.Extra->Values)
		{
			const FString KeyString(ASSETFORGE_JSON_KEY(Pair.Key));
			if (!Json->HasField(KeyString))
			{
				Json->SetField(KeyString, Pair.Value);
			}
		}
	}

	return Json;
}

} // namespace ForgeDoc
