// 编辑器事务和「谁改的」（2.29.0 从 AgentPanelEditorShared.cpp 拆出来）：FTx、UndoTx、动手前的检查、脏包比对，
// 以及哪些没保存的修改不是桥接做的（放弃改动、保存前要分得清，免得把用户手动改的一起丢掉）。声明在 AgentPanelEditorShared.h
#include "AgentPanelEditorShared.h"
#include "UELinkBpUndo.h"
#include "UELinkWrite.h"

#include "Editor.h"
#include "Editor/Transactor.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/TransactionObjectEvent.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

using namespace AgentPanel;

namespace AgentPanelEd
{
	/** 「谁改的」记录和 EditHooks 开着的事务，编辑器关掉就没了 */
	struct FUELinkEditTrack
	{
		/** 桥接动它之前就已经脏的包 */
		TSet<FString> OthersDirty;
		/** 包名 → 动过它、又不是桥接开的事务的 id */
		TMap<FString, TArray<FGuid>> OthersTx;
		/** EditHooks 开出去、还没结束的事务 */
		TMap<FString, TSharedPtr<FTx>> Open;
		/** 现在开着的是桥接自己的事务：引擎报「这个对象改了」时不记成别人改的 */
		bool bOurTx = false;
		/** 现在是桥接自己在撤销、重做：不是用户按的 Ctrl+Z，默认值由调用方写回 */
		bool bOurUndo = false;
		bool bInstalled = false;
	};

	static FUELinkEditTrack& UELinkEditTrack()
	{
		static FUELinkEditTrack GUELinkEditTrack;
		return GUELinkEditTrack;
	}

	static UTransactor* UELinkTransactor()
	{
		return GEditor ? ToRawPtr(GEditor->Trans) : nullptr;
	}

	/** 栈顶：下一次 Ctrl+Z 会撤的那一步 */
	static const FTransaction* UELinkTopTx()
	{
		const UTransactor* T = UELinkTransactor();
		const int32 Top = T ? T->GetQueueLength() - T->GetUndoCount() - 1 : INDEX_NONE;
		return Top >= 0 ? T->GetTransaction(Top) : nullptr;
	}

	static bool UELinkIsTx(const FTransaction* Tr, const FString& TxId)
	{
		return Tr && Tr->GetTitle().ToString().StartsWith(FString::Printf(TEXT("AgentPanel %s:"), *TxId), ESearchCase::CaseSensitive);
	}

	static bool UELinkTopIsTx(const FString& TxId)
	{
		return UELinkIsTx(UELinkTopTx(), TxId);
	}

	/** 撤栈顶那一步。桥接的撤销都走这里，监听撤销的那头才分得清是不是用户按的 */
	static bool UELinkUndoTop(bool bCanRedo)
	{
		TGuardValue<bool> Mine(UELinkEditTrack().bOurUndo, true);
		return GEditor->UndoTransaction(bCanRedo);
	}

	const TCHAR* DiscardWarning()
	{
		return TEXT("（会把这个资源里没保存的修改全部丢掉，用户自己改的也在内：先问过用户）");
	}

	// ---------- 脏包 ----------
	void NoteDirty(UObject* Obj)
	{
		if (!Obj)
		{
			return;
		}
		Obj->MarkPackageDirty();
		DirtyPackages().Add(Obj->GetOutermost()->GetName());
	}

	TSet<UPackage*> DirtyNow()
	{
		TArray<UPackage*> Content;
		FEditorFileUtils::GetDirtyContentPackages(Content);
		TArray<UPackage*> Worlds;
		FEditorFileUtils::GetDirtyWorldPackages(Worlds);
		Content.Append(Worlds);
		TSet<UPackage*> Out;
		for (UPackage* Pkg : Content)
		{
			// /Temp 下的是没存过盘的新关卡，没有文件可签出、可比对，另外列（UnsavedNewLevels）
			if (Pkg && !Pkg->GetName().StartsWith(TEXT("/Temp/")))
			{
				Out.Add(Pkg);
			}
		}
		return Out;
	}

