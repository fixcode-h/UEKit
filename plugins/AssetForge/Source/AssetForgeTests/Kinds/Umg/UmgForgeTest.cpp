// Copyright Epic Games, Inc. All Rights Reserved.

#include "CQTest.h"

#include "Core/ForgeDoc.h"
#include "Core/ForgeJsonText.h"
#include "Core/ForgeTypes.h"
#include "Kinds/Umg/UmgForge.h"

#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"

#if WITH_AUTOMATION_WORKER

/**
 * UMG 处理器的守门用例。
 *
 * 测的是「通用层给不了、只有这个 kind 才知道」的判定：控件名在 UMG 里是导入时的
 * **匹配键**，所以兄弟重名在这里是硬错误（通用层只给警告——行为树的节点名就只是标签）。
 *
 * 能用 dry-run 判断的就走 dry-run：`ImportDocument` 做完校验就返回，不建包、不写盘。
 * 增量同步（改名、换位置）只有真导入才看得出来，那几条把资产写到 `/Temp`（Saved 目录），用完删掉文件。
 */
TEST_CLASS_WITH_FLAGS(UmgForgeTest, "AssetForge.Umg",
                      EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
{
	/** 造一份最小文档，只换 root 那一段。 */
	static bool ParseDocument(const FString& InRootBody, FForgeDocument& OutDocument)
	{
		const FString Text = FString::Printf(TEXT(R"({
			"kind": "umg-widget",
			"schemaVersion": 1,
			"revision": 1,
			"asset": "/Game/UI/Test/WBP_ForgeProbe",
			"parent": "/Script/UMG.UserWidget",
			"root": %s
		})"), *InRootBody);

		TSharedPtr<FJsonObject> Json;
		FString Error;
		if (!ForgeJsonText::ParseObject(Text, Json, Error))
		{
			return false;
		}

		TArray<FForgeDiagnostic> Diagnostics;
		return ForgeDoc::Parse(Json, TEXT("test.json"), OutDocument, Diagnostics);
	}

	static bool HasErrorAt(const FForgeReport& InReport, const FString& InFieldPath)
	{
		for (const FForgeDiagnostic& Diagnostic : InReport.Diagnostics)
		{
			if (Diagnostic.FieldPath == InFieldPath && Diagnostic.Severity == EForgeSeverity::Error)
			{
				return true;
			}
		}
		return false;
	}

	/** 依次导入几份 root 到同一个资产，返回最后资产里真正的控件树；中途失败返回 false，原因在 OutReport 里。 */
	static bool ImportInOrder(const TArray<FString>& InRootBodies, FForgeNode& OutRoot, FForgeReport& OutReport)
	{
		const FString Asset = TEXT("/Temp/AssetForgeTests/WBP_") + FGuid::NewGuid().ToString();
		bool bSucceeded = true;
		for (const FString& RootBody : InRootBodies)
		{
			FForgeDocument Document;
			if (!ParseDocument(RootBody, Document))
			{
				return false;
			}
			Document.Asset = Asset;
			OutReport = FForgeReport();
			if (!UmgForge::ImportDocument(Document, /*bDryRun=*/false, OutReport))
			{
				bSucceeded = false;
				break;
			}
		}

		FForgeReport ReadReport;
		bSucceeded = bSucceeded && UmgForge::ReadAssetTree(Asset, OutRoot, ReadReport);
		IFileManager::Get().Delete(*FPackageName::LongPackageNameToFilename(Asset, FPackageName::GetAssetPackageExtension()), /*RequireExists=*/false, /*EvenReadOnly=*/true, /*Quiet=*/true);
		return bSucceeded;
	}

	/** 按名字一层层往下找，例如 "Left/Row2"。 */
	static const FForgeNode* FindNode(const FForgeNode& InRoot, const FString& InPath)
	{
		TArray<FString> Names;
		InPath.ParseIntoArray(Names, TEXT("/"));
		const FForgeNode* Node = &InRoot;
		for (const FString& Name : Names)
		{
			Node = Node->Children.FindByPredicate([&Name](const FForgeNode& InChild) { return InChild.Name == Name; });
			if (Node == nullptr)
			{
				return nullptr;
			}
		}
		return Node;
	}

	TEST_METHOD(只装一个子控件的容器能换子控件)
	{
		const TCHAR* Body = TEXT(R"({
			"class": "SizeBox",
			"name": "Root",
			"children": [ { "class": "HorizontalBox", "name": "%s", "children": [ { "class": "TextBlock", "name": "Label" } ] } ]
		})");
		FForgeNode Root;
		FForgeReport Report;
		ASSERT_THAT(IsTrue(ImportInOrder({ FString(Body).Replace(TEXT("%s"), TEXT("Row1")), FString(Body).Replace(TEXT("%s"), TEXT("Row4")) }, Root, Report),
			TEXT("子控件换了名字应能照常导入")));
		ASSERT_THAT(IsNull(FindNode(Root, TEXT("Row1")), TEXT("旧的应已删掉")));
		ASSERT_THAT(IsNotNull(FindNode(Root, TEXT("Row4/Label")), TEXT("新的和它里面的控件都应在")));
	}

	TEST_METHOD(控件名换到另一个父控件下)
	{
		FForgeNode Root;
		FForgeReport Report;
		ASSERT_THAT(IsTrue(ImportInOrder({
			TEXT(R"({
				"class": "HorizontalBox",
				"name": "Root",
				"children": [
					{ "class": "SizeBox", "name": "Left", "children": [ { "class": "VerticalBox", "name": "Row1" } ] },
					{ "class": "SizeBox", "name": "Right", "children": [ { "class": "VerticalBox", "name": "Row2", "children": [ { "class": "TextBlock", "name": "Label" } ] } ] }
				]
			})"),
			TEXT(R"({
				"class": "HorizontalBox",
				"name": "Root",
				"children": [
					{ "class": "SizeBox", "name": "Left", "children": [ { "class": "HorizontalBox", "name": "Row2", "children": [ { "class": "Image", "name": "Label" } ] } ] },
					{ "class": "SizeBox", "name": "Right", "children": [ { "class": "VerticalBox", "name": "Row3" } ] }
				]
			})")
		}, Root, Report), TEXT("名字换了父控件又换了类型，应能照常导入")));
		ASSERT_THAT(IsNotNull(FindNode(Root, TEXT("Left/Row2/Label")), TEXT("左边应是新的 Row2")));
		ASSERT_THAT(IsNotNull(FindNode(Root, TEXT("Right/Row3")), TEXT("右边应是 Row3")));
	}

	TEST_METHOD(只装一个子控件的容器写了两个被拒绝)
	{
		FForgeDocument Document;
		ASSERT_THAT(IsTrue(ParseDocument(TEXT(R"({
			"class": "SizeBox",
			"name": "Root",
			"children": [
				{ "class": "TextBlock", "name": "First" },
				{ "class": "TextBlock", "name": "Second" }
			]
		})"), Document), TEXT("测试文档本身应能解析")));

		FForgeReport Report;
		const bool bSucceeded = UmgForge::ImportDocument(Document, /*bDryRun=*/true, Report);

		ASSERT_THAT(IsFalse(bSucceeded, TEXT("第二个放不进去，应报错，不能显示成功而控件丢了")));
		ASSERT_THAT(IsTrue(HasErrorAt(Report, TEXT("root.children")), TEXT("诊断应指向出问题的 children")));
	}

	TEST_METHOD(兄弟重名被拒绝)
	{
		FForgeDocument Document;
		ASSERT_THAT(IsTrue(ParseDocument(TEXT(R"({
			"class": "VerticalBox",
			"name": "Root",
			"children": [
				{ "class": "TextBlock", "name": "Label" },
				{ "class": "TextBlock", "name": "Label" }
			]
		})"), Document), TEXT("测试文档本身应能解析")));

		FForgeReport Report;
		const bool bSucceeded = UmgForge::ImportDocument(Document, /*bDryRun=*/true, Report);

		ASSERT_THAT(IsFalse(bSucceeded, TEXT("重名会让匹配键失去唯一性，UMG 侧必须拒绝")));
		ASSERT_THAT(IsTrue(HasErrorAt(Report, TEXT("root.children")),
			TEXT("诊断应是 error 级别并指向出问题的 children")));
	}

	TEST_METHOD(不同父节点下的同名控件通过)
	{
		FForgeDocument Document;
		ASSERT_THAT(IsTrue(ParseDocument(TEXT(R"({
			"class": "HorizontalBox",
			"name": "Root",
			"children": [
				{ "class": "VerticalBox", "name": "Left", "children": [ { "class": "TextBlock", "name": "Label" } ] },
				{ "class": "VerticalBox", "name": "Right", "children": [ { "class": "TextBlock", "name": "Label" } ] }
			]
		})"), Document), TEXT("测试文档本身应能解析")));

		FForgeReport Report;
		const bool bSucceeded = UmgForge::ImportDocument(Document, /*bDryRun=*/true, Report);

		ASSERT_THAT(IsTrue(bSucceeded, TEXT("重名只在同一父节点下才破坏唯一性")));
	}
};

#endif // WITH_AUTOMATION_WORKER
