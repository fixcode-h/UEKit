// 批量（2.14.0，协议文档「批量」一节）：
//   <操作> {paths: [...] | items: [{path, vars?, ...这一项的参数}], ...其余参数, dryRun?, onError?: "rollback"|"keep", compile?: "end"}
//   job.batch {op, 同上}
// 同一组参数套用到每个资源，展开成一个作业（UELinkJobOps.cpp）逐个执行，回作业号；客户端用 job.wait 等、job.get 看汇总。
// 写操作（登记时 bWrite）且操作认 dryRun 时分两段：先每个资源演练一遍，有一个失败（包括演练结果里 blocked 为真）就整批不改；全部通过再真改。
// 真改或最后统一编译时有失败：onError=rollback（默认）把这批里已经改好的按倒序撤回（tx 交给 asset.undo，没有 tx 的用 prev 把值设回去），keep 保留成功的。
// 撤不回来的（删除、改名这类没有撤销信息的，或者撤回时报错的）单独数进 cannotRollback，不算「已撤回」。
// 什么都没改的（值本来就一样、where 对不上）单独数进 unchanged，compile="end" 时也不编译它。
// 为什么不包成一个跨资源的大事务：几十上百个蓝图的编译装进一个事务，撤销缓冲容易爆，编辑器 Ctrl+Z 也会一下撤掉整批。
// 字符串参数里的 {name}（资源名）、{path}、{dir}、{vars.键}（这一项 vars 里的值）逐个替换；整个字符串就是 {vars.键} 时原样换成那个值（数字、对象都行）。
#include "UELinkBatch.h"
#include "UELinkJobOps.h"
#include "AgentPanelBridgeUtil.h"
#include "UELinkCompat.h"

namespace AgentPanel
{
	namespace JobOps
	{
		/** 批量作业的状态：每个资源在各阶段是哪一步（步骤下标，没有是 INDEX_NONE） */
		struct FBatchJob
		{
			FString Op;
			FAgentPanelBatchInfo Info;
			TArray<FString> Paths;
			TArray<int32> DryStep;
			TArray<int32> ApplyStep;
			TArray<int32> CompileStep;
			TArray<int32> UndoStep;
			/** 演练阶段的最后一步；没有演练阶段是 INDEX_NONE */
			int32 LastDry = INDEX_NONE;
			bool bRollback = true;
			bool bDryFailed = false;
			/** 演练有失败，整批没改 */
			bool bAborted = false;
			/** 真改有失败，已经开始回滚 */
			bool bRolledBack = false;
		};

		namespace Batch
		{
			const FString PhaseDry = TEXT("dryRun");
			const FString PhaseApply = TEXT("apply");
			const FString PhaseRun = TEXT("run");
			const FString PhaseCompile = TEXT("compile");
			const FString PhaseUndo = TEXT("undo");

			/** 演练说「现在做不成」（要删的还被引用、引用方有没保存的改动）：单个演练靠它列清单，所以 ok 是 true，批量里当失败 */
			bool DryBlocked(const FStep& St)
			{
				return St.bOk && St.Phase == PhaseDry && St.Result.IsValid() && Bool(St.Result, TEXT("blocked"), false);
			}

			/** 一步算不算失败：操作报错、演练被挡住，或者蓝图编译出错（bp.edit 改成功了但编不过，留着也是坏的） */
			bool StepFailed(const FStep& St)
			{
				if (!St.bDone)
				{
					return false;
				}
				if (!St.bOk || DryBlocked(St))
				{
					return true;
				}
				const TSharedPtr<FJsonObject>* Compile = nullptr;
				if (St.Result.IsValid() && St.Result->TryGetObjectField(TEXT("compile"), Compile) && Compile && Compile->IsValid())
				{
					return Str(*Compile, TEXT("status")) == TEXT("error");
				}
				return false;
			}

			/** 结果里的一个名字列表：「A、B、C 等 7 个」，没有就是空 */
			FString NamesIn(const TSharedPtr<FJsonObject>& Result, const TCHAR* Key)
			{
				const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
				if (!Result.IsValid() || !Result->TryGetArrayField(Key, Arr) || !Arr || Arr->Num() == 0)
				{
					return FString();
				}
				TArray<FString> Shown;
				for (const TSharedPtr<FJsonValue>& V : *Arr)
				{
					FString One;
					if (Shown.Num() < 3 && V.IsValid() && V->TryGetString(One))
					{
						Shown.Add(One);
					}
				}
				const FString Text = FString::Join(Shown, TEXT("、"));
				return Arr->Num() > Shown.Num() ? FString::Printf(TEXT("%s 等 %d 个"), *Text, Arr->Num()) : Text;
			}

