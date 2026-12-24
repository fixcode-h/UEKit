// 推送通道：从 UEToVSLink（协议 2）合进来的本机 TCP 服务，一行一个 JSON，给客户端推扩展和 UELink 的实时事件。
//
//   {"cmd":"ping","protocol":2} -> {"ok":true,"project":..,"engine":..,"protocol":2,"plugin":"2.0.0","features":[...]}，回一行就关连接
//   {"cmd":"subscribe","topics":["forge.job","gt.record","uelink.job"]} 之后连接一直开着，服务主动推事件行
//   （{"event":"<主题>",...}），客户端可以再发 subscribe 换主题（回 {"event":"subscribed",...}）。
// 主题都带「前缀.」，事件经 FAgentPanelBridge::PublishEvent 推来。
//
// 给旧版 UEToVS 留的一次性命令（openAsset / browseAsset / liveCoding / runTests）和 log / tests / liveCoding 三个主题 2.28 起去掉了：
// UEToVS 0.7.0 起不连 UE，面板一直走 HTTP。旧命令回一句改用哪个操作。
//
// 令牌：每个请求都要带 "token"，和名片里的一致才处理。端口写在名片的 stream 字段。
// 全部在游戏线程上跑（核心 ticker，20 Hz），套接字都是非阻塞的：客户端卡住或消失都不会卡编辑器（每个订阅者的发送缓冲有上限，超过就断开）。
//
// 自动化测试和 Live Coding 的跟踪也在这个类里（HTTP 的 tests.*、livecoding.* 从这里取结果）：都要每 tick 看一眼，
// 日志统一从 UELinkCore 的 FAgentPanelLog 环形缓冲按序号取，不自己挂 GLog。
#pragma once

#include "CoreMinimal.h"
#include "AgentPanelLog.h"
#include "Containers/Queue.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"

class FSocket;
class FTcpListener;
class FAutomationTestBase;
struct FIPv4Endpoint;

class FUELinkStream
{
public:
	static FUELinkStream& Get();

	/** 编辑器里引擎初始化完成后起（commandlet、游戏进程不起） */
	void Start();
	void Stop();

	/** 名片和 ping 里报的能力 */
	static TArray<FString> Features();

	// ---- 给 HTTP 操作用（UELinkStreamOps.cpp）
	/** 开始跑自动化测试；返回 false 时 Error 是原因。结果记进 TestsStatus */
	bool StartTests(const FString& RunId, const FString& Filter, FString& Error);
	/** 当前或最近一次测试运行的状态和每条测试的结果 */
	TSharedPtr<FJsonObject> TestsStatus() const;
	/** 当前或最近一次 Live Coding 的状态、结果和编译器输出的末尾 */
	TSharedPtr<FJsonObject> LiveCodingStatus() const;
	/** 触发 Live Coding；Message 非空时是附带说明（例如 already compiling）。成功返回时 phase 已经是 compiling，查不到上一次的结果 */
	bool TriggerLiveCoding(FString& Message, FString& Error);
	/** 第几次编译（每开始一次加 1）：客户端触发时记下，等 livecoding.status 里同一个编号的 phase 变成 finished */
	int32 GetLiveCodingSerial() const { return LiveCodingSerial; }

private:
	/** 自动化测试直接喂一行请求看回什么（UELinkStreamProtocolTest.cpp），不用真的连端口 */
	friend struct FUELinkStreamTestAccess;

	struct FClient
	{
		FSocket* Socket = nullptr;
		TArray<uint8> Buffer;
		double StartTime = 0.0;
	};

	struct FSubscriber
	{
		FSocket* Socket = nullptr;
		TArray<uint8> In;
		TArray<uint8> Out;
		int32 OutOffset = 0;
		/** 订阅的主题（带「前缀.」的，如 forge.job、gt.record、uelink.job） */
		TSet<FString> ExtTopics;
		bool bDead = false;
	};

	/** 自动化测试框架的回调：在调用线程上拷出来，Tick 里再处理 */
	struct FTestEvent
	{
		bool bStart = false;
		FString Name;
		double Time = 0.0;
		TArray<FString> Errors;
	};

