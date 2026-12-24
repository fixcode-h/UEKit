#include "UELinkTableMulti.h"
#include "AgentPanelBridgeUtil.h"
#include "AgentPanelEditorShared.h"
#include "UELinkCompat.h"

#include "DataTableEditorUtils.h"
#include "Engine/DataTable.h"
#include "HAL/UnrealMemory.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"

namespace AgentPanel
{
	namespace TableMulti
	{
		/** 结果里最多列多少行：再多只给条数，回包别太长 */
		constexpr int32 MaxListed = 200;

		bool IsPattern(const FString& S)
		{
			return S.Contains(TEXT("*")) || S.Contains(TEXT("?"));
		}

		/** 一行里某一列现在的值 */
		TSharedPtr<FJsonValue> CellValue(UDataTable* DT, uint8* Row, const FString& Column, FString& Error)
		{
			FResolved R;
			if (!ResolvePath(const_cast<UScriptStruct*>(DT->GetRowStruct()), Row, DT, Column, R, Error))
			{
				return nullptr;
			}
			return ToJson(R.Prop, R.Value, 2000);
		}

		/** row 的写法挑出要改的行名：数组里每项可以是通配符；不写 row 时是全部行（再由 where 筛） */
		TArray<FName> PickRows(UDataTable* DT, const TSharedPtr<FJsonObject>& A)
		{
			TArray<FString> Wanted;
			const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
			if (A->TryGetArrayField(TEXT("row"), Arr) && Arr)
			{
				for (const TSharedPtr<FJsonValue>& V : *Arr)
				{
					FString S;
					if (V.IsValid() && V->TryGetString(S) && !S.IsEmpty())
					{
						Wanted.Add(S);
					}
				}
			}
			else
			{
				const FString One = Str(A, TEXT("row"));
				Wanted.Add(One.IsEmpty() ? FString(TEXT("*")) : One);
			}
			TArray<FName> Rows;
			for (const FName& Name : DT->GetRowNames())
			{
				const FString S = Name.ToString();
				for (const FString& W : Wanted)
				{
					if (IsPattern(W) ? S.MatchesWildcard(W, ESearchCase::IgnoreCase) : S.Equals(W, ESearchCase::IgnoreCase))
					{
						Rows.Add(Name);
						break;
					}
				}
			}
			return Rows;
		}

		/** 一格的临时副本：先在这里转换，成了再整个拷回表里。从现在的值拷起，只给结构体里几个字段时别的字段不变 */
		class FScratchCell
		{
		public:
			FScratchCell(FProperty* InProp, const void* Current)
				: Prop(InProp)
				, Memory(FMemory::Malloc(static_cast<SIZE_T>(FMath::Max<int32>(1, InProp->GetSize())), static_cast<uint32>(InProp->GetMinAlignment())))
			{
				Prop->InitializeValue(Memory);
				Prop->CopyCompleteValue(Memory, Current);
			}
			~FScratchCell()
			{
				Prop->DestroyValue(Memory);
				FMemory::Free(Memory);
			}
			FScratchCell(const FScratchCell&) = delete;
			FScratchCell& operator=(const FScratchCell&) = delete;

			FProperty* const Prop;
			void* const Memory;
		};

		/** 行名参数：太长的做成 FName 会直接断言 */
		bool ReadRowName(const TSharedPtr<FJsonObject>& A, const TCHAR* Key, FName& Out, FString& Error)
		{
			const FString Text = Str(A, Key);
			if (Text.IsEmpty() || Text.Len() > 500)
			{
				Error = FString::Printf(TEXT("没有给 %s（行名），或者太长了"), Key);
				return false;
			}
			Out = FName(*Text);
			return true;
		}

		/** 定位一格 */
		bool ResolveCell(UDataTable* DT, const FName& RowName, const FString& Column, FResolved& R, FString& Error)
		{
			UScriptStruct* RowStruct = const_cast<UScriptStruct*>(DT->GetRowStruct());
			uint8* Row = RowStruct ? DT->FindRowUnchecked(RowName) : nullptr;
			if (!Row)
			{
				Error = RowStruct ? FString::Printf(TEXT("%s 里没有行 %s"), *DT->GetName(), *RowName.ToString()) : FString::Printf(TEXT("%s 的行结构没加载出来，改不了"), *DT->GetName());
				return false;
			}
			if (!ResolvePath(RowStruct, Row, DT, Column, R, Error))
			{
				return false;
			}
			// 列名路径穿过引用会落到别的资源上：那边不会标脏、也撤不回来
			if (R.Owner && R.Owner->GetOutermost() != DT->GetOutermost())
			{
				Error = FString::Printf(TEXT("%s 穿过引用改到了另一个资源 %s，没有改：直接用 ue_set 改那个资源"), *Column, *R.Owner->GetPathName());
				return false;
			}
			return true;
		}