	void TrackNewDirty(const TSet<UPackage*>& Before, TSharedPtr<FJsonObject>& Out)
	{
		TArray<TSharedPtr<FJsonValue>> Names;
		for (UPackage* Pkg : DirtyNow())
		{
			if (Pkg && !Before.Contains(Pkg))
			{
				DirtyPackages().Add(Pkg->GetName());
				Names.Add(JStr(Pkg->GetName()));
			}
		}
		if (Names.Num() && Out.IsValid())
		{
			Out->SetArrayField(TEXT("dirtied"), Names);
		}
	}

	// ---------- 动手前的检查 ----------
	bool RequireNoPIE(const TCHAR* What, FString& Error)
	{
		if (GEditor && (GEditor->PlayWorld || GEditor->IsPlaySessionRequestQueued()))
		{
			Error = FString::Printf(TEXT("正在 PIE（或者马上要开），这时%s会把运行中的世界正在用的对象换掉，编辑器可能崩：先 ue_editor action=pie_stop 停掉再来"), What);
			return false;
		}
		return true;
	}

	bool RequireNoActiveTx(FString& Error)
	{
		if (GEditor && GEditor->IsTransactionActive())
		{
			Error = TEXT("编辑器里正在拖动或编辑，松手后再试（这时改会并进用户那一步，撤不回来）");
			return false;
		}
		return true;
	}

	// ---------- 谁改的 ----------
	void RememberOthersDirty()
	{
		FUELinkEditTrack& Track = UELinkEditTrack();
		TSet<FString> Dirty;
		for (const UPackage* Pkg : DirtyNow())
		{
			Dirty.Add(Pkg->GetName());
		}
		// 已经不脏的（存了、放弃了、卸载了）不再算数
		for (auto It = Track.OthersDirty.CreateIterator(); It; ++It)
		{
			if (!Dirty.Contains(*It))
			{
				It.RemoveCurrent();
			}
		}
		for (auto It = Track.OthersTx.CreateIterator(); It; ++It)
		{
			if (!Dirty.Contains(It.Key()))
			{
				It.RemoveCurrent();
			}
		}
		for (const FString& Name : Dirty)
		{
			if (!DirtyPackages().Contains(Name))
			{
				Track.OthersDirty.Add(Name);
			}
		}
	}

	bool OthersEdited(const FString& PackageName)
	{
		const UPackage* Pkg = FindPackage(nullptr, *PackageName);
		if (!Pkg || !Pkg->IsDirty())
		{
			return false;
		}
		const FUELinkEditTrack& Track = UELinkEditTrack();
		if (Track.OthersDirty.Contains(PackageName) || !DirtyPackages().Contains(PackageName))
		{
			return true;
		}
		const TArray<FGuid>* Ids = Track.OthersTx.Find(PackageName);
		const UTransactor* T = UELinkTransactor();
		if (!Ids || !Ids->Num() || !T)
		{
			return false;
		}
		// 还在栈里、没撤掉的才算；撤掉的在重做区。栈里找不到的是太早被挤出去的，改动还在，按「有」算
		TSet<FGuid> Undone;
		const int32 Len = T->GetQueueLength();
		for (int32 i = FMath::Max(0, Len - T->GetUndoCount()); i < Len; ++i)
		{
			if (const FTransaction* Tr = T->GetTransaction(i))
			{
				Undone.Add(Tr->GetId());
			}
		}
		for (const FGuid& One : *Ids)
		{
			if (!Undone.Contains(One))
			{
				return true;
			}
		}
		return false;
	}

	void ForgetEdits(const FString& PackageName)
	{
		FUELinkEditTrack& Track = UELinkEditTrack();
		DirtyPackages().Remove(PackageName);
		Track.OthersDirty.Remove(PackageName);
		Track.OthersTx.Remove(PackageName);
	}

