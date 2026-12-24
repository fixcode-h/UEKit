// 见 UELinkBpUndo.h
#include "UELinkBpUndo.h"
#include "AgentPanelEditorShared.h"

#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "Engine/Blueprint.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Package.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/Notifications/SNotificationList.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

DEFINE_LOG_CATEGORY_STATIC(LogUELinkBpUndo, Log, All);

namespace UELinkBp
{
	struct FUELinkBpStep
	{
		FString Tx;
		TWeakObjectPtr<UBlueprint> BP;
		/** 动手前的值：撤掉以后写回去 */
		FDefaultsKept Before;
		/** 改完的值：又重做时写回去 */
		FDefaultsKept After;
		/** 默认值现在是撤掉以后的样子 */
		bool bUndone = false;
		/** 按撤销栈应该是什么样子；和 bUndone 不一样就是还没补 */
		bool bWant = false;
	};

	struct FUELinkBpSteps
	{
		/** 从早到晚 */
		TArray<FUELinkBpStep> Steps;
		/** 用户撤销或重做过，还没补 */
		bool bQueued = false;
		FTSTicker::FDelegateHandle Tick;
	};

	static FUELinkBpSteps& UELinkBpSteps()
	{
		static FUELinkBpSteps GUELinkBpSteps;
		return GUELinkBpSteps;
	}

	static FUELinkBpStep* UELinkFindStep(const FString& TxId)
	{
		return UELinkBpSteps().Steps.FindByPredicate([&TxId](const FUELinkBpStep& One) { return One.Tx == TxId; });
	}

	void KeepForUndo(const FString& TxId, UBlueprint* BP, const FDefaultsKept& Kept)
	{
		if (TxId.IsEmpty() || !BP)
		{
			return;
		}
		TArray<FUELinkBpStep>& All = UELinkBpSteps().Steps;
		if (All.Num() >= 50)
		{
			All.RemoveAt(0);
		}
		// 没动默认值的也留：用户撤掉以后要重新编译，生成的类才跟着回去
		FUELinkBpStep One;
		One.Tx = TxId;
		One.BP = BP;
		One.Before = Kept;
		One.After = Kept.After(BP);
		All.Add(One);
	}

	bool RestoreForUndo(const FString& TxId, FString& Error)
	{
		FUELinkBpStep* Found = UELinkFindStep(TxId);
		if (!Found)
		{
			return true;
		}
		// 记录不删：用户还能按 Ctrl+Y 重做，之后又撤
		Found->bUndone = true;
		Found->bWant = true;
		// 编译中途别的代码可能动到这份列表，先抄出来
		const FDefaultsKept Kept = Found->Before;
		UBlueprint* BP = Found->BP.Get();
		if (!BP)
		{
			return true;
		}
		if (Kept.NeedsCompile())
		{
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
			CompileQuiet(BP);
		}
		const TArray<FString> Stuck = Kept.Restore(BP);
		if (!Stuck.Num())
		{
			return true;
		}
		Error = FString::Printf(TEXT("蓝图已经撤回，但这些默认值没能回到原样：%s。用 set_default 改回来，或用「放弃改动」整个丢掉%s"), *FString::Join(Stuck, TEXT("、")), DiscardWarning());
		return false;
	}

	// ---------- 用户自己按的 ----------
	/** 用户是在编辑器里按的，没有调用方能收到返回值，只能在编辑器里说 */
	static void UELinkTellUser(const FString& Text)
	{
		UE_LOG(LogUELinkBpUndo, Warning, TEXT("UELink：%s"), *Text);
		if (GIsRunningUnattendedScript || IsRunningCommandlet())
		{
			return;
		}
		FNotificationInfo Info(FText::FromString(Text));
		Info.ExpireDuration = 12.f;
		FSlateNotificationManager::Get().AddNotification(Info);
	}

