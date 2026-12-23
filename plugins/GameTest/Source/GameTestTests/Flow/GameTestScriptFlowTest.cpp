// Copyright Epic Games, Inc. All Rights Reserved.

#include "CQTest.h"

#include "Core/Flow/GameTestScriptParser.h"
#include "Core/GameTestAction.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunner.h"
#include "Core/GameTestTypes.h"
#include "Core/Script/GameTestDiag.h"
#include "Observe/Checks/GameTestCond.h"

#include "Dom/JsonObject.h"

#if WITH_AUTOMATION_WORKER

namespace GameTestScriptFlowTestLocal
{
	/** 场景 JSON → 解析好的脚本；诊断留在 OutSink 里给用例看。 */
	TSharedRef<FGameTestScript> ParseText(const TCHAR* InText, FGameTestDiagSink& OutSink)
	{
		FString Error;
		const TSharedPtr<FJsonObject> Json = GameTestJson::ParseObjectFromText(InText, Error);
		FGameTestScriptParser Parser(FString(), OutSink, FGameTestScriptOptions());
		return Parser.ParseScript(Json, TEXT("flow-test.json"));
	}

	bool HasCode(const FGameTestDiagSink& InSink, const TCHAR* InCode)
	{
		for (const FGameTestDiag& Diag : InSink.GetAll())
		{
			if (Diag.Code == FName(InCode))
			{
				return true;
			}
		}
		return false;
	}

	FString DescribeDiags(const FGameTestDiagSink& InSink)
	{
		TArray<FString> Lines;
		for (const FGameTestDiag& Diag : InSink.GetAll())
		{
			Lines.Add(Diag.ToLine());
		}
		return FString::Join(Lines, TEXT("；"));
	}

	/** 「id=状态」串：断言失败时看实际跑成了什么。 */
	FString DescribeReport(const FGameTestReport& InReport)
	{
		TArray<FString> Parts;
		for (const FGameTestStepRecord& Record : InReport.Steps)
		{
			Parts.Add(FString::Printf(TEXT("%s%s=%s"), *Record.Step.Label(), Record.Iter >= 0 ? *FString::Printf(TEXT("#%d"), Record.Iter) : TEXT(""),
				GameTestStatus::ToString(Record.Status)));
		}
		return FString::Join(Parts, TEXT(", "));
	}

	int32 CountById(const FGameTestReport& InReport, const TCHAR* InId, EGameTestStepStatus InStatus)
	{
		int32 Count = 0;
		for (const FGameTestStepRecord& Record : InReport.Steps)
		{
			Count += Record.Step.Id == InId && Record.Status == InStatus ? 1 : 0;
		}
		return Count;
	}

	/**
	 * 跑一份脚本直到结束：叶子只用 mark（不碰世界），所以每帧推进时间就能跑完；
	 * 条件都写 settleMs 0，不用等稳住。
	 */
	const FGameTestReport& RunToEnd(FGameTestRunner& InRunner, const TSharedRef<FGameTestScript>& InScript, FString& OutError)
	{
		FGameTestRunRequest Request;
		Request.Name = TEXT("flow-test");
		Request.RunId = TEXT("flow-test-1");
		Request.Script = InScript;
		Request.StepDelayMs = 0;
		Request.UiStepGapMs = 0;
		Request.DefaultStepTimeoutMs = 60000;
		FGameTestRuntimeState RuntimeState;
		if (InRunner.StartRun(Request, RuntimeState, nullptr, OutError))
		{
			for (int32 Frame = 0; Frame < 200 && InRunner.IsBusy(); ++Frame)
			{
				InRunner.Tick(Frame * 0.05);
			}
		}
		return InRunner.GetReport();
	}

	/** 还要让「时好时坏」的那句 mark 失败几次。 */
	int32 GFlakyMarkFailuresLeft = 0;