	/**
	 * 正在结束的这一步是面板开的：面板执行 Python 脚本时自己包一层事务，标题和 FTx 的一样以「AgentPanel 」开头。
	 * 那是 Agent 改的，记成别人改的话，用户一放弃就被拦下来
	 */
	static bool UELinkIsPanelTx(const FGuid& TxId)
	{
		const FTransaction* Tr = UELinkTopTx();
		return Tr && Tr->GetId() == TxId && Tr->GetTitle().ToString().StartsWith(TEXT("AgentPanel "), ESearchCase::CaseSensitive);
	}

	/** 一次事务结束时引擎对里面的每个对象报一次；不是桥接开的就记到它所在的包上 */
	static void UELinkOnTransacted(UObject* Obj, const FTransactionObjectEvent& Event)
	{
		FUELinkEditTrack& Track = UELinkEditTrack();
		if (!Obj || Track.bOurTx || Event.GetEventType() != ETransactionObjectEventType::Finalized)
		{
			return;
		}
		const UPackage* Pkg = Obj->GetOutermost();
		if (!Pkg || Pkg == GetTransientPackage() || Pkg->HasAnyPackageFlags(PKG_PlayInEditor) || UELinkIsPanelTx(Event.GetTransactionId()))
		{
			return;
		}
		TArray<FGuid>& Ids = Track.OthersTx.FindOrAdd(Pkg->GetName());
		Ids.AddUnique(Event.GetTransactionId());
		// 只要还有一条在就算「别人改过」，留最近的一批够判断了
		if (Ids.Num() > 200)
		{
			Ids.RemoveAt(0, Ids.Num() - 200);
		}
	}

	// ---------- 用户自己按的撤销、重做 ----------
	TMap<FString, FPanelTxState> PanelTxStates()
	{
		TMap<FString, FPanelTxState> Out;
		const UTransactor* T = UELinkTransactor();
		if (!T)
		{
			return Out;
		}
		// 标题是「AgentPanel 8 位 id: 摘要」（FTx 的构造函数）；面板执行 Python 时包的那一层没有 id
		const FString Prefix = TEXT("AgentPanel ");
		const int32 IdLen = 8;
		const int32 Len = T->GetQueueLength();
		const int32 Live = Len - T->GetUndoCount();
		for (int32 i = 0; i < Len; ++i)
		{
			const FTransaction* Tr = T->GetTransaction(i);
			const FString Title = Tr ? Tr->GetTitle().ToString() : FString();
			if (Title.Len() <= Prefix.Len() + IdLen || !Title.StartsWith(Prefix, ESearchCase::CaseSensitive) || Title[Prefix.Len() + IdLen] != TEXT(':'))
			{
				continue;
			}
			FPanelTxState& State = Out.FindOrAdd(Title.Mid(Prefix.Len(), IdLen));
			State.bApplied = State.bApplied || i < Live;
			State.bUndone = State.bUndone || i >= Live;
		}
		return Out;
	}

	bool FinishPanelTx(const FString& TxId, bool bUndone)
	{
		if (!UELinkTransactor())
		{
			return false;
		}
		// 一步最多分成几十段（一批里中途编译一次多一段）；上限只为了引擎不照办时不会一直转
		for (int32 Left = 200; Left > 0; --Left)
		{
			const FPanelTxState State = PanelTxStates().FindRef(TxId);
			if (!(bUndone ? State.bApplied : State.bUndone))
			{
				return true;
			}
			if (GEditor->IsTransactionActive())
			{
				return false;
			}
			if (bUndone)
			{
				if (!UELinkTopIsTx(TxId) || !UELinkUndoTop(true))
				{
					return false;
				}
				continue;
			}
			const UTransactor* T = UELinkTransactor();
			// 下一次 Ctrl+Y 会重做的那一步
			const int32 Next = T->GetQueueLength() - T->GetUndoCount();
			if (T->GetUndoCount() <= 0 || !UELinkIsTx(T->GetTransaction(Next), TxId))
			{
				return false;
			}
			TGuardValue<bool> Mine(UELinkEditTrack().bOurUndo, true);
			if (!GEditor->RedoTransaction())
			{
				return false;
			}
		}
		return false;
	}