			/** 演练被挡住的原因：按操作回的字段写（asset.delete 的引用方，asset.rename 的没保存 / 编不过的引用方） */
			FString BlockedWhy(const TSharedPtr<FJsonObject>& Result)
			{
				TArray<FString> Parts;
				const FString Unsaved = NamesIn(Result, TEXT("dirtyReferencers"));
				if (!Unsaved.IsEmpty())
				{
					Parts.Add(FString::Printf(TEXT("引用它的 %s 有没保存的改动，先保存或放弃"), *Unsaved));
				}
				const FString Broken = NamesIn(Result, TEXT("brokenReferencers"));
				if (!Broken.IsEmpty())
				{
					Parts.Add(FString::Printf(TEXT("引用它的蓝图 %s 编译不过，先修好"), *Broken));
				}
				if (Bool(Result, TEXT("brokenSelf"), false))
				{
					Parts.Add(TEXT("它自己编译不过、改动还没保存，先修好或放弃它的改动"));
				}
				const FString Refs = NamesIn(Result, TEXT("referencers"));
				if (Parts.Num() == 0 && !Refs.IsEmpty())
				{
					Parts.Add(FString::Printf(TEXT("还被引用：%s。先改掉引用，或确认后带 force=true"), *Refs));
				}
				return Parts.Num() ? FString::Join(Parts, TEXT("；")) : FString(TEXT("演练说现在做不成（blocked），原因看 report 里这一步的 result"));
			}

			FString StepError(const FStep& St)
			{
				if (!St.bOk)
				{
					return St.Error;
				}
				if (DryBlocked(St))
				{
					return BlockedWhy(St.Result);
				}
				const TSharedPtr<FJsonObject>* Compile = nullptr;
				if (St.Result.IsValid() && St.Result->TryGetObjectField(TEXT("compile"), Compile) && Compile && Compile->IsValid())
				{
					return FString::Printf(TEXT("编译出错（%d 个错误），详情见 report 里这一步的 compile"), Int(*Compile, TEXT("errors"), 0));
				}
				return FString();
			}

			/** 资源名：/Game/A/BP_X.BP_X → BP_X */
			FString AssetName(const FString& Path)
			{
				FString Name = Path;
				int32 Slash = INDEX_NONE;
				if (Name.FindLastChar(TEXT('/'), Slash))
				{
					Name.RightChopInline(Slash + 1);
				}
				int32 Dot = INDEX_NONE;
				if (Name.FindChar(TEXT('.'), Dot))
				{
					Name.LeftInline(Dot);
				}
				return Name;
			}

			struct FVarsCtx
			{
				FString Path;
				FString Name;
				FString Dir;
				TSharedPtr<FJsonObject> Vars;
			};

			/** 字符串里的占位符；整个字符串就是 {vars.键} 时返回那个值本身 */
			TSharedPtr<FJsonValue> SubstituteString(const FString& S, const FVarsCtx& Ctx)
			{
				if (!S.Contains(TEXT("{")))
				{
					return MakeShared<FJsonValueString>(S);
				}
				if (S.StartsWith(TEXT("{vars.")) && S.EndsWith(TEXT("}")) && Ctx.Vars.IsValid())
				{
					const FString Key = S.Mid(6, S.Len() - 7);
					if (!Key.Contains(TEXT("}")))
					{
						if (const TSharedPtr<FJsonValue> V = Ctx.Vars->TryGetField(Key))
						{
							return V;
						}
					}
				}
				FString Out = S.Replace(TEXT("{name}"), *Ctx.Name).Replace(TEXT("{path}"), *Ctx.Path).Replace(TEXT("{dir}"), *Ctx.Dir);
				if (Ctx.Vars.IsValid())
				{
					for (const auto& Pair : Ctx.Vars->Values)
					{
						const FString Token = FString::Printf(TEXT("{vars.%s}"), *UELINK_JSON_KEY(Pair.Key));
						if (!Out.Contains(Token) || !Pair.Value.IsValid())
						{
							continue;
						}
						FString Text;
						if (!Pair.Value->TryGetString(Text))
						{
							double Num = 0;
							bool B = false;
							if (Pair.Value->TryGetNumber(Num))
							{
								Text = FString::SanitizeFloat(Num);
							}
							else if (Pair.Value->TryGetBool(B))
							{
								Text = B ? TEXT("true") : TEXT("false");
							}
						}
						Out = Out.Replace(*Token, *Text);
					}
				}
				return MakeShared<FJsonValueString>(Out);
			}