	/** 把一批换到撤掉（bUndone）或重做以后的样子：撤销栈里剩下的几段补完、重新编译、默认值写回去 */
	static void UELinkSwitchStep(const FString& TxId, bool bUndone)
	{
		FUELinkBpStep* Found = UELinkFindStep(TxId);
		if (!Found)
		{
			return;
		}
		Found->bUndone = bUndone;
		Found->bWant = bUndone;
		const FDefaultsKept Kept = bUndone ? Found->Before : Found->After;
		UBlueprint* BP = Found->BP.Get();
		if (!BP)
		{
			return;
		}
		const TCHAR* What = bUndone ? TEXT("撤销") : TEXT("重做");
		if (!FinishPanelTx(TxId, bUndone))
		{
			// 记回原来的样子：用户接着按时还会走到这里，全部做完再写默认值
			Found->bUndone = !bUndone;
			Found->bWant = !bUndone;
			UELinkTellUser(FString::Printf(TEXT("%s 的这一步修改是分几段记的，只%s了一部分，蓝图现在停在半截：接着按 %s 直到这一步完全%s"), *BP->GetName(), What, bUndone ? TEXT("Ctrl+Z") : TEXT("Ctrl+Y"), What));
			return;
		}
		UPackage* Pkg = BP->GetOutermost();
		// 撤掉以后引擎把包标回了「没改过」，而且这中间没有存过盘：内容就是磁盘上的，重新编译弄出来的脏标记要去掉
		const bool bClean = bUndone && !Pkg->IsDirty() && DirtyPackages().Contains(Pkg->GetName());
		RememberOthersDirty();
		const TSet<UPackage*> DirtyBefore = DirtyNow();
		TArray<FString> Stuck;
		{
			TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
			CompileQuiet(BP);
			Stuck = Kept.Restore(BP);
		}
		if (bClean && !Stuck.Num())
		{
			Pkg->SetDirtyFlag(false);
		}
		else
		{
			NoteDirty(BP);
		}
		TSharedPtr<FJsonObject> NoReply;
		TrackNewDirty(DirtyBefore, NoReply);
		if (Stuck.Num())
		{
			UELinkTellUser(FString::Printf(TEXT("%s 的修改已经%s，但这些默认值没能跟着回去，请在细节面板里核对：%s"), *BP->GetName(), What, *FString::Join(Stuck, TEXT("、"))));
		}
	}

	/** 对照撤销栈：哪几批现在应该是撤掉的样子。不在栈里的（被挤出去，或撤掉以后又被新的修改冲掉）保持上次的判断 */
	static void UELinkScanSteps()
	{
		const TMap<FString, FPanelTxState> Now = PanelTxStates();
		for (FUELinkBpStep& One : UELinkBpSteps().Steps)
		{
			if (const FPanelTxState* State = Now.Find(One.Tx))
			{
				// 只动了一段的按这次动的方向算：原来生效的撤了一段就是要撤，原来撤掉的重做了一段就是要重做
				One.bWant = One.bUndone ? !State->bApplied : State->bUndone;
			}
		}
	}

	/** 返回 false 就不再叫 */
	static bool UELinkBpUndoTick(float)
	{
		SettleUserUndo();
		return UELinkBpSteps().bQueued;
	}

	void SettleUserUndo()
	{
		FString Ignored;
		if (!UELinkBpSteps().bQueued || !RequireNoPIE(TEXT("编译蓝图"), Ignored) || !RequireNoActiveTx(Ignored))
		{
			return;
		}
		UELinkBpSteps().bQueued = false;
		UELinkScanSteps();
		TArray<FString> Undo;
		TArray<FString> Redo;
		for (const FUELinkBpStep& One : UELinkBpSteps().Steps)
		{
			if (One.bWant != One.bUndone)
			{
				(One.bWant ? Undo : Redo).Add(One.Tx);
			}
		}
		// 一次撤了好几步（撤销历史窗口里跳着点）：撤从最后一步往前，重做从最早一步往后，和引擎的顺序一样
		for (int32 i = Undo.Num() - 1; i >= 0; --i)
		{
			UELinkSwitchStep(Undo[i], true);
		}
		for (const FString& TxId : Redo)
		{
			UELinkSwitchStep(TxId, false);
		}
	}

	void NoteUserUndo()
	{
		FUELinkBpSteps& All = UELinkBpSteps();
		if (!All.Steps.Num())
		{
			return;
		}
		UELinkScanSteps();
		// 先去掉上一次排的：它可能已经被 SettleUserUndo 提前做掉、还没来得及自己停
		FTSTicker::GetCoreTicker().RemoveTicker(All.Tick);
		All.bQueued = true;
		All.Tick = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&UELinkBpUndoTick), 0.1f);
	}
}