	static void UELinkOnUndoRedo()
	{
		if (!UELinkEditTrack().bOurUndo)
		{
			UELinkBp::NoteUserUndo();
		}
	}

	// ---------- 事务 ----------
	FTx::FTx(const FString& Summary)
	{
		Id = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8).ToLower();
		Title = FString::Printf(TEXT("AgentPanel %s: %s"), *Id, *Summary.Left(120));
		RememberOthersDirty();
		Resume();
	}

	FTx::~FTx()
	{
		Pause();
	}

	bool FTx::Resume()
	{
		if (bOpen)
		{
			return true;
		}
		if (!UELinkTransactor() || GEditor->IsTransactionActive())
		{
			return false;
		}
		const FTransaction* Prev = UELinkTopTx();
		PrevTop = Prev ? Prev->GetId() : FGuid();
		Index = GEditor->BeginTransaction(FText::FromString(Title));
		if (Index > 0)
		{
			// 嵌进了别人开着的事务：引擎只认最外层那一个，这里的回滚和撤回都会落空，不如不开
			GEditor->EndTransaction();
			Index = INDEX_NONE;
		}
		bOpen = Index != INDEX_NONE;
		UELinkEditTrack().bOurTx = bOpen;
		if (bOpen)
		{
			bEver = true;
			const UTransactor* T = UELinkTransactor();
			const FTransaction* Mine = T->GetQueueLength() > 0 ? T->GetTransaction(T->GetQueueLength() - 1) : nullptr;
			Segment = Mine ? Mine->GetId() : FGuid();
		}
		return bOpen;
	}

	void FTx::Pause()
	{
		if (!bOpen)
		{
			return;
		}
		bOpen = false;
		// 中途重置过撤销栈（打开地图、重载资源）时引擎已经替我们结束了，再 End 会结束到别人头上
		const bool bReset = !GEditor || !GEditor->IsTransactionActive();
		if (!bReset)
		{
			GEditor->EndTransaction();
		}
		UELinkEditTrack().bOurTx = false;
		const FTransaction* Tr = UELinkTopTx();
		const FGuid Top = Tr ? Tr->GetId() : FGuid();
		if (!bReset && Segment.IsValid() && Top == Segment)
		{
			++Kept;
		}
		else if (bReset || Top != PrevTop)
		{
			// 栈顶既不是这一段、也不是原来那个：记录没了，不能当成「什么都没变」
			bLost = true;
		}
	}

	bool FTx::Finish(bool bKeep, FString& Error)
	{
		if (!bEver)
		{
			if (!bKeep)
			{
				Error = FString::Printf(TEXT("这个进程里没有编辑器事务，没法回滚：改动已经留在内存里，用「放弃改动」丢掉%s"), DiscardWarning());
				return false;
			}
			Id.Reset();
			return true;
		}
		Pause();
		if (bKeep)
		{
			if (bLost || !Kept)
			{
				Id.Reset();
			}
			return true;
		}
		bool bOk = !bLost;
		// 分段记的从最后一段往前撤；事务里什么都没记时 Kept 是 0，栈顶是用户自己的上一步，不能碰
		while (Kept > 0)
		{
			if (!UELinkTopIsTx(Id) || !UELinkUndoTop(false))
			{
				bOk = false;
				break;
			}
			--Kept;
		}
		if (!bOk)
		{
			Error = FString::Printf(TEXT("回滚没成功（撤销记录被编辑器清掉了，或它拒绝撤销）：改动可能还留在内存里，用「放弃改动」丢掉%s"), DiscardWarning());
		}
		return bOk;
	}

	bool UndoTx(const FString& TxId, FString& Error)
	{
		if (TxId.IsEmpty() || !UELinkTransactor())
		{
			Error = TEXT("这个进程里没有可撤回的事务");
			return false;
		}
		if (!RequireNoActiveTx(Error))
		{
			return false;
		}
		UELinkBp::SettleUserUndo();
		if (!UELinkTopIsTx(TxId))
		{
			// 已经撤掉的不用再撤，更不该去放弃改动
			const FPanelTxState State = PanelTxStates().FindRef(TxId);
			if (State.bUndone && !State.bApplied)
			{
				Error = TEXT("这一步已经撤掉了（用户在编辑器里按过 Ctrl+Z，或者撤回过），不用再撤");
				return false;
			}
			Error = FString::Printf(TEXT("这一步不在撤销栈顶：之后编辑器里又有别的修改（可能是用户手动改的），或者撤销记录已经没了。先撤回后面的修改，或把值改回去；都不行才用「放弃改动」整个丢掉%s"), DiscardWarning());
			return false;
		}
		int32 Done = 0;
		while (UELinkTopIsTx(TxId))
		{
			if (!UELinkUndoTop(true))
			{
				Error = TEXT("编辑器拒绝了撤销");
				if (Done > 0)
				{
					Error = FString::Printf(TEXT("只撤回了一部分：编辑器拒绝了后面的撤销。让用户在编辑器里按 Ctrl+Z 接着撤，或用「放弃改动」整个丢掉%s"), DiscardWarning());
				}
				return false;
			}
			++Done;
		}
		// 类默认值和实例上的值编译时重建过，撤销记录还原不了，另外写回去
		return UELinkBp::RestoreForUndo(TxId, Error);
	}

	// ---------- 填进 UELinkCore ----------
	void InstallEditHooks()
	{
		FUELinkEditTrack& Track = UELinkEditTrack();
		if (Track.bInstalled)
		{
			return;
		}
		Track.bInstalled = true;

		FEditHooks& Hooks = EditHooks();
		Hooks.BeginTx = [](const FString& Summary, FString& Error) -> FString
		{
			if (!RequireNoActiveTx(Error))
			{
				return FString();
			}
			const TSharedPtr<FTx> Tx = MakeShared<FTx>(Summary);
			if (!Tx->IsValid())
			{
				Error = TEXT("编辑器现在不记撤销步骤（正在模拟运行，或这个进程没有撤销栈），改了撤不回来，所以没有改：停掉模拟再试");
				return FString();
			}
			UELinkEditTrack().Open.Add(Tx->Id, Tx);
			return Tx->Id;
		};
		Hooks.EndTx = [](const FString& TxId, bool bKeep, FString& Error)
		{
			TSharedPtr<FTx> Tx;
			if (!UELinkEditTrack().Open.RemoveAndCopyValue(TxId, Tx) || !Tx.IsValid())
			{
				Error = FString::Printf(TEXT("没有开着的事务 %s"), *TxId);
				return false;
			}
			// 留着却没有撤销记录的（什么都没记下，或中途被编辑器清掉）也算没成：回了成功，调用方就会给出一个撤不回的 tx
			const bool bOk = Tx->Finish(bKeep, Error);
			return bOk && (!bKeep || !Tx->Id.IsEmpty());
		};
		Hooks.NoteDirty = [](UObject* Obj) { NoteDirty(Obj); };
		Hooks.DirtyNow = []() { return DirtyNow(); };
		Hooks.TrackNewDirty = [](const TSet<UPackage*>& Before, TSharedPtr<FJsonObject>& Out) { TrackNewDirty(Before, Out); };

		FCoreUObjectDelegates::OnObjectTransacted.AddStatic(&UELinkOnTransacted);
		// 用户在编辑器里按 Ctrl+Z 撤 bp.edit 的一步：编译重建过的默认值撤销记录管不到，另外写回去（UELinkBpUndo.cpp）
		FEditorDelegates::PostUndoRedo.AddStatic(&UELinkOnUndoRedo);
		// 用户自己按 Ctrl+S 存的也要清掉记录，不然下次手动改同一个资源会被当成面板改的。
		// 自动保存、另存一份写的是别的文件，不算保存
		UPackage::PackageSavedWithContextEvent.AddLambda([](const FString& File, UPackage* Pkg, FObjectPostSaveContext)
		{
			if (Pkg && FPackageName::IsValidLongPackageName(Pkg->GetName(), true) && FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(File), PackageFile(Pkg)))
			{
				ForgetEdits(Pkg->GetName());
			}
		});
	}
}