	/** 顶替 mark：text 写「时好时坏」的先失败够次数再成功，别的照旧成功——不靠游戏状态就能让步骤失败。 */
	EGameTestStepStatus HandleFlakyMark(FGameTestStepContext& InContext)
	{
		FString Text;
		GameTestJson::TryGetString(*InContext.Step->Params, TEXT("text"), Text);
		InContext.Message = Text;
		if (Text == TEXT("时好时坏") && GFlakyMarkFailuresLeft > 0)
		{
			--GFlakyMarkFailuresLeft;
			return EGameTestStepStatus::Failed;
		}
		return EGameTestStepStatus::Succeeded;
	}

	/** 作用域里 mark 用上面那份实现，出作用域还原登记（别的用例也用 mark）。 */
	struct FFlakyMarkScope
	{
		TOptional<FGameTestActionInfo> Saved;

		explicit FFlakyMarkScope(int32 InFailures)
		{
			GFlakyMarkFailuresLeft = InFailures;
			if (const FGameTestActionInfo* Info = GameTestActions::Find(TEXT("mark")))
			{
				Saved = *Info;
				FGameTestActionInfo Flaky = *Info;
				Flaky.Handler = &HandleFlakyMark;
				GameTestActions::Register(Flaky);
			}
		}

		~FFlakyMarkScope()
		{
			if (Saved.IsSet())
			{
				GameTestActions::Register(Saved.GetValue());
			}
		}
	};

	/** 同一个 id 的最后一条记录；没有时返回空。 */
	const FGameTestStepRecord* LastById(const FGameTestReport& InReport, const TCHAR* InId)
	{
		for (int32 Index = InReport.Steps.Num() - 1; Index >= 0; --Index)
		{
			if (InReport.Steps[Index].Step.Id == InId)
			{
				return &InReport.Steps[Index];
			}
		}
		return nullptr;
	}
}