			/** 深拷贝一个值，顺带替换字符串里的占位符（每个资源一份参数，不能共用同一个对象） */
			TSharedPtr<FJsonValue> Substitute(const TSharedPtr<FJsonValue>& V, const FVarsCtx& Ctx)
			{
				if (!V.IsValid())
				{
					return MakeShared<FJsonValueNull>();
				}
				switch (V->Type)
				{
				case EJson::String:
					return SubstituteString(V->AsString(), Ctx);
				case EJson::Array:
				{
					TArray<TSharedPtr<FJsonValue>> Arr;
					for (const TSharedPtr<FJsonValue>& E : V->AsArray())
					{
						Arr.Add(Substitute(E, Ctx));
					}
					return MakeShared<FJsonValueArray>(Arr);
				}
				case EJson::Object:
				{
					const TSharedPtr<FJsonObject> Src = V->AsObject();
					const TSharedPtr<FJsonObject> Dst = MakeShared<FJsonObject>();
					if (Src.IsValid())
					{
						for (const auto& Pair : Src->Values)
						{
							Dst->SetField(UELINK_JSON_KEY(Pair.Key), Substitute(Pair.Value, Ctx));
						}
					}
					return MakeShared<FJsonValueObject>(Dst);
				}
				default:
					return V;
				}
			}

			/** 批量自己的参数，不传给每一步 */
			bool IsBatchKey(const FString& Key)
			{
				return Key == TEXT("paths") || Key == TEXT("items") || Key == TEXT("onError") || Key == TEXT("title") || Key == TEXT("op") || Key == TEXT("dryRun") || Key == TEXT("dryRunFirst") || Key == TEXT("batchPaths");
			}

			struct FItem
			{
				FString Path;
				TSharedPtr<FJsonObject> Own;
			};

			bool ParseItems(const TSharedPtr<FJsonObject>& A, bool bRepeatPaths, TArray<FItem>& Items, FString& Error)
			{
				const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
				const bool bPaths = A->TryGetArrayField(TEXT("paths"), Arr) && Arr;
				if (!bPaths && !(A->TryGetArrayField(TEXT("items"), Arr) && Arr))
				{
					Error = TEXT("批量要给 paths（路径数组）或 items（[{path, ...这一项的参数}]）");
					return false;
				}
				// 2.15：不再限个数（用户 2026-11-19 定）：作业每帧做一点，个数多只是慢，客户端用 select 选一大批时不用自己切
				if (Arr->Num() == 0)
				{
					Error = TEXT("paths / items 是空的");
					return false;
				}
				TSet<FString> Seen;
				for (int32 i = 0; i < Arr->Num(); ++i)
				{
					const TSharedPtr<FJsonValue>& V = (*Arr)[i];
					FItem It;
					const TSharedPtr<FJsonObject>* Obj = nullptr;
					if (bPaths)
					{
						if (!V.IsValid() || !V->TryGetString(It.Path))
						{
							Error = FString::Printf(TEXT("paths 第 %d 项不是字符串"), i + 1);
							return false;
						}
					}
					else if (V.IsValid() && V->TryGetObject(Obj) && Obj && Obj->IsValid())
					{
						It.Own = *Obj;
						It.Path = Str(It.Own, TEXT("path"));
						// 写在某一项里的话，真改那一步也会带着它变成演练，回来却算「改好了」
						if (It.Own->HasField(TEXT("dryRun")))
						{
							Error = FString::Printf(TEXT("items 第 %d 项里写了 dryRun：演练是整批的，写在最外层"), i + 1);
							return false;
						}
					}
					It.Path.TrimStartAndEndInline();
					if (It.Path.IsEmpty())
					{
						Error = FString::Printf(TEXT("第 %d 项没有 path"), i + 1);
						return false;
					}
					// 同一个资源出现两次：第二次改的是第一次的结果，回滚顺序也会乱，直接拒绝
					if (!bRepeatPaths && Seen.Contains(It.Path))
					{
						Error = FString::Printf(TEXT("%s 出现了两次：同一个资源在一批里只能出现一次"), *It.Path);
						return false;
					}
					Seen.Add(It.Path);
					Items.Add(It);
				}
				return true;
			}

