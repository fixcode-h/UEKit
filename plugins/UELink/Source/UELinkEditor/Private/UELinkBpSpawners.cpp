// 见 UELinkBpSpawners.h
#include "UELinkBpSpawners.h"
#include "AgentPanelEditorShared.h"
#include "UELinkBpSafety.h"

#include "BlueprintActionDatabase.h"
#include "BlueprintActionFilter.h"
#include "BlueprintFunctionNodeSpawner.h"
#include "BlueprintNodeBinder.h"
#include "BlueprintNodeSpawner.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "K2Node_CallFunction.h"
#include "UObject/Class.h"
#include "UObject/Package.h"

using namespace AgentPanelEd;

namespace UELinkBp
{
	/** 和编辑器右键菜单同一个判断：蓝图种类、图的种类、节点自己的限制、私有成员都在里面 */
	static bool SpawnerFits(FBlueprintActionFilter& Filter, const UObject* ActionOwner, const UBlueprintNodeSpawner* Sp)
	{
		if (!ActionOwner || !Sp)
		{
			return false;
		}
		FBlueprintActionInfo Info(ActionOwner, Sp);
		return !Filter.IsFiltered(Info);
	}

	FString SpawnerKey(const UBlueprintNodeSpawner* Sp)
	{
		return Sp->GetSpawnerSignature().AsGuid().ToString(EGuidFormats::Digits).ToLower();
	}

	void SearchSpawners(UBlueprint* BP, UEdGraph* Graph, const FString& Query, TArray<FSpawnerHit>& Out)
	{
		const FString Q = Query.ToLower();
		const FBlueprintActionDatabase::FActionRegistry& Registry = FBlueprintActionDatabase::Get().GetAllActions();
		for (const auto& Entry : Registry)
		{
			const UObject* ActionOwner = Entry.Key.ResolveObjectPtr();
			for (UBlueprintNodeSpawner* Sp : Entry.Value)
			{
				if (!Sp || !Sp->NodeClass)
				{
					continue;
				}
				const FBlueprintActionUiSpec& Ui = Sp->PrimeDefaultUiSpec(Graph);
				const FString Name = Ui.MenuName.ToString();
				const FString Low = Name.ToLower();
				FString Owner;
				FString FuncName;
				if (const UBlueprintFunctionNodeSpawner* Fn = Cast<UBlueprintFunctionNodeSpawner>(Sp))
				{
					if (const UFunction* F = Fn->GetFunction())
					{
						FuncName = F->GetName().ToLower();
						Owner = F->GetOwnerClass() ? F->GetOwnerClass()->GetName() : FString();
					}
				}
				int32 Score = 0;
				if (Low == Q || FuncName == Q)
				{
					Score = 100;
				}
				else if (Low.StartsWith(Q) || FuncName.StartsWith(Q))
				{
					Score = 60;
				}
				else if (Low.Contains(Q) || FuncName.Contains(Q))
				{
					Score = 30;
				}
				else if (Ui.Keywords.ToString().ToLower().Contains(Q))
				{
					Score = 10;
				}
				if (!Score)
				{
					continue;
				}
				// 这个蓝图自己和父类上的成员排前面
				if (!Owner.IsEmpty() && BP->SkeletonGeneratedClass)
				{
					for (const UClass* C = BP->SkeletonGeneratedClass; C; C = C->GetSuperClass())
					{
						if (C->GetName() == Owner || C->GetName() == TEXT("SKEL_") + Owner)
						{
							Score += 20;
							break;
						}
					}
				}
				FSpawnerHit Hit;
				Hit.Spawner = Sp;
				Hit.ActionOwner = ActionOwner;
				Hit.Name = Name;
				Hit.Category = Ui.Category.ToString();
				Hit.Owner = Owner;
				Hit.Score = Score;
				Out.Add(Hit);
			}
		}
		// 过滤要建节点模板，比较慢，只对名字对得上的做；也不在遍历动作库的时候做
		FBlueprintActionFilter Filter(FBlueprintActionFilter::EFlags::BPFILTER_NoFlags);
		Filter.Context.Blueprints.Add(BP);
		Filter.Context.Graphs.Add(Graph);
		Out.RemoveAll([&Filter](const FSpawnerHit& H) { return !SpawnerFits(Filter, H.ActionOwner, H.Spawner); });
		Out.Sort([](const FSpawnerHit& L, const FSpawnerHit& R)
		{
			return L.Score != R.Score ? L.Score > R.Score : L.Name.Len() < R.Name.Len();
		});
	}