	struct FTestRecord
	{
		FString Name;
		bool bPassed = false;
		double DurationMs = 0.0;
		TArray<FString> Errors;
	};

	bool OnConnection(FSocket* Socket, const FIPv4Endpoint& Endpoint);
	bool Tick(float DeltaTime);
	FString Handle(const FString& Line, bool& bOutSubscribe, TArray<FString>& OutTopics);
	void Reply(FSocket* Socket, const FString& Json);
	void PublishPort();

	// 订阅（UELinkStream.cpp）
	void TickSubscribers();
	void ApplyTopics(FSubscriber& Sub, const TArray<FString>& Topics);
	void HandleSubscriberLine(FSubscriber& Sub, const FString& Line);
	void Enqueue(FSubscriber& Sub, const FString& JsonLine);
	/** 扩展经 FAgentPanelBridge::PublishEvent 推来的事件：转给订阅了这个主题的客户端 */
	void OnExtensionEvent(const FString& Topic, const TSharedRef<FJsonObject>& Event);
	void Flush(FSubscriber& Sub);

	// 自动化测试（UELinkStreamTests.cpp）
	void OnTestStart(FAutomationTestBase* Test);
	void OnTestEnd(FAutomationTestBase* Test);
	void QueueTestEvent(FAutomationTestBase* Test, bool bStart);
	void TickTests(const TArray<FAgentPanelLog::FEntry>& Entries);
	void FinishTestRun(const FString& Message);

	// Live Coding（UELinkStreamLiveCoding.cpp）
	void TickLiveCoding(const TArray<FAgentPanelLog::FEntry>& Entries);
	/** 记下一次新的编译开始：编号加 1、清掉上一次的结果和输出、phase 设成 compiling */
	void BeginLiveCoding();
	void BindLiveCoding();
	void UnbindLiveCoding();
	void OnLiveCodingPatchComplete();
	FString FindLiveCodingConsoleLog() const;
	void ReadLiveCodingConsoleTail(TArray<FString>& OutLines) const;

	TUniquePtr<FTcpListener> Listener;
	int32 Port = 0;
	TQueue<FSocket*, EQueueMode::Mpsc> Pending;
	TArray<FClient> Clients;
	TArray<FSubscriber> Subscribers;
	FTSTicker::FDelegateHandle TickHandle;
	FDelegateHandle ExtensionEventHandle;
	/** 从日志缓冲取到哪了（跑测试、编 Live Coding 时才取） */
	uint64 LogCursor = 0;

	// 测试
	TQueue<FTestEvent, EQueueMode::Mpsc> TestEvents;
	bool bTestRunActive = false;
	FString TestRunId;
	FString TestFilter;
	double TestRunStart = 0.0;
	double TestRunEnd = 0.0;
	double TestLastActivity = 0.0;
	bool bTestStarted = false;
	bool bTestInProgress = false;
	FString TestRunMessage;
	FString CurrentTestName;
	double CurrentTestStartTime = 0.0;
	int32 TestsPassed = 0;
	int32 TestsFailed = 0;
	TArray<FTestRecord> FinishedTests;
	FDelegateHandle TestStartHandle;
	FDelegateHandle TestEndHandle;

	// Live Coding
	bool bLiveCodingBound = false;
	bool bLiveCodingCompiling = false;
	/** 触发了、还没看到引擎开始编（IsCompiling）：过了时限还没开始就按 unknown 结束，不能让客户端一直等 */
	bool bLiveCodingRequested = false;
	double LiveCodingRequestTime = 0.0;
	int32 LiveCodingSerial = 0;
	bool bLiveCodingPatched = false;
	double LiveCodingStart = 0.0;
	FString LiveCodingConsolePath;
	int64 LiveCodingConsoleStartBytes = 0;
	TArray<FString> LiveCodingHints;
	bool bLiveCodingSawError = false;
	FDelegateHandle PatchCompleteHandle;
	/** 最近一次编译的结果（livecoding.status 用）：phase idle / compiling / finished */
	FString LiveCodingPhase = TEXT("idle");
	FString LiveCodingResult;
	FString LiveCodingMessage;
	double LiveCodingDurationMs = 0.0;
	TArray<FString> LiveCodingOutput;
};