			/** 一个资源的参数：公共参数 + 这一项自己的参数（同名的以这一项为准），再替换占位符 */
			TSharedPtr<FJsonObject> ItemArgs(const TSharedPtr<FJsonObject>& Base, const FItem& It)
			{
				FVarsCtx Ctx;
				Ctx.Path = It.Path;
				Ctx.Name = AssetName(It.Path);
				int32 Slash = INDEX_NONE;
				Ctx.Dir = It.Path.FindLastChar(TEXT('/'), Slash) ? It.Path.Left(Slash) : FString();
				const TSharedPtr<FJsonObject>* Vars = nullptr;
				if (It.Own.IsValid() && It.Own->TryGetObjectField(TEXT("vars"), Vars) && Vars)
				{
					Ctx.Vars = *Vars;
				}
				const TSharedPtr<FJsonObject> Merged = MakeShared<FJsonObject>();
				for (const auto& Pair : Base->Values)
				{
					Merged->SetField(UELINK_JSON_KEY(Pair.Key), Pair.Value);
				}
				if (It.Own.IsValid())
				{
					for (const auto& Pair : It.Own->Values)
					{
						if (UELINK_JSON_KEY(Pair.Key) != TEXT("vars"))
						{
							Merged->SetField(UELINK_JSON_KEY(Pair.Key), Pair.Value);
						}
					}
				}
				const TSharedPtr<FJsonValue> Out = Substitute(MakeShared<FJsonValueObject>(Merged), Ctx);
				TSharedPtr<FJsonObject> Obj = Out->AsObject();
				Obj->SetStringField(TEXT("path"), It.Path);
				return Obj;
			}

			TSharedPtr<FJsonObject> CopyWith(const TSharedPtr<FJsonObject>& Src, const TCHAR* Key, const TSharedPtr<FJsonValue>& Value)
			{
				const TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
				for (const auto& Pair : Src->Values)
				{
					O->SetField(UELINK_JSON_KEY(Pair.Key), Pair.Value);
				}
				O->SetField(Key, Value);
				return O;
			}

			int32 AddStep(FJob& Job, const FString& Op, const TSharedPtr<FJsonObject>& Args, int32 Item, const FString& Phase)
			{
				FStep& St = Job.Steps.AddDefaulted_GetRef();
				St.Op = Op;
				St.Args = Args;
				St.Item = Item;
				St.Phase = Phase;
				return Job.Steps.Num() - 1;
			}

			/** 这一步真的改了东西：做成了，也不是 where 对不上跳过的、值本来就一样的 */
			bool Changed(const FStep& St)
			{
				return St.bDone && St.bOk && !Bool(St.Result, TEXT("skipped"), false) && !Bool(St.Result, TEXT("unchanged"), false);
			}

			/** 回滚一个资源的那一步；没有撤销信息（tx / prev）返回 false */
			bool MakeUndo(const FBatchJob& B, const FStep& Applied, FString& Op, TSharedPtr<FJsonObject>& Args)
			{
				if (B.Info.Undo.IsEmpty() || !Applied.Result.IsValid() || !Applied.Args.IsValid())
				{
					return false;
				}
				const FString Tx = Str(Applied.Result, TEXT("tx"));
				if (B.Info.Undo == TEXT("tx") && !Tx.IsEmpty())
				{
					Op = TEXT("asset.undo");
					Args = MakeShared<FJsonObject>();
					Args->SetStringField(TEXT("tx"), Tx);
					Args->SetStringField(TEXT("path"), Str(Applied.Args, TEXT("path")));
					return true;
				}
				// 没有 tx 的（set 改运行时对象、C++ 类的默认值）用原值写回去。只认改属性的写法：别的操作结果里碰巧有 prev 不能拿来再做一遍
				const TSharedPtr<FJsonValue> Prev = Applied.Result->TryGetField(TEXT("prev"));
				if (!Prev.IsValid() || (B.Info.Undo != TEXT("prev") && Str(Applied.Args, TEXT("prop")).IsEmpty()))
				{
					return false;
				}
				Op = B.Op;
				Args = MakeShared<FJsonObject>();
				for (const auto& Pair : Applied.Args->Values)
				{
					// 条件和容器按钮（array / class）不带：要的是把整个值写回原来的
					const FString Key = UELINK_JSON_KEY(Pair.Key);
					if (Key != TEXT("where") && Key != TEXT("array") && Key != TEXT("class"))
					{
						Args->SetField(Key, Pair.Value);
					}
				}
				Args->SetField(TEXT("value"), Prev);
				return true;
			}