		/** 两格一样不一样（C++ 定长数组逐项比，Identical 一次只比一项） */
		bool SameCell(const FProperty* Prop, const void* A, const void* B)
		{
			const int32 Step = Prop->GetSize() / FMath::Max(1, Prop->ArrayDim);
			for (int32 i = 0; i < Prop->ArrayDim; ++i)
			{
				if (!Prop->Identical(static_cast<const uint8*>(A) + i * Step, static_cast<const uint8*>(B) + i * Step, PPF_None))
				{
					return false;
				}
			}
			return true;
		}

		/** 把算好的一格写回表里；改的是表里内嵌的子对象时，那个对象也要记进撤销 */
		void WriteCell(UDataTable* DT, const FName& RowName, const FResolved& R, const FScratchCell& Cell)
		{
			if (R.Owner && R.Owner != DT)
			{
				R.Owner->Modify();
			}
			R.Prop->CopyCompleteValue(R.Value, Cell.Memory);
			DT->HandleDataTableChanged(RowName);
		}
	}

	bool IsMultiRowSet(const TSharedPtr<FJsonObject>& A)
	{
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		return A->TryGetArrayField(TEXT("row"), Arr) || TableMulti::IsPattern(Str(A, TEXT("row"))) || A->HasField(TEXT("where"));
	}

