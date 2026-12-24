// 蓝图写入：bp.node_search（能放哪些节点，和编辑器右键菜单同一个来源）、bp.edit（操作列表，整批在一个事务里）、bp.compile。
// 不提供整张图替换：整图替换会丢掉没读到的部分，一处写错全图报废（设计稿「蓝图读写 · 写」）。
// 任何一步失败整批取消；dryRun 照常执行和编译，拿到结果后取消，不留改动。
// 每一步怎么做在 UELinkBpEdit*.cpp，这里只管开事务、逐条执行、编译、回滚
#include "AgentPanelEditorShared.h"
#include "UELinkBpEdit.h"
#include "UELinkBpNames.h"
#include "UELinkBpSpawners.h"
#include "UELinkBpUndo.h"
#include "UELinkWrite.h"

#include "BlueprintNodeSpawner.h"
#include "CoreGlobals.h"
#include "EdGraph/EdGraphNode.h"
#include "Engine/Blueprint.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Class.h"
#include "UObject/Package.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

/** 逐条执行。全部做成返回空，否则返回「第几个操作失败：原因」 */
static FString RunBlueprintOps(UELinkBp::FEdit& Edit, const TArray<TSharedPtr<FJsonValue>>& Ops, TArray<TSharedPtr<FJsonValue>>& Results)
{
	for (int32 i = 0; i < Ops.Num(); ++i)
	{
		const TSharedPtr<FJsonObject>* Op = nullptr;
		if (!Ops[i].IsValid() || !Ops[i]->TryGetObject(Op) || !Op || !Op->IsValid())
		{
			return FString::Printf(TEXT("第 %d 个操作失败：每个操作要是一个对象 {op: ...}"), i + 1);
		}
		const FString What = Str(*Op, TEXT("op"));
		TSharedPtr<FJsonObject> Res = MakeShared<FJsonObject>();
		Res->SetStringField(TEXT("op"), What);
		// 2.14：name / node 给数组、通配符或 componentClass 时展开成多条同样的操作（UELinkBpNames.cpp）
		TArray<TSharedPtr<FJsonObject>> Each;
		FString OpError;
		if (!ExpandBlueprintOp(Edit.BP, *Op, Each, OpError))
		{
			return FString::Printf(TEXT("第 %d 个操作（%s）失败：%s"), i + 1, *What, *OpError);
		}
		TArray<TSharedPtr<FJsonValue>> Subs;
		for (const TSharedPtr<FJsonObject>& One : Each)
		{
			// 不写成 Each.Num() == 1 ? Res : MakeShared<FJsonObject>()：TSharedPtr 和 TSharedRef 混在条件表达式里要靠隐式转换，各版本引擎和编译器不一定认
			TSharedPtr<FJsonObject> Sub = Res;
			if (Each.Num() > 1)
			{
				Sub = MakeShared<FJsonObject>();
			}
			if (!Edit.Run(One, Sub, OpError))
			{
				if (OpError.IsEmpty())
				{
					OpError = TEXT("没有成功（引擎没给原因）");
				}
				if (Each.Num() > 1)
				{
					OpError = FString::Printf(TEXT("%s：%s"), *SubOpLabel(One), *OpError);
				}
				return FString::Printf(TEXT("第 %d 个操作（%s）失败：%s"), i + 1, *What, *OpError);
			}
			if (Each.Num() > 1)
			{
				Sub->SetStringField(TEXT("name"), SubOpLabel(One));
				Subs.Add(JObj(Sub));
			}
		}
		if (Each.Num() > 1)
		{
			Res->SetNumberField(TEXT("count"), Each.Num());
			Res->SetArrayField(TEXT("each"), Subs);
		}
		Results.Add(JObj(Res));
	}
	return FString();
}

/** 撤掉整批，让蓝图和生成的类回到动手前的样子（内容、脏标记）。没能完全回去时返回原因，蓝图留着脏标记 */
static FString RollbackBlueprint(UELinkBp::FEdit& Edit, FTx& Tx, bool bWasDirty)
{
	FString Why;
	const bool bUndone = Tx.Finish(false, Why);
	// 撤掉之后重新编译，让生成的类跟着回去
	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Edit.BP);
	CompileQuiet(Edit.BP);
	const TArray<FString> Stuck = Edit.KeptDefaults.Restore(Edit.BP);
	if (Stuck.Num())
	{
		Why += (Why.IsEmpty() ? FString() : FString(TEXT("；"))) + FString::Printf(TEXT("这些默认值没能回到原样：%s，用「放弃改动」丢掉%s"), *FString::Join(Stuck, TEXT("、")), DiscardWarning());
	}
	if (!bUndone || Stuck.Num())
	{
		NoteDirty(Edit.BP);
		return Why;
	}
	if (!bWasDirty)
	{
		Edit.BP->GetOutermost()->SetDirtyFlag(false);
	}
	return FString();
}