			/** 一个资源最后怎么样 */
			struct FItemState
			{
				FString State;
				FString Error;
				/** 整批要撤回，但这个资源改了没撤回来：改动还在 */
				bool bStuck = false;
				/** 做成了但什么都没改：值本来就一样，或者 where / ifMissing 对不上跳过了。不用保存、签出 */
				bool bUnchanged = false;
			};

			/** 整批回滚时一个改过的资源撤得怎么样；Failure 是它自己的失败原因（没失败为空） */
			FItemState RollbackState(const FJob& Job, int32 i, const FString& Failure)
			{
				FItemState Out;
				const int32 Ui = Job.Batch->UndoStep[i];
				if (!Job.Steps.IsValidIndex(Ui))
				{
					Out.State = Failure.IsEmpty() ? TEXT("ok") : TEXT("failed");
					Out.Error = Failure + (Failure.IsEmpty() ? TEXT("") : TEXT("；")) + TEXT("没有撤销信息，撤不回，改动还在");
					Out.bStuck = true;
					return Out;
				}
				const FStep& U = Job.Steps[Ui];
				if (U.bDone && U.bOk)
				{
					Out.State = TEXT("rolledBack");
					Out.Error = Failure;
					return Out;
				}
				if (!U.bDone && !Job.IsFinished())
				{
					Out.State = TEXT("pending");
					Out.Error = Failure;
					return Out;
				}
				const FString Why = U.bDone ? U.Error : FString(TEXT("撤回之前作业被取消了"));
				Out.State = TEXT("failed");
				Out.Error = Failure + (Failure.IsEmpty() ? TEXT("") : TEXT("；")) + FString::Printf(TEXT("没有撤回：%s。改动还在，没存盘的资源确认没有别人的改动后可以用 asset.revert 放弃"), *Why);
				Out.bStuck = true;
				return Out;
			}

			FItemState ItemState(const FJob& Job, int32 i)
			{
				const FBatchJob& B = *Job.Batch;
				FItemState Out;
				bool bFailed = false;
				for (const int32 Idx : {B.DryStep[i], B.ApplyStep[i], B.CompileStep[i]})
				{
					if (!bFailed && Job.Steps.IsValidIndex(Idx) && StepFailed(Job.Steps[Idx]))
					{
						bFailed = true;
						Out.Error = StepError(Job.Steps[Idx]);
					}
				}
				const bool bApply = Job.Steps.IsValidIndex(B.ApplyStep[i]);
				if (B.bRolledBack && bApply && Changed(Job.Steps[B.ApplyStep[i]]))
				{
					return RollbackState(Job, i, Out.Error);
				}
				if (bFailed)
				{
					Out.State = TEXT("failed");
					return Out;
				}
				if (bApply)
				{
					if (Job.Steps[B.ApplyStep[i]].bDone)
					{
						Out.State = TEXT("ok");
						Out.bUnchanged = B.Info.bWrite && !Changed(Job.Steps[B.ApplyStep[i]]);
					}
					else if (B.bAborted)
					{
						Out.State = TEXT("skipped");
						Out.Error = TEXT("演练时别的资源失败了，整批没有改");
					}
					else if (B.bRolledBack)
					{
						Out.State = TEXT("skipped");
						Out.Error = TEXT("前面的资源失败了，后面的没有改");
					}
					else
					{
						Out.State = Job.IsFinished() ? TEXT("skipped") : TEXT("pending");
					}
					return Out;
				}
				// 只演练
				if (Job.Steps.IsValidIndex(B.DryStep[i]) && Job.Steps[B.DryStep[i]].bDone)
				{
					Out.State = TEXT("dryRunOk");
					Out.bUnchanged = !Changed(Job.Steps[B.DryStep[i]]);
					return Out;
				}
				Out.State = Job.IsFinished() ? TEXT("skipped") : TEXT("pending");
				return Out;
			}
		}