	bool SetTableRows(UDataTable* DT, const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		using namespace TableMulti;
		const FString Column = Str(A, TEXT("column"));
		// where：{列: 值}，这一行这些列现在的值都对得上才改
		const TSharedPtr<FJsonObject>* Where = nullptr;
		const bool bWhere = A->TryGetObjectField(TEXT("where"), Where) && Where && Where->IsValid();
		const TSharedPtr<FJsonValue> WhereField = A->TryGetField(TEXT("where"));
		if (!bWhere && WhereField.IsValid() && !WhereField->IsNull())
		{
			// 写错了不能当没给：没给 where 就是全都改
			Error = TEXT("where 要写成 {列名: 值}，没有改");
			return false;
		}
		TArray<FName> Rows;
		for (const FName& Name : PickRows(DT, A))
		{
			uint8* Row = DT->FindRowUnchecked(Name);
			if (!Row)
			{
				continue;
			}
			bool bMatch = true;
			if (bWhere)
			{
				for (const auto& Pair : (*Where)->Values)
				{
					FString CellError;
					const TSharedPtr<FJsonValue> Now = CellValue(DT, Row, UELINK_JSON_KEY(Pair.Key), CellError);
					if (!Now.IsValid())
					{
						Error = FString::Printf(TEXT("where 里的列 %s 不对：%s"), *UELINK_JSON_KEY(Pair.Key), *CellError);
						return false;
					}
					if (!SameJsonValue(Now, Pair.Value))
					{
						bMatch = false;
						break;
					}
				}
			}
			if (bMatch)
			{
				Rows.Add(Name);
			}
		}
		if (Rows.Num() == 0)
		{
			Error = FString::Printf(TEXT("%s 里没有对得上 row / where 的行"), *DT->GetName());
			return false;
		}

		// 先把每一行都算好，有一行转换不了就整批不动
		const bool bDryRun = Bool(A, TEXT("dryRun"), false);
		// 只写值真的变了的行：一样的不写，全都一样就不标脏（不然白白多出一个要签出、要保存的表）
		TArray<FName> ToWrite;
		TArray<TUniquePtr<FScratchCell>> Cells;
		TArray<TSharedPtr<FJsonValue>> Listed;
		for (const FName& Name : Rows)
		{
			FResolved R;
			if (!ResolveCell(DT, Name, Column, R, Error))
			{
				return false;
			}
			TUniquePtr<FScratchCell> Cell = MakeUnique<FScratchCell>(R.Prop, R.Value);
			if (!FromJson(R.Prop, Cell->Memory, A->TryGetField(TEXT("value")), Error))
			{
				Error = FString::Printf(TEXT("行 %s：%s"), *Name.ToString(), *Error);
				return false;
			}
			if (Listed.Num() < MaxListed)
			{
				const TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
				O->SetStringField(TEXT("row"), Name.ToString());
				O->SetField(TEXT("prev"), ToJson(R.Prop, R.Value, 2000));
				O->SetField(TEXT("value"), ToJson(R.Prop, Cell->Memory, 2000));
				Listed.Add(MakeShared<FJsonValueObject>(O));
			}
			if (!SameCell(R.Prop, R.Value, Cell->Memory))
			{
				ToWrite.Add(Name);
				Cells.Add(MoveTemp(Cell));
			}
		}
		if (ToWrite.Num() == 0)
		{
			Out->SetBoolField(TEXT("unchanged"), true);
		}
		if (!bDryRun && ToWrite.Num())
		{
			if (!AgentPanelEd::RequireNoActiveTx(Error))
			{
				return false;
			}
			AgentPanelEd::FTx Tx(FString::Printf(TEXT("%s %d 行.%s"), *DT->GetName(), ToWrite.Num(), *Column));
			DT->Modify();
			FDataTableEditorUtils::BroadcastPreChange(DT, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
			bool bOk = true;
			for (int32 i = 0; i < ToWrite.Num() && bOk; ++i)
			{
				// 每行重新定位：前一行的变更通知会跑项目代码，不能假定地址没变
				FResolved R;
				bOk = ResolveCell(DT, ToWrite[i], Column, R, Error) && R.Prop == Cells[i]->Prop;
				if (bOk)
				{
					WriteCell(DT, ToWrite[i], R, *Cells[i]);
				}
			}
			FDataTableEditorUtils::BroadcastPostChange(DT, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
			FString TxError;
			const bool bTx = Tx.IsValid();
			const bool bFinished = Tx.Finish(bOk, TxError);
			if (!bOk)
			{
				// 没撤干净时不能说撤掉了，改过的那几行还在：记下来，保存和放弃改动时才找得到它
				if (!bFinished)
				{
					AgentPanelEd::NoteDirty(DT);
				}
				Error = bFinished ? TEXT("改到一半表的内容变了，已经撤掉：") + Error : TEXT("改到一半表的内容变了：") + Error + TEXT("。") + TxError;
				return false;
			}
			AgentPanelEd::NoteDirty(DT);
			if (bTx && bFinished && !Tx.Id.IsEmpty())
			{
				Out->SetStringField(TEXT("tx"), Tx.Id);
			}
		}
		if (bDryRun)
		{
			Out->SetBoolField(TEXT("dryRun"), true);
		}
		Out->SetNumberField(TEXT("count"), Rows.Num());
		Out->SetArrayField(TEXT("rows"), Listed);
		return true;
	}

	bool SetTableCell(UDataTable* DT, const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		using namespace TableMulti;
		const FString Column = Str(A, TEXT("column"));
		FName RowName;
		FResolved R;
		if (!ReadRowName(A, TEXT("row"), RowName, Error) || !ResolveCell(DT, RowName, Column, R, Error))
		{
			return false;
		}
		Out->SetField(TEXT("prev"), ToJson(R.Prop, R.Value, 0));
		const FScratchCell Cell(R.Prop, R.Value);
		if (!FromJson(R.Prop, Cell.Memory, A->TryGetField(TEXT("value")), Error))
		{
			return false;
		}
		Out->SetField(TEXT("value"), ToJson(R.Prop, Cell.Memory, 0));
		const bool bDryRun = Bool(A, TEXT("dryRun"), false);
		const bool bSame = SameCell(R.Prop, R.Value, Cell.Memory);
		if (bDryRun || bSame)
		{
			if (bDryRun)
			{
				Out->SetBoolField(TEXT("dryRun"), true);
			}
			if (bSame)
			{
				// 和现在一样：不写、不标脏，批量回滚也据此跳过它
				Out->SetBoolField(TEXT("unchanged"), true);
			}
			return true;
		}
		if (!AgentPanelEd::RequireNoActiveTx(Error))
		{
			return false;
		}
		// 包进编辑器事务：编辑器里 Ctrl+Z 能撤，ue_undo 按 tx 撤同一步
		AgentPanelEd::FTx Tx(FString::Printf(TEXT("%s %s.%s"), *DT->GetName(), *RowName.ToString(), *Column));
		DT->Modify();
		FDataTableEditorUtils::BroadcastPreChange(DT, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
		WriteCell(DT, RowName, R, Cell);
		FDataTableEditorUtils::BroadcastPostChange(DT, FDataTableEditorUtils::EDataTableChangeInfo::RowData);
		AgentPanelEd::NoteDirty(DT);
		FString TxError;
		// 撤销记录没留下来时 Id 会变空：不回一个撤不回的 tx
		if (Tx.IsValid() && Tx.Finish(true, TxError) && !Tx.Id.IsEmpty())
		{
			Out->SetStringField(TEXT("tx"), Tx.Id);
		}
		return true;
	}

	bool EditTableRows(UDataTable* DT, const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		using namespace TableMulti;
		const FString Action = Str(A, TEXT("action"));
		const bool bAdd = Action == TEXT("add");
		const bool bRemove = Action == TEXT("remove");
		const bool bDuplicate = Action == TEXT("duplicate");
		const bool bRename = Action == TEXT("rename");
		if (!bAdd && !bRemove && !bDuplicate && !bRename)
		{
			Error = TEXT("action 只能是 add / remove / duplicate / rename");
			return false;
		}
		// 运行中的代码可能拿着行指针（FindRow 回的就是表里那块内存），删行、改名后它指向的内存已经释放；增行也会让正在遍历的代码出错。
		// 只改值（datatable.set）是原地写，不拦。演练也拦：演练说行、真做又不行更费事
		if (!AgentPanelEd::RequireNoPIE(TEXT("给 DataTable 增删行、改行名"), Error))
		{
			return false;
		}
		const bool bNeedTo = bDuplicate || bRename;
		FName Row;
		FName To;
		if (!ReadRowName(A, TEXT("row"), Row, Error) || (bNeedTo && !ReadRowName(A, TEXT("to"), To, Error)))
		{
			return false;
		}
		// 引擎只回「没成功」，先查清楚是哪种情况
		if (!DT->GetRowStruct())
		{
			Error = FString::Printf(TEXT("%s 的行结构没加载出来，改不了"), *DT->GetName());
			return false;
		}
		const FName Target = bNeedTo ? To : Row;
		if (!bAdd && !DT->GetRowMap().Contains(Row))
		{
			Error = FString::Printf(TEXT("%s 里没有行 %s"), *DT->GetName(), *Row.ToString());
			return false;
		}
		if (!bRemove && DT->GetRowMap().Contains(Target))
		{
			Error = FString::Printf(TEXT("%s 里已经有行 %s"), *DT->GetName(), *Target.ToString());
			return false;
		}
		if (Bool(A, TEXT("dryRun"), false))
		{
			Out->SetBoolField(TEXT("dryRun"), true);
			return true;
		}
		if (!AgentPanelEd::RequireNoActiveTx(Error))
		{
			return false;
		}
		AgentPanelEd::FTx Tx(FString::Printf(TEXT("%s %s %s"), *DT->GetName(), *Action, *Row.ToString()));
		const bool bTx = Tx.IsValid();
		bool bOk = false;
		if (bAdd)
		{
			bOk = FDataTableEditorUtils::AddRow(DT, Row) != nullptr;
		}
		else if (bRemove)
		{
			bOk = FDataTableEditorUtils::RemoveRow(DT, Row);
		}
		else if (bDuplicate)
		{
			bOk = FDataTableEditorUtils::DuplicateRow(DT, Row, To) != nullptr;
		}
		else
		{
			bOk = FDataTableEditorUtils::RenameRow(DT, Row, To);
		}
		FString TxError;
		const bool bFinished = Tx.Finish(bOk || !bTx, TxError);
		if (!bOk)
		{
			Error = FString::Printf(TEXT("%s 行 %s 没成功，引擎没说原因"), *Action, *Row.ToString()) + (bFinished ? FString() : TEXT("。") + TxError);
			return false;
		}
		AgentPanelEd::NoteDirty(DT);
		if (bTx && bFinished && !Tx.Id.IsEmpty())
		{
			Out->SetStringField(TEXT("tx"), Tx.Id);
		}
		return true;
	}
}