TEST_CLASS_WITH_FLAGS(GameTestScriptFlowTest, "GameTest.Script",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
{
	/** 加载时就报的错：重复 id、循环 max 是负数（0 / 不写是不限，不报）、没声明的变量、块里拼错的字段。 */
	TEST_METHOD(Parse_ReportsScriptErrors)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"a","action":"mark","text":"1"},
			{"id":"a","action":"mark","text":"2"},
			{"id":"l","action":"loop","until":{"expr":"true"},"max":-1,"do":[{"action":"mark","text":"x"}]},
			{"id":"l0","action":"loop","until":{"expr":"true"},"do":[{"action":"mark","text":"x"}]},
			{"action":"assert","expr":"$nope == 1"},
			{"action":"group","name":"g","doo":[]}]})"), Sink);
		ASSERT_THAT(IsTrue(HasCode(Sink, TEXT("dup_id")), DescribeDiags(Sink)));
		ASSERT_THAT(IsTrue(HasCode(Sink, TEXT("bad_type")), DescribeDiags(Sink)));
		ASSERT_THAT(IsTrue(HasCode(Sink, TEXT("var_undefined")), DescribeDiags(Sink)));
		ASSERT_THAT(IsTrue(HasCode(Sink, TEXT("unknown_field")), DescribeDiags(Sink)));
	}

	/**
	 * 条件里的对象判断 {obj, prop, op, value} 和 obj.wait 不报「判断项 不认识字段 obj」（2.10.1 修）：
	 * 字段已经按对象判断 / 动作白名单核对过，判断项那层不能再按 prop/op/value 核一遍。
	 */
	TEST_METHOD(Parse_ObjCondFieldsAccepted)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"w","action":"wait","until":"cond","cond":{"obj":{"class":"WBP_Shop"},"prop":"@:shown","op":"is","value":true}},
			{"id":"a","action":"assert","cond":{"all":[{"obj":{"class":"WBP_Shop"},"prop":"@:exists","value":true},{"expr":"true"}]}},
			{"id":"o","action":"obj.wait","obj":{"class":"WBP_Shop"},"prop":"@:shown","value":true}]})"), Sink);
		ASSERT_THAT(IsFalse(HasCode(Sink, TEXT("unknown_field")), DescribeDiags(Sink)));
	}

	/** 只认 schemaVersion 5：旧版本报 schema_old（不做迁移），不再按旧语义跑。 */
	TEST_METHOD(Parse_RejectsOldSchema)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":2,"name":"t","steps":[
			{"action":"mark","text":"1"},{"action":"mark","text":"2"}]})"), Sink);
		ASSERT_THAT(IsTrue(HasCode(Sink, TEXT("schema_old")), DescribeDiags(Sink)));
	}

	/** v4 的对象写法：objects 里的引用、部件写法、条件里的对象判断都能过加载检查；旧选择器报 selector_removed。 */
	TEST_METHOD(Parse_AcceptsRefsAndRejectsSelectors)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Good;
		ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t",
			"objects":{"shop":{"class":"WBP_Shop","ident":[{"prop":"@.ShopId","op":"eq","value":1001}]}},
			"steps":[
			{"id":"a","action":"click","target":{"obj":"shop","part":"BtnBuy"}},
			{"id":"b","action":"wait","until":"cond","cond":{"obj":"shop","prop":"@:onScreen","op":"is","value":false}},
			{"id":"c","action":"obj.close","obj":"shop","how":[{"by":"remove"}]}]})"), Good);
		ASSERT_THAT(IsFalse(Good.HasErrors(), DescribeDiags(Good)));

		FGameTestDiagSink Bad;
		ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"a","action":"click","target":"WBP_Shop:Root/BtnBuy"}]})"), Bad);
		ASSERT_THAT(IsTrue(HasCode(Bad, TEXT("selector_removed")), DescribeDiags(Bad)));
	}

	/** if 按变量走分支；没走的分支不记录。 */
	TEST_METHOD(Run_IfPicksBranchByVar)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t",
			"vars":{"n":2},
			"steps":[{"id":"pick","action":"if","cond":{"expr":"$n > 1","settleMs":0},
				"then":[{"id":"big","action":"mark","text":"big"}],
				"else":[{"id":"small","action":"mark","text":"small"}]}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(IsTrue(Error.IsEmpty(), Error));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("big"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(0, CountById(Report, TEXT("small"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(IsTrue(Report.bSucceeded, DescribeReport(Report)));
	}

	/**
	 * 读代码值的条件（expr / value / api）没写 settleMs 时不稳住（2.15.0）：if 走 else 不用再等 elseSettleMs 1 秒，
	 * 一帧就走完；有界面判断的条件仍按运行配置的默认值稳住。
	 */
	TEST_METHOD(Run_ExprCondDoesNotSettleByDefault)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t",
			"vars":{"n":0},
			"steps":[{"id":"pick","action":"if","cond":{"expr":"$n > 1"},
				"then":[{"id":"big","action":"mark","text":"big"}],
				"else":[{"id":"small","action":"mark","text":"small"}]}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("small"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		for (const FGameTestStepRecord& Record : Report.Steps)
		{
			if (Record.Step.Id == TEXT("pick"))
			{
				ASSERT_THAT(IsTrue(Record.FinishedAt - Record.StartedAt < 0.5,
					FString::Printf(TEXT("expr 条件不该等 elseSettleMs，实际用了 %.2f 秒"), Record.FinishedAt - Record.StartedAt)));
			}
		}

		const TSharedPtr<FJsonObject> ExprCond = GameTestJson::ParseObjectFromText(TEXT(R"({"all":[{"expr":"$n > 1"},{"value":"$n","gt":0}]})"), Error);
		const TSharedPtr<FJsonObject> UiCond = GameTestJson::ParseObjectFromText(TEXT(R"({"all":[{"expr":"$n > 1"},{"obj":{"class":"WBP_Shop"},"prop":"@:shown","value":true}]})"), Error);
		ASSERT_THAT(IsTrue(ExprCond.IsValid() && UiCond.IsValid(), Error));
		ASSERT_THAT(IsFalse(GameTestCond::SettlesByDefault(*ExprCond), TEXT("全是读代码值的条件不稳住")));
		ASSERT_THAT(IsTrue(GameTestCond::SettlesByDefault(*UiCond), TEXT("有界面判断的条件要稳住")));
	}

	/** timeScale（2.15.0）：块上、脚本顶层能写，范围 0.1–20；叶子上写报错；console slomo 提示改用 timeScale。 */
	TEST_METHOD(Parse_TimeScaleOnBlocksAndSlomoHint)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Good;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","timeScale":2,"steps":[
			{"id":"slow","action":"group","timeScale":0.5,"do":[{"action":"mark","text":"x"}]}]})"), Good);
		ASSERT_THAT(IsFalse(Good.HasErrors(), DescribeDiags(Good)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(Script->TimeScale, 2.0f), TEXT("脚本顶层 timeScale 要读进来")));

		FGameTestDiagSink Bad;
		ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"a","action":"group","timeScale":50,"do":[{"action":"mark","text":"x"}]},
			{"id":"b","action":"mark","text":"y","timeScale":0.5},
			{"id":"c","action":"console","command":"slomo 0.5"}]})"), Bad);
		ASSERT_THAT(IsTrue(HasCode(Bad, TEXT("bad_type")), DescribeDiags(Bad)));
		ASSERT_THAT(IsTrue(HasCode(Bad, TEXT("unknown_field")), DescribeDiags(Bad)));
		ASSERT_THAT(IsTrue(HasCode(Bad, TEXT("prefer_timescale")), DescribeDiags(Bad)));
	}

	/** loop times 跑够轮数，每轮的记录带 iter；break 带条件时提前出循环。 */
	TEST_METHOD(Run_LoopTimesAndBreak)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"three","action":"loop","times":3,"do":[{"id":"tick","action":"mark","text":"轮"}]},
			{"id":"early","action":"loop","times":5,"do":[
				{"id":"once","action":"mark","text":"x"},
				{"action":"break","cond":{"expr":"$index == 1","settleMs":0}}]}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(AreEqual(3, CountById(Report, TEXT("tick"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(2, CountById(Report, TEXT("once"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(IsTrue(Report.bSucceeded, DescribeReport(Report)));
	}

	/** 块上 onFail: continue 吞掉块里的失败，后面的步骤照跑。 */
	TEST_METHOD(Run_BlockOnFailContinue)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"g","action":"group","name":"会失败的段","onFail":"continue","do":[
				{"id":"bad","action":"fail","message":"故意失败"},
				{"id":"never","action":"mark","text":"不该跑"}]},
			{"id":"after","action":"mark","text":"照跑"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(AreEqual(0, CountById(Report, TEXT("never"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("after"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
	}

	/** set 写变量，assert expr 读它；断言不成立时 run 失败。 */
	TEST_METHOD(Run_SetAndAssertExpr)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"setX","action":"set","var":"x","value":"=2 + 3"},
			{"id":"ok","action":"assert","expr":"$x == 5"},
			{"id":"bad","action":"assert","expr":"$x == 6"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("ok"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("bad"), EGameTestStepStatus::Failed), DescribeReport(Report)));
		ASSERT_THAT(IsFalse(Report.bSucceeded));
	}

	/** disabled 的步骤不跑，报告记 Disabled。 */
	TEST_METHOD(Run_DisabledStepIsRecorded)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"off","action":"fail","message":"不该跑","disabled":true},
			{"id":"on","action":"mark","text":"跑"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("off"), EGameTestStepStatus::Disabled), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("on"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
	}

	/**
	 * 停止时照样先跑收尾段（2.7.0），结论是「已停止」、不自动重跑（2.21.0）：
	 * 主流程跑到一半按停止、已经失败转进收尾段后再按停止，两种都一样。
	 */
	TEST_METHOD(Cancel_WithTeardownIsStoppedAndNeverReruns)
	{
		using namespace GameTestScriptFlowTestLocal;
		const auto Start = [](FGameTestRunner& InRunner, const TSharedRef<FGameTestScript>& InScript, FString& OutError)
		{
			FGameTestRunRequest Request;
			Request.Name = TEXT("cancel-test");
			Request.RunId = TEXT("cancel-test-1");
			Request.Script = InScript;
			const FGameTestRuntimeState RuntimeState;
			if (InRunner.StartRun(Request, RuntimeState, nullptr, OutError))
			{
				InRunner.Tick(0.0);
			}
		};

		// 主流程里停：先跑收尾段，跑完才结束
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t",
			"steps":[{"id":"hold","action":"wait","until":"pieReady","timeoutMs":60000},{"id":"never","action":"mark","text":"不该跑"}],
			"teardown":[{"id":"clean","action":"mark","text":"收尾"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		Start(Runner, Script, Error);
		ASSERT_THAT(IsTrue(Error.IsEmpty(), Error));
		Runner.Cancel(TEXT("测试取消"));
		ASSERT_THAT(IsTrue(Runner.IsBusy(), TEXT("有收尾段时先把它跑完")));
		Runner.Tick(0.1);
		const FGameTestReport& Report = Runner.GetReport();
		ASSERT_THAT(IsFalse(Runner.IsBusy(), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("clean"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(IsTrue(Report.Outcome == TEXT("aborted") && Report.bCancelled, Report.Outcome));
		ASSERT_THAT(IsFalse(Report.ShouldRerun(3)));

		// 主流程已经失败、收尾段里停：人要停就停，不重跑
		FGameTestDiagSink Sink2;
		const TSharedRef<FGameTestScript> Script2 = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t",
			"steps":[{"id":"bad","action":"fail","message":"故意失败"}],
			"teardown":[{"id":"hold","action":"wait","until":"pieReady","timeoutMs":60000}]})"), Sink2);
		ASSERT_THAT(IsFalse(Sink2.HasErrors(), DescribeDiags(Sink2)));
		FGameTestRunner Runner2;
		Start(Runner2, Script2, Error);
		ASSERT_THAT(IsTrue(Runner2.IsBusy(), TEXT("前提：停在收尾段里")));
		Runner2.Cancel(TEXT("测试取消"));
		const FGameTestReport& Report2 = Runner2.GetReport();
		ASSERT_THAT(IsFalse(Runner2.IsBusy(), TEXT("收尾段里再停就立刻结束")));
		ASSERT_THAT(IsTrue(Report2.Outcome == TEXT("aborted") && Report2.bCancelled, Report2.Outcome));
		ASSERT_THAT(IsFalse(Report2.ShouldRerun(3)));
	}

	/** gm.run：args 在 run 里当 $参数名，出了这一步看不到；缺 run 时加载就报错。 */
	TEST_METHOD(Run_GmRunArgsAreLocal)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","vars":{"base":1},"steps":[
			{"id":"gm1","action":"gm.run","gm":{"kind":"custom","name":"加金币"},"args":{"n":"=$base + 2"},
				"run":[{"id":"chk","action":"assert","expr":"$n == 3"}]}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("chk"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(IsTrue(Report.bSucceeded, DescribeReport(Report)));

		FGameTestDiagSink Bad;
		ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"action":"gm.run","gm":{"name":"x"}},
			{"action":"assert","expr":"$n == 3"}]})"), Bad);
		ASSERT_THAT(IsTrue(HasCode(Bad, TEXT("bad_type")), DescribeDiags(Bad)));
		ASSERT_THAT(IsTrue(HasCode(Bad, TEXT("var_undefined")), DescribeDiags(Bad)));
	}

	/** 附带 GM：执行前 → 主步骤 → 成功后；主步骤失败时跑失败时那组、不跑成功后那组，run 失败。 */
	TEST_METHOD(Run_HooksBeforeAfterFail)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"ok","action":"mark","text":"主","hooks":{
				"before":[{"id":"b1","action":"mark","text":"前"}],
				"after":[{"id":"a1","action":"mark","text":"后"}]}},
			{"id":"bad","action":"fail","message":"故意失败","hooks":{
				"after":[{"id":"a2","action":"mark","text":"不该跑"}],
				"fail":[{"id":"f2","action":"mark","text":"失败时"}]}},
			{"id":"never","action":"mark","text":"不该跑"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("b1"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("ok"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("a1"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(0, CountById(Report, TEXT("a2"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("f2"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(0, CountById(Report, TEXT("never"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(IsFalse(Report.bSucceeded, DescribeReport(Report)));
	}

	/** 附带 GM 出错默认只记一笔（warn，不算失败）；onError: fail 让这一步失败；once 在循环里只跑第一次。 */
	TEST_METHOD(Run_HooksOnErrorAndOnce)
	{
		using namespace GameTestScriptFlowTestLocal;
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"l","action":"loop","times":3,"do":[
				{"id":"tick","action":"mark","text":"轮","hooks":{"before":[{"id":"first","action":"mark","text":"只第一次","once":true}]}}]},
			{"id":"m","action":"mark","text":"主","hooks":{"after":[{"id":"warn","action":"fail","message":"附带的出错"}]}},
			{"id":"next","action":"mark","text":"照跑"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(AreEqual(3, CountById(Report, TEXT("tick"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("first"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("next"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(IsTrue(Report.bSucceeded, DescribeReport(Report)));

		FGameTestDiagSink Sink2;
		const TSharedRef<FGameTestScript> Strict = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"m","action":"mark","text":"主","hooks":{"before":[{"action":"fail","message":"附带的出错","onError":"fail"}],
				"fail":[{"id":"f","action":"mark","text":"失败时"}]}},
			{"id":"never","action":"mark","text":"不该跑"}]})"), Sink2);
		ASSERT_THAT(IsFalse(Sink2.HasErrors(), DescribeDiags(Sink2)));
		FGameTestRunner Runner2;
		const FGameTestReport& Report2 = RunToEnd(Runner2, Strict, Error);
		ASSERT_THAT(AreEqual(0, CountById(Report2, TEXT("m"), EGameTestStepStatus::Succeeded), DescribeReport(Report2)));
		ASSERT_THAT(AreEqual(1, CountById(Report2, TEXT("f"), EGameTestStepStatus::Succeeded), DescribeReport(Report2)));
		ASSERT_THAT(AreEqual(0, CountById(Report2, TEXT("never"), EGameTestStepStatus::Succeeded), DescribeReport(Report2)));
		ASSERT_THAT(IsFalse(Report2.bSucceeded, DescribeReport(Report2)));
	}

	/** 步骤写了 onFail: retry，重做后通过：整次算通过，失败的那几条留着但标 superseded，报告写重做了几次。 */
	TEST_METHOD(Retry_StepPassesAfterRedo)
	{
		using namespace GameTestScriptFlowTestLocal;
		const FFlakyMarkScope Flaky(2);
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"slow","action":"mark","text":"时好时坏","onFail":"retry","retries":3},
			{"id":"after","action":"mark","text":"照跑"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(IsTrue(Report.bSucceeded, DescribeReport(Report)));
		ASSERT_THAT(IsTrue(Report.Outcome == TEXT("passed"), Report.Outcome));
		ASSERT_THAT(IsFalse(Report.ShouldRerun(1)));
		ASSERT_THAT(AreEqual(2, CountById(Report, TEXT("slow"), EGameTestStepStatus::Failed), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(0, Report.CountByStatus(EGameTestStepStatus::Failed), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("after"), EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(2, Report.Retried));
		const FGameTestStepRecord* Last = LastById(Report, TEXT("slow"));
		ASSERT_THAT(IsNotNull(Last));
		ASSERT_THAT(IsTrue(Last->Status == EGameTestStepStatus::Succeeded && !Last->bSuperseded && Last->Retried == 2, DescribeReport(Report)));

		// 写进 JSON 的样子（面板、Agent 看的是这份）
		const TSharedPtr<FJsonObject> Json = Report.ToJson();
		ASSERT_THAT(AreEqual(2, static_cast<int32>(Json->GetNumberField(TEXT("retried")))));
		ASSERT_THAT(AreEqual(2, static_cast<int32>(Last->ToJson()->GetNumberField(TEXT("retried")))));
		ASSERT_THAT(IsTrue(Report.Steps[0].ToJson()->GetBoolField(TEXT("superseded"))));
	}

	/** 整块重做后通过：那一轮块里的失败（包括里面嵌套的块、写了 continue 的）和块自己那条都算被取代。 */
	TEST_METHOD(Retry_BlockPassesAfterRedo)
	{
		using namespace GameTestScriptFlowTestLocal;
		const FFlakyMarkScope Flaky(2);
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"g","action":"group","name":"整段重做","onFail":"retry","retries":2,"do":[
				{"id":"first","action":"mark","text":"时好时坏","onFail":"continue"},
				{"id":"inner","action":"group","name":"里面一层","do":[{"id":"slow","action":"mark","text":"时好时坏"}]}]},
			{"id":"after","action":"mark","text":"照跑"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(IsTrue(Report.bSucceeded, DescribeReport(Report)));
		ASSERT_THAT(AreEqual(0, Report.CountByStatus(EGameTestStepStatus::Failed), DescribeReport(Report)));
		for (const TCHAR* Id : { TEXT("first"), TEXT("slow"), TEXT("inner"), TEXT("g") })
		{
			ASSERT_THAT(AreEqual(1, CountById(Report, Id, EGameTestStepStatus::Failed), DescribeReport(Report)));
			ASSERT_THAT(AreEqual(1, CountById(Report, Id, EGameTestStepStatus::Succeeded), DescribeReport(Report)));
		}
		ASSERT_THAT(AreEqual(1, Report.Retried));
		const FGameTestStepRecord* Block = LastById(Report, TEXT("g"));
		ASSERT_THAT(IsNotNull(Block));
		ASSERT_THAT(AreEqual(1, Block->Retried));
	}

	/** 重做用完还是失败：照旧算失败，只有最后一次计数；失败步骤、历史按最后一次写。 */
	TEST_METHOD(Retry_ExhaustedStillFails)
	{
		using namespace GameTestScriptFlowTestLocal;
		const FFlakyMarkScope Flaky(100);
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"slow","action":"mark","text":"时好时坏","onFail":"retry","retries":2},
			{"id":"never","action":"mark","text":"不该跑"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(IsFalse(Report.bSucceeded, DescribeReport(Report)));
		ASSERT_THAT(IsTrue(Report.Outcome == TEXT("failed"), Report.Outcome));
		ASSERT_THAT(AreEqual(3, CountById(Report, TEXT("slow"), EGameTestStepStatus::Failed), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, Report.CountByStatus(EGameTestStepStatus::Failed), DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, CountById(Report, TEXT("never"), EGameTestStepStatus::Skipped), DescribeReport(Report)));

		// 整块重做用完：最后一轮里的那一步和块自己各算一条
		const TSharedRef<FGameTestScript> Block = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"id":"g","action":"group","name":"整段重做","onFail":"retry","retries":1,"do":[{"id":"slow","action":"mark","text":"时好时坏"}]}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner2;
		const FGameTestReport& Report2 = RunToEnd(Runner2, Block, Error);
		ASSERT_THAT(IsFalse(Report2.bSucceeded, DescribeReport(Report2)));
		ASSERT_THAT(AreEqual(2, CountById(Report2, TEXT("slow"), EGameTestStepStatus::Failed), DescribeReport(Report2)));
		ASSERT_THAT(AreEqual(2, Report2.CountByStatus(EGameTestStepStatus::Failed), DescribeReport(Report2)));
	}

	/** 重做过的步骤之后又被守护判失败（不留失败记录的那种）：报告要补一条算数的失败，不能因为有被取代的失败就漏掉。 */
	TEST_METHOD(Retry_LaterGuardFailureIsRecorded)
	{
		using namespace GameTestScriptFlowTestLocal;
		const FFlakyMarkScope Flaky(1);
		FGameTestDiagSink Sink;
		const TSharedRef<FGameTestScript> Script = ParseText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t",
			"vars":{"on":false},
			"guards":[{"id":"stuck","name":"关不掉","when":{"expr":"$on","settleMs":0},"do":[{"id":"noop","action":"mark","text":"处理"}],"cooldownMs":0,"max":1}],
			"steps":[
			{"id":"slow","action":"mark","text":"时好时坏","onFail":"retry","retries":1},
			{"id":"open","action":"set","var":"on","value":true},
			{"id":"next","action":"mark","text":"照跑"},
			{"id":"last","action":"mark","text":"照跑"}]})"), Sink);
		ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
		FGameTestRunner Runner;
		FString Error;
		const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
		ASSERT_THAT(IsFalse(Report.bSucceeded, DescribeReport(Report)));
		ASSERT_THAT(AreEqual(1, Report.CountByStatus(EGameTestStepStatus::Failed), DescribeReport(Report)));
		const bool bFlowFailed = Report.Steps.ContainsByPredicate([](const FGameTestStepRecord& InRecord)
		{
			return InRecord.Step.Action == FName(TEXT("flow")) && InRecord.Status == EGameTestStepStatus::Failed;
		});
		ASSERT_THAT(IsTrue(bFlowFailed, DescribeReport(Report)));
	}

	/** 步骤在几层块里失败：每一层块的记录都写得出最里面那句原因（往外传时报告还在加记录，数组搬家后不能还读旧地址）。 */
	TEST_METHOD(Fail_ReasonSurvivesNestedBlocks)
	{
		using namespace GameTestScriptFlowTestLocal;
		const FFlakyMarkScope Flaky(1000);
		// 前面垫的步数不一样，报告数组搬家的时机就不一样：挨个试，总有一次正好落在往外传的半路上
		for (int32 Lead = 0; Lead < 24; ++Lead)
		{
			FString Steps;
			for (int32 Index = 0; Index < Lead; ++Index)
			{
				Steps += TEXT(R"({"action":"mark","text":"垫"},)");
			}
			Steps += TEXT(R"({"id":"g1","action":"group","do":[{"id":"g2","action":"group","do":[{"id":"g3","action":"group","do":[)");
			Steps += TEXT(R"({"id":"bad","action":"mark","text":"时好时坏"}]}]}]})");
			FGameTestDiagSink Sink;
			const TSharedRef<FGameTestScript> Script = ParseText(*FString::Printf(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[%s]})"), *Steps), Sink);
			ASSERT_THAT(IsFalse(Sink.HasErrors(), DescribeDiags(Sink)));
			FGameTestRunner Runner;
			FString Error;
			const FGameTestReport& Report = RunToEnd(Runner, Script, Error);
			for (const TCHAR* Id : { TEXT("g1"), TEXT("g2"), TEXT("g3") })
			{
				const FGameTestStepRecord* Block = LastById(Report, Id);
				ASSERT_THAT(IsNotNull(Block));
				ASSERT_THAT(IsTrue(Block->Message.Contains(TEXT("时好时坏")), Block->Message));
			}
		}
	}
};

#endif