		void AfterBatchStep(FJob& Job, int32 Index)
		{
			FBatchJob& B = *Job.Batch;
			// 下面可能往 Steps 里追加，先把要用的拿出来，别拿着引用
			const bool bFailed = Batch::StepFailed(Job.Steps[Index]);
			const FString Phase = Job.Steps[Index].Phase;
			if (Phase == Batch::PhaseDry)
			{
				B.bDryFailed |= bFailed;
				if (Index == B.LastDry && B.bDryFailed)
				{
					B.bAborted = true;
					Job.Next = Job.Steps.Num();
				}
				return;
			}
			// 什么都没改的不用编译：编一遍会连它的子蓝图、关卡实例一起重建，把没动过的包弄脏。标成做完，RunStep 会跳过去
			const int32 Item = Job.Steps[Index].Item;
			if (Phase == Batch::PhaseApply && !bFailed && B.CompileStep.IsValidIndex(Item) && Job.Steps.IsValidIndex(B.CompileStep[Item]) && !Batch::Changed(Job.Steps[Index]))
			{
				FStep& Compile = Job.Steps[B.CompileStep[Item]];
				Compile.bDone = true;
				Compile.bOk = true;
				Compile.Result = MakeShared<FJsonObject>();
				Compile.Result->SetStringField(TEXT("path"), B.Paths[Item]);
				Compile.Result->SetBoolField(TEXT("skipped"), true);
				Compile.Result->SetStringField(TEXT("why"), TEXT("没有改动，不用编译"));
			}
			// 最后统一编译（compile = "end"）时编不过，和改的时候失败一样要撤：留下一批编不过的蓝图更糟
			if ((Phase != Batch::PhaseApply && Phase != Batch::PhaseCompile) || !bFailed || !B.Info.bWrite || B.bRolledBack || !B.bRollback)
			{
				return;
			}
			// 回滚：后面的不做了，把已经改成功（包括改成功但编译出错）的按倒序撤回
			B.bRolledBack = true;
			Job.Next = Job.Steps.Num();
			for (int32 i = B.Paths.Num() - 1; i >= 0; --i)
			{
				const int32 Ai = B.ApplyStep[i];
				if (!Job.Steps.IsValidIndex(Ai) || !Batch::Changed(Job.Steps[Ai]))
				{
					continue;
				}
				FString Op;
				TSharedPtr<FJsonObject> Args;
				if (Batch::MakeUndo(B, Job.Steps[Ai], Op, Args))
				{
					B.UndoStep[i] = Batch::AddStep(Job, Op, Args, i, Batch::PhaseUndo);
				}
			}
		}

		bool BatchHasFailure(const FJob& Job)
		{
			if (!Job.Batch.IsValid())
			{
				return false;
			}
			const FBatchJob& B = *Job.Batch;
			if (B.bAborted || B.bRolledBack)
			{
				return true;
			}
			for (const FStep& St : Job.Steps)
			{
				if (Batch::StepFailed(St))
				{
					return true;
				}
			}
			return false;
		}