	UEdGraphNode* SpawnByKey(UBlueprint* BP, UEdGraph* G, const FString& Key, bool& bExisting, FString& Error)
	{
		bExisting = false;
		UBlueprintNodeSpawner* Found = nullptr;
		const UObject* ActionOwner = nullptr;
		const FBlueprintActionDatabase::FActionRegistry& Registry = FBlueprintActionDatabase::Get().GetAllActions();
		for (const auto& Entry : Registry)
		{
			for (UBlueprintNodeSpawner* Sp : Entry.Value)
			{
				if (Sp && Sp->NodeClass && SpawnerKey(Sp) == Key)
				{
					Found = Sp;
					ActionOwner = Entry.Key.ResolveObjectPtr();
					break;
				}
			}
			if (Found)
			{
				break;
			}
		}
		if (!Found)
		{
			Error = FString::Printf(TEXT("没有 spawner %s（键来自 node_search 的结果；编辑器重启或蓝图结构变了以后要重新查）"), *Key);
			return nullptr;
		}
		if (!CheckNodeClass(Found->NodeClass, G, Error))
		{
			return nullptr;
		}
		FBlueprintActionFilter Filter(FBlueprintActionFilter::EFlags::BPFILTER_NoFlags);
		Filter.Context.Blueprints.Add(BP);
		Filter.Context.Graphs.Add(G);
		if (!SpawnerFits(Filter, ActionOwner, Found))
		{
			Error = FString::Printf(TEXT("这个节点放不进图 %s：事件和延迟节点只能放在事件图里，有的节点只给特定种类的蓝图用。带 graph=%s 重新 node_search，搜得到的才放得进去"), *G->GetName(), *G->GetName());
			return nullptr;
		}
		TSet<const UEdGraphNode*> Had;
		for (const UEdGraph* Each : AllGraphs(BP))
		{
			if (!Each)
			{
				continue;
			}
			for (const UEdGraphNode* N : Each->Nodes)
			{
				Had.Add(N);
			}
		}
		// Invoke 到 5.8 一直收 FVector2D（没换成 FVector2f），所以这里不走 UELinkCompat.h 的坐标宏
		UEdGraphNode* N = Found->Invoke(G, IBlueprintNodeBinder::FBindingSet(), FVector2D(0, 0));
		if (!N)
		{
			Error = TEXT("这个节点放不到这张图里");
			return nullptr;
		}
		bExisting = Had.Contains(N);
		if (!bExisting && !CheckPlaced(N, G, Error))
		{
			return nullptr;
		}
		return N;
	}

	UEdGraphNode* SpawnCall(UEdGraph* G, UFunction* F, FString& Error)
	{
		if (!CheckCallable(F, G, Error))
		{
			return nullptr;
		}
		UBlueprintFunctionNodeSpawner* Sp = UBlueprintFunctionNodeSpawner::Create(F, GetTransientPackage());
		if (Sp && Sp->NodeClass && Sp->NodeClass->GetName() == TEXT("K2Node_PromotableOperator"))
		{
			// 会自动换类型的运算符节点，引脚要连上线才有类型，这时设不了默认值。Agent 点名要的是某个类型的函数，就按它放
			Sp = UBlueprintFunctionNodeSpawner::Create(UK2Node_CallFunction::StaticClass(), F, GetTransientPackage());
		}
		if (!Sp || !Sp->NodeClass)
		{
			Error = FString::Printf(TEXT("%s 没有对应的调用节点"), *F->GetName());
			return nullptr;
		}
		if (!CheckNodeClass(Sp->NodeClass, G, Error))
		{
			return nullptr;
		}
		UEdGraphNode* N = Sp->Invoke(G, IBlueprintNodeBinder::FBindingSet(), FVector2D(0, 0));
		if (!N)
		{
			Error = FString::Printf(TEXT("%s 的调用节点放不进图 %s"), *F->GetName(), *G->GetName());
			return nullptr;
		}
		return CheckPlaced(N, G, Error) ? N : nullptr;
	}

	UEdGraph* FindStandardMacro(const FString& Name)
	{
		UBlueprint* Lib = LoadObject<UBlueprint>(nullptr, TEXT("/Engine/EditorBlueprintResources/StandardMacros.StandardMacros"));
		if (!Lib)
		{
			return nullptr;
		}
		for (UEdGraph* G : Lib->MacroGraphs)
		{
			if (G && G->GetName().Equals(Name, ESearchCase::IgnoreCase))
			{
				return G;
			}
		}
		return nullptr;
	}

	UFunction* FindFunction(UBlueprint* BP, const FString& Spec, FString& Error)
	{
		FString ClassName;
		FString FuncName = Spec;
		Spec.Split(TEXT("."), &ClassName, &FuncName, ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		if (!ClassName.IsEmpty())
		{
			UClass* C = FindClassByName(ClassName);
			// 写的是本蓝图的名字就是它自己，别的目录里有同名蓝图也不去找
			UClass* Own = BP->GeneratedClass.Get();
			if (Own && (Own->GetName() == ClassName || BP->GetName() == ClassName))
			{
				C = Own;
			}
			else if (AmbiguousClass(ClassName, C, Error))
			{
				return nullptr;
			}
			if (!C)
			{
				Error = FString::Printf(TEXT("找不到类 %s"), *ClassName);
				return nullptr;
			}
			// 写的是本蓝图自己的类名：这一批里刚加的函数只在骨架类上
			if (C == Own && BP->SkeletonGeneratedClass)
			{
				C = BP->SkeletonGeneratedClass.Get();
			}
			UFunction* F = C->FindFunctionByName(AgentPanel::SafeName(FuncName));
			if (!F)
			{
				Error = FString::Printf(TEXT("%s 上没有函数 %s（用 node_search 查准确的名字）"), *C->GetName(), *FuncName);
			}
			return F;
		}
		if (BP->SkeletonGeneratedClass)
		{
			if (UFunction* F = BP->SkeletonGeneratedClass->FindFunctionByName(AgentPanel::SafeName(FuncName)))
			{
				return F;
			}
		}
		static const TCHAR* Libs[] = { TEXT("KismetSystemLibrary"), TEXT("KismetMathLibrary"), TEXT("GameplayStatics"), TEXT("KismetStringLibrary"), TEXT("KismetArrayLibrary"), TEXT("KismetTextLibrary") };
		for (const TCHAR* LibName : Libs)
		{
			UClass* C = FindClassByName(LibName);
			if (UFunction* F = C ? C->FindFunctionByName(AgentPanel::SafeName(FuncName)) : nullptr)
			{
				return F;
			}
		}
		Error = FString::Printf(TEXT("找不到函数 %s：写成「类名.函数名」，或用 node_search 查到 spawner 再放"), *Spec);
		return nullptr;
	}
}