/** 全部撤回以后，只是因为编译重建了实例、跟着重编了子蓝图才变脏的包：内容没变，去掉脏标记，不然下次保存会把它们一起签出、重写 */
static void CleanNewDirty(const TSet<UPackage*>& Before)
{
	for (UPackage* Pkg : DirtyNow())
	{
		if (Pkg && !Before.Contains(Pkg))
		{
			Pkg->SetDirtyFlag(false);
		}
	}
}

/**
 * 每一步都被 where / ifMissing 跳过，或者新旧一样：当成没来过。不标脏、不编译、不给 tx，
 * 不然批量改几百个蓝图时，没动过的也会跟着签出、重写
 */
static bool FinishUnchanged(UBlueprint* BP, FTx& Tx, const TSet<UPackage*>& DirtyBefore, FString& Error)
{
	if (!Tx.Finish(false, Error))
	{
		NoteDirty(BP);
		return false;
	}
	CleanNewDirty(DirtyBefore);
	return true;
}

void AgentPanelEd::RegisterBlueprintEditOps()
{
	FAgentPanelBridge& B = FAgentPanelBridge::Get();

	// ---------- 能放哪些节点：按关键字查，候选项和编辑器右键菜单同一个来源、同一套过滤 ----------
	B.AddOp(TEXT("bp.node_search"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UBlueprint* BP = LoadBlueprint(Str(A, TEXT("path")), Error);
		if (!BP)
		{
			return false;
		}
		UEdGraph* G = FindGraph(BP, Str(A, TEXT("graph")), Error);
		if (!G)
		{
			return false;
		}
		const FString Query = Str(A, TEXT("query")).TrimStartAndEnd();
		if (Query.Len() < 2)
		{
			Error = TEXT("query 至少写两个字符（函数名、变量名、节点名的一部分）");
			return false;
		}
		TArray<UELinkBp::FSpawnerHit> Found;
		UELinkBp::SearchSpawners(BP, G, Query, Found);
		const int32 Limit = FMath::Clamp(Int(A, TEXT("limit"), 30), 1, 200);
		TArray<TSharedPtr<FJsonValue>> Items;
		for (int32 i = 0; i < Found.Num() && i < Limit; ++i)
		{
			const UELinkBp::FSpawnerHit& Hit = Found[i];
			const TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			O->SetStringField(TEXT("spawner"), UELinkBp::SpawnerKey(Hit.Spawner));
			O->SetStringField(TEXT("name"), Hit.Name);
			O->SetStringField(TEXT("category"), Hit.Category);
			if (!Hit.Owner.IsEmpty())
			{
				O->SetStringField(TEXT("owner"), Hit.Owner);
			}
			O->SetStringField(TEXT("nodeClass"), Hit.Spawner->NodeClass->GetName());
			Items.Add(JObj(O));
		}
		Out->SetArrayField(TEXT("items"), Items);
		Out->SetNumberField(TEXT("total"), Found.Num());
		return true;
	});

	// ---------- 操作列表 ----------
	B.AddOp(TEXT("bp.edit"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UBlueprint* BP = LoadBlueprint(Str(A, TEXT("path")), Error);
		if (!BP || RejectEngineContent(BP, Error))
		{
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>* Ops = nullptr;
		if (!A->TryGetArrayField(TEXT("ops"), Ops) || !Ops || !Ops->Num())
		{
			Error = TEXT("要给 ops（操作数组）");
			return false;
		}
		// 演练也会真的执行和编译一遍，所以同样拦
		if (!RequireNoPIE(TEXT("改蓝图"), Error) || !RequireNoActiveTx(Error))
		{
			return false;
		}
		// 用户刚按过 Ctrl+Z、默认值还没写回去：先做完，免得晚一步把这次改的盖掉
		UELinkBp::SettleUserUndo();
		const bool bDryRun = Bool(A, TEXT("dryRun"), false);
		const bool bCompile = Bool(A, TEXT("compile"), true);
		// 改类型、删东西时编辑器可能弹确认框，会把 /rpc 卡在模态窗口上：按无人值守走默认选项
		TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
		const bool bWasDirty = BP->GetOutermost()->IsDirty();
		const TSet<UPackage*> DirtyBefore = DirtyNow();

		FTx Tx(FString::Printf(TEXT("%s %d 个操作"), *BP->GetName(), Ops->Num()));
		if (!Tx.IsValid())
		{
			Error = TEXT("编辑器现在不记撤销步骤（正在模拟运行，或这个进程没有撤销栈）：改错了退不回去，也没法演练，所以没有改");
			return false;
		}
		// 先不标脏：可能一步都没真改。改了的在编译前由 MarkBlueprint… 标，也记在事务里
		BP->Modify(false);

		UELinkBp::FEdit Edit;
		Edit.BP = BP;
		Edit.Tx = &Tx;
		Edit.bDryRun = bDryRun;
		TArray<TSharedPtr<FJsonValue>> Results;
		const FString Failed = RunBlueprintOps(Edit, *Ops, Results);

		if (Failed.IsEmpty() && !Edit.bChanged)
		{
			if (!FinishUnchanged(BP, Tx, DirtyBefore, Error))
			{
				return false;
			}
			Out->SetStringField(TEXT("path"), BP->GetPathName());
			Out->SetBoolField(TEXT("dryRun"), bDryRun);
			Out->SetBoolField(TEXT("unchanged"), true);
			Out->SetArrayField(TEXT("results"), Results);
			return true;
		}

		TSharedPtr<FJsonObject> Compile;
		if (Failed.IsEmpty())
		{
			if (Edit.bStructural)
			{
				FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
			}
			else
			{
				FBlueprintEditorUtils::MarkBlueprintAsModified(BP);
			}
			// 编译会重建关卡里的实例，不能记进这一步：撤的时候会把它们换回已经废弃的旧对象
			Tx.Pause();
			if (bCompile || bDryRun)
			{
				Compile = CompileReport(BP, true);
			}
		}

		if (!Failed.IsEmpty() || bDryRun)
		{
			const FString Left = RollbackBlueprint(Edit, Tx, bWasDirty);
			if (Left.IsEmpty())
			{
				CleanNewDirty(DirtyBefore);
			}
			else
			{
				// 没能完全撤回：别的包（重建实例的关卡、跟着重编的子蓝图）里可能也留着改动，告诉用户，不瞒着
				TrackNewDirty(DirtyBefore, Out);
			}
			if (!Failed.IsEmpty())
			{
				Error = Failed + TEXT("。") + (Left.IsEmpty() ? FString(TEXT("整批已取消，蓝图没有变化")) : Left);
				return false;
			}
			if (!Left.IsEmpty())
			{
				Error = Left;
				return false;
			}
		}
		else
		{
			FString Ignored;
			Tx.Finish(true, Ignored);
			NoteDirty(BP);
			TrackNewDirty(DirtyBefore, Out);
			if (Tx.Id.Len())
			{
				UELinkBp::KeepForUndo(Tx.Id, BP, Edit.KeptDefaults);
				Out->SetStringField(TEXT("tx"), Tx.Id);
			}
		}
		Out->SetStringField(TEXT("path"), BP->GetPathName());
		Out->SetBoolField(TEXT("dryRun"), bDryRun);
		Out->SetArrayField(TEXT("results"), Results);
		if (Compile.IsValid())
		{
			Out->SetObjectField(TEXT("compile"), Compile);
		}
		return true;
	});

	// ---------- 编译 ----------
	B.AddOp(TEXT("bp.compile"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UBlueprint* BP = LoadBlueprint(Str(A, TEXT("path")), Error);
		if (!BP || !RequireNoPIE(TEXT("编译蓝图"), Error) || !RequireNoActiveTx(Error))
		{
			return false;
		}
		// 编译会连带弄脏别的包，先记下哪些本来就是别人改脏的
		RememberOthersDirty();
		const TSet<UPackage*> DirtyBefore = DirtyNow();
		Out->SetStringField(TEXT("path"), BP->GetPathName());
		Out->SetObjectField(TEXT("compile"), CompileReport(BP, true));
		TrackNewDirty(DirtyBefore, Out);
		return true;
	});
}