		void DescribeBatch(const FJob& Job, const TSharedRef<FJsonObject>& O, bool bFull)
		{
			const FBatchJob& B = *Job.Batch;
			const TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
			S->SetStringField(TEXT("op"), B.Op);
			S->SetNumberField(TEXT("items"), B.Paths.Num());
			TMap<FString, int32> Counts;
			int32 Stuck = 0;
			int32 Unchanged = 0;
			TArray<TSharedPtr<FJsonValue>> Bad;
			TArray<TSharedPtr<FJsonValue>> Good;
			for (int32 i = 0; i < B.Paths.Num(); ++i)
			{
				const Batch::FItemState St = Batch::ItemState(Job, i);
				Counts.FindOrAdd(St.State) += 1;
				Stuck += St.bStuck ? 1 : 0;
				Unchanged += St.bUnchanged ? 1 : 0;
				const TSharedRef<FJsonObject> It = MakeShared<FJsonObject>();
				It->SetStringField(TEXT("path"), B.Paths[i]);
				It->SetNumberField(TEXT("item"), i);
				It->SetStringField(TEXT("state"), St.State);
				if (!St.Error.IsEmpty())
				{
					It->SetStringField(TEXT("error"), St.Error);
				}
				if (St.bUnchanged)
				{
					It->SetBoolField(TEXT("unchanged"), true);
				}
				// 失败、回滚的、撤不回来的排前面：回包放不下时先丢成功的
				const bool bGood = !St.bStuck && (St.State == TEXT("ok") || St.State == TEXT("dryRunOk") || St.State == TEXT("pending"));
				(bGood ? Good : Bad).Add(MakeShared<FJsonValueObject>(It));
			}
			for (const TPair<FString, int32>& C : Counts)
			{
				S->SetNumberField(C.Key, C.Value);
			}
			if (Stuck > 0)
			{
				S->SetNumberField(TEXT("cannotRollback"), Stuck);
			}
			// 算在 ok / dryRunOk 里面，另外单独数：旧客户端只认那两个状态，换成新的状态名会当成没做成、重试一遍
			if (Unchanged > 0)
			{
				S->SetNumberField(TEXT("unchanged"), Unchanged);
			}
			if (B.bAborted)
			{
				S->SetStringField(TEXT("stopped"), TEXT("dryRun"));
			}
			else if (B.bRolledBack)
			{
				S->SetStringField(TEXT("stopped"), TEXT("rolledBack"));
			}
			TArray<TSharedPtr<FJsonValue>> List = MoveTemp(Bad);
			List.Append(Good);
			if (!bFull)
			{
				int32 Used = 0;
				int32 Keep = 0;
				for (; Keep < List.Num(); ++Keep)
				{
					const TSharedPtr<FJsonObject>* It = nullptr;
					Used += List[Keep]->TryGetObject(It) && It ? ToText(It->ToSharedRef()).Len() : 0;
					// 至少留一项，客户端知道往哪看
					if (Used > ResultBudget / 2 && Keep > 0)
					{
						break;
					}
				}
				if (Keep < List.Num())
				{
					S->SetNumberField(TEXT("listed"), Keep);
					List.SetNum(Keep);
				}
			}
			S->SetArrayField(TEXT("list"), List);
			O->SetObjectField(TEXT("batch"), S);
		}
	}

	bool StartBatch(const FString& Op, const FAgentPanelBatchInfo& Info, const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		using namespace JobOps;
		if (!A.IsValid() || !FAgentPanelBridge::Get().HasOp(Op))
		{
			Error = FString::Printf(TEXT("这个进程不支持 %s"), *Op);
			return false;
		}
		TArray<Batch::FItem> Items;
		if (!Batch::ParseItems(A, Info.bRepeatPaths, Items, Error))
		{
			return false;
		}
		const FString OnError = Str(A, TEXT("onError"), TEXT("rollback"));
		if (OnError != TEXT("rollback") && OnError != TEXT("keep"))
		{
			Error = TEXT("onError 只能是 rollback（失败时撤回这批已改的，默认）或 keep（保留改成功的）");
			return false;
		}
		const bool bDryOnly = Bool(A, TEXT("dryRun"), false);
		if (bDryOnly && !Info.bDryRun)
		{
			Error = FString::Printf(TEXT("%s 不支持演练（dryRun）"), *Op);
			return false;
		}
		const bool bTwoPhase = Info.bWrite && Info.bDryRun && (bDryOnly || Bool(A, TEXT("dryRunFirst"), true));
		FString CompileMode;
		const bool bCompileAtEnd = Info.bCompile && A->TryGetStringField(TEXT("compile"), CompileMode) && CompileMode == TEXT("end");

		// 公共参数：去掉批量自己的；compile=end 时每一步都不编，最后统一编
		const TSharedPtr<FJsonObject> Base = MakeShared<FJsonObject>();
		for (const auto& Pair : A->Values)
		{
			const FString Key = UELINK_JSON_KEY(Pair.Key);
			if (!Batch::IsBatchKey(Key) && Key != TEXT("path"))
			{
				Base->SetField(Key, Pair.Value);
			}
		}
		if (bCompileAtEnd)
		{
			Base->SetBoolField(TEXT("compile"), false);
		}

		const TSharedRef<FJob> Job = MakeShared<FJob>();
		Job->bStopOnError = false;
		const TSharedRef<FBatchJob> B = MakeShared<FBatchJob>();
		B->Op = Op;
		B->Info = Info;
		B->bRollback = OnError == TEXT("rollback");
		const int32 N = Items.Num();
		B->DryStep.Init(INDEX_NONE, N);
		B->ApplyStep.Init(INDEX_NONE, N);
		B->CompileStep.Init(INDEX_NONE, N);
		B->UndoStep.Init(INDEX_NONE, N);
		TArray<TSharedPtr<FJsonObject>> Args;
		TArray<TSharedPtr<FJsonValue>> AllPaths;
		for (const Batch::FItem& It : Items)
		{
			B->Paths.Add(It.Path);
			Args.Add(Batch::ItemArgs(Base, It));
			AllPaths.Add(MakeShared<FJsonValueString>(It.Path));
		}
		// 能演练又撤不回的（删除、改名、复制）：把整批路径带给每一步，同一批里互相引用的才分得清。几千个资源共用这一份，结果文件里不写
		if (Info.bWrite && Info.bDryRun && Info.Undo.IsEmpty())
		{
			const TSharedPtr<FJsonValue> Shared = MakeShared<FJsonValueArray>(AllPaths);
			for (const TSharedPtr<FJsonObject>& One : Args)
			{
				One->SetField(TEXT("batchPaths"), Shared);
			}
		}
		if (bTwoPhase)
		{
			for (int32 i = 0; i < N; ++i)
			{
				B->DryStep[i] = Batch::AddStep(*Job, Op, Batch::CopyWith(Args[i], TEXT("dryRun"), MakeShared<FJsonValueBoolean>(true)), i, Batch::PhaseDry);
			}
			B->LastDry = N - 1;
		}
		if (!bDryOnly)
		{
			for (int32 i = 0; i < N; ++i)
			{
				// 读操作没有「改」，阶段叫 run
				B->ApplyStep[i] = Batch::AddStep(*Job, Op, Args[i], i, Info.bWrite ? Batch::PhaseApply : Batch::PhaseRun);
			}
			if (bCompileAtEnd)
			{
				for (int32 i = 0; i < N; ++i)
				{
					const TSharedPtr<FJsonObject> C = MakeShared<FJsonObject>();
					C->SetStringField(TEXT("path"), Items[i].Path);
					B->CompileStep[i] = Batch::AddStep(*Job, TEXT("bp.compile"), C, i, Batch::PhaseCompile);
				}
			}
		}
		Job->Batch = B;
		Job->Title = Str(A, TEXT("title"), FString::Printf(TEXT("批量 %s · %d 个%s"), *Op, N, bDryOnly ? TEXT("（演练）") : TEXT("")));
		Out = Enqueue(Job);
		Out->SetBoolField(TEXT("batch"), true);
		Out->SetNumberField(TEXT("items"), N);
		return true;
	}

	void RegisterBatchOps(FAgentPanelBridge& Bridge)
	{
		// 运行时模块里能批量的：读属性、改属性（资源和编辑器关卡按 tx 撤；运行时对象没有事务，MakeUndo 用 prev 把值设回去）
		FAgentPanelBatchInfo Read;
		Bridge.AddBatchOp(TEXT("get"), Read);
		Bridge.AddBatchOp(TEXT("props"), Read);
		FAgentPanelBatchInfo Write;
		Write.bWrite = true;
		Write.bDryRun = true;
		Write.Undo = TEXT("tx");
		Bridge.AddBatchOp(TEXT("set"), Write);

		Bridge.AddOp(TEXT("job.batch"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
			const FString Op = Str(A, TEXT("op"));
			const FAgentPanelBatchInfo* Info = FAgentPanelBridge::Get().FindBatchOp(Op);
			if (!Info)
			{
				Error = FString::Printf(TEXT("%s 不支持批量。能批量的操作见 /info 的 batchOps"), *Op);
				return false;
			}
			return StartBatch(Op, *Info, A, Out, Error);
		});
	}
}
