// 推送通道的服务、命令和订阅（协议说明见 UELinkStream.h）。测试和 Live Coding 在同目录的 UELinkStreamTests.cpp、UELinkStreamLiveCoding.cpp。
#include "UELinkStream.h"
#include "UELinkCompat.h"
#include "UELinkStreamJson.h"
#include "UELinkVersion.h"
#include "AgentPanelBridge.h"
#include "AgentPanelLua.h"

#include "Common/TcpListener.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPv4/IPv4Address.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/EngineVersion.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

#if AGENT_PANEL_LIVE_CODING
#include "ILiveCodingModule.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogUELinkStream, Log, All);

// 共用工具一律写全 UELinkStream::：单体构建（unity）会把同模块的 .cpp 拼在一起，别的文件的 using namespace 会漏进来

namespace
{
	TArray<FString> ReadTopics(const TSharedPtr<FJsonObject>& Request)
	{
		TArray<FString> Topics;
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (Request.IsValid() && Request->TryGetArrayField(TEXT("topics"), Values) && Values != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Value : *Values)
			{
				FString Topic;
				if (Value.IsValid() && Value->TryGetString(Topic))
				{
					Topics.Add(Topic);
				}
			}
		}
		return Topics;
	}

	FString FirstLine(TArray<uint8>& Buffer, bool& bOutFound)
	{
		const int32 Newline = Buffer.Find(static_cast<uint8>('\n'));
		bOutFound = Newline != INDEX_NONE;
		if (!bOutFound)
		{
			return FString();
		}
		FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Buffer.GetData()), Newline);
		FString Line(Converted.Length(), Converted.Get());
		Buffer.RemoveAt(0, Newline + 1);
		return Line.TrimStartAndEnd();
	}

	/** 每个请求都要带名片里的令牌：别的本机进程读不到项目 Saved 目录就连不上 */
	bool TokenOk(const TSharedPtr<FJsonObject>& Request)
	{
		FString Token;
		return Request->TryGetStringField(TEXT("token"), Token) && !Token.IsEmpty() && Token == FAgentPanelBridge::Get().GetToken();
	}

	/** 2.28 去掉的一次性命令（给旧版 UEToVS 留的）该改用哪个 HTTP 操作；不是这几个返回空 */
	FString RemovedCommandHint(const FString& Cmd)
	{
		if (Cmd == TEXT("openAsset"))
		{
			return TEXT("openAsset 从 UELink 2.28.0 起去掉了，改用 HTTP /rpc 的 asset.open {path}");
		}
		if (Cmd == TEXT("browseAsset"))
		{
			return TEXT("browseAsset 从 UELink 2.28.0 起去掉了，改用 HTTP /rpc 的 editor.select {assets: [路径]}");
		}
		if (Cmd == TEXT("liveCoding"))
		{
			return TEXT("liveCoding 从 UELink 2.28.0 起去掉了，改用 HTTP /rpc 的 livecoding，结果用 livecoding.status 查");
		}
		if (Cmd == TEXT("runTests"))
		{
			return TEXT("runTests 从 UELink 2.28.0 起去掉了，改用 HTTP /rpc 的 tests.run {filter}，结果用 tests.status 查");
		}
		return FString();
	}

	/** 订阅里带了 2.28 去掉的三个主题时，回执里附一句改用哪个；没带返回空。订阅本身照常成功，其他主题不受影响 */
	FString RemovedTopicsHint(const TArray<FString>& Topics)
	{
		TArray<FString> Hints;
		if (Topics.Contains(TEXT("log")))
		{
			Hints.Add(TEXT("log 改用 log.tail"));
		}
		if (Topics.Contains(TEXT("tests")))
		{
			Hints.Add(TEXT("tests 改用 tests.status"));
		}
		if (Topics.Contains(TEXT("liveCoding")))
		{
			Hints.Add(TEXT("liveCoding 改用 livecoding.status"));
		}
		if (Hints.Num() == 0)
		{
			return FString();
		}
		return FString::Printf(TEXT("这些主题从 UELink 2.28.0 起不再推送，用 HTTP /rpc 查：%s"), *FString::Join(Hints, TEXT("；")));
	}
}

FUELinkStream& FUELinkStream::Get()
{
	static FUELinkStream Instance;
	return Instance;
}

TArray<FString> FUELinkStream::Features()
{
	// extEvents：订阅时可以带扩展的主题（forge.job、gt.record……），见协议文档「扩展插件」
	// selection：uelink.selection 事件（2.4）；luaDecl：uelink.luadecl 事件（2.5）；luaErrors：uelink.luaErrors 事件（2.4，编进 Lua 支持时才有）
	// editorReady：名片 ready 字段和 uelink.ready 事件（2.7）；jobs：job.* 操作和 uelink.job 事件（2.13）
	// umg.design / umg.render / umg.anims：控件蓝图的设计树、离屏预览、动画（2.17），网页按它判断桥接新旧
	// asset.preview：资源离屏预览（2.18）；bp.layout：bp.graph 的 layout 参数和 bp.outline 补的字段（2.18）
	TArray<FString> Out = {TEXT("extEvents"), TEXT("selection"), TEXT("luaDecl"), TEXT("editorReady"), TEXT("jobs"),
		TEXT("umg.design"), TEXT("umg.render"), TEXT("umg.anims"), TEXT("asset.preview"), TEXT("bp.layout")};
	if (FAgentPanelLua::IsCompiledIn())
	{
		Out.Add(TEXT("luaErrors"));
	}
	return Out;
}

// ---------------------------------------------------------------------------------------------------------------------
// 启停

void FUELinkStream::Start()
{
	if (Listener.IsValid() || IsRunningCommandlet() || !GIsEditor)
	{
		return;
	}
	// 端口 0：让系统挑空闲端口，挑到的写进名片
	FIPv4Endpoint Endpoint(FIPv4Address(127, 0, 0, 1), 0);
	Listener = MakeUnique<FTcpListener>(Endpoint, FTimespan::FromMilliseconds(100), false);
	Listener->OnConnectionAccepted().BindRaw(this, &FUELinkStream::OnConnection);
	Port = 0;
	for (int32 Attempt = 0; Attempt < 20 && Port == 0; ++Attempt)
	{
		if (FSocket* Socket = Listener->GetSocket())
		{
			Port = Socket->GetPortNo();
		}
		if (Port == 0)
		{
			FPlatformProcess::Sleep(0.01f);
		}
	}
	if (Port == 0)
	{
		UE_LOG(LogUELinkStream, Warning, TEXT("UELink：推送通道没有拿到本机端口"));
		Listener.Reset();
		return;
	}

	// 日志统一从 UELinkCore 的缓冲取；带 -NoAgentPanel 启动时 HTTP 服务不起、缓冲也没挂上，这里补挂（重复挂不会挂两次）
	FAgentPanelLog::Get().Attach();
	LogCursor = FAgentPanelLog::Get().LastSeq();

	FAutomationTestFramework& Framework = FAutomationTestFramework::Get();
	TestStartHandle = Framework.OnTestStartEvent.AddRaw(this, &FUELinkStream::OnTestStart);
	TestEndHandle = Framework.OnTestEndEvent.AddRaw(this, &FUELinkStream::OnTestEnd);

	ExtensionEventHandle = FAgentPanelBridge::Get().OnEvent().AddRaw(this, &FUELinkStream::OnExtensionEvent);

	PublishPort();
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FUELinkStream::Tick), 0.05f);
	UE_LOG(LogUELinkStream, Log, TEXT("UELink %s 推送通道：127.0.0.1:%d（协议 %d）"), UELINK_VERSION, Port, UELINK_STREAM_PROTOCOL);
}

void FUELinkStream::PublishPort()
{
	// 客户端只读名片里的 stream
	FAgentPanelBridge& Bridge = FAgentPanelBridge::Get();
	Bridge.SetCardField(TEXT("stream"), MakeShared<FJsonValueNumber>(Port));
	Bridge.SetCardField(TEXT("protocol"), MakeShared<FJsonValueNumber>(UELINK_STREAM_PROTOCOL));
	Bridge.SetCardField(TEXT("features"), MakeShared<FJsonValueArray>(UELinkStream::StringValues(Features())));
}

void FUELinkStream::Stop()
{
	if (TickHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
		TickHandle.Reset();
	}
	if (ExtensionEventHandle.IsValid())
	{
		FAgentPanelBridge::Get().OnEvent().Remove(ExtensionEventHandle);
		ExtensionEventHandle.Reset();
	}
	if (!Listener.IsValid())
	{
		return;
	}
	Listener.Reset();

	if (TestStartHandle.IsValid() || TestEndHandle.IsValid())
	{
		FAutomationTestFramework& Framework = FAutomationTestFramework::Get();
		Framework.OnTestStartEvent.Remove(TestStartHandle);
		Framework.OnTestEndEvent.Remove(TestEndHandle);
		TestStartHandle.Reset();
		TestEndHandle.Reset();
	}
	UnbindLiveCoding();

	ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	FSocket* Socket = nullptr;
	while (Pending.Dequeue(Socket))
	{
		Socket->Close();
		Sockets->DestroySocket(Socket);
	}
	for (FClient& Client : Clients)
	{
		Client.Socket->Close();
		Sockets->DestroySocket(Client.Socket);
	}
	Clients.Empty();
	for (FSubscriber& Sub : Subscribers)
	{
		Sub.Socket->Close();
		Sockets->DestroySocket(Sub.Socket);
	}
	Subscribers.Empty();
	FTestEvent Ignored;
	while (TestEvents.Dequeue(Ignored))
	{
	}
	Port = 0;
}

bool FUELinkStream::OnConnection(FSocket* Socket, const FIPv4Endpoint& Endpoint)
{
	// 监听线程：把套接字交给游戏线程
	Pending.Enqueue(Socket);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Tick（游戏线程）

bool FUELinkStream::Tick(float DeltaTime)
{
	ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	FSocket* NewSocket = nullptr;
	while (Pending.Dequeue(NewSocket))
	{
		NewSocket->SetNonBlocking(true);
		FClient Client;
		Client.Socket = NewSocket;
		Client.StartTime = FPlatformTime::Seconds();
		Clients.Add(MoveTemp(Client));
	}

	for (int32 i = Clients.Num() - 1; i >= 0; --i)
	{
		FClient& Client = Clients[i];
		uint8 Chunk[4096];
		int32 Read = 0;
		while (Client.Socket->Recv(Chunk, sizeof(Chunk), Read) && Read > 0)
		{
			Client.Buffer.Append(Chunk, Read);
		}

		const bool bHasLine = Client.Buffer.Find(static_cast<uint8>('\n')) != INDEX_NONE;
		const bool bTimedOut = FPlatformTime::Seconds() - Client.StartTime > 5.0;
		if (!bHasLine && !bTimedOut && Client.Buffer.Num() < 64 * 1024)
		{
			continue;
		}

		if (bHasLine)
		{
			bool bFound = false;
			const FString Line = FirstLine(Client.Buffer, bFound);
			bool bSubscribe = false;
			TArray<FString> Topics;
			const FString Response = Handle(Line, bSubscribe, Topics);
			if (bSubscribe)
			{
				// 订阅：连接留着，套接字转给订阅者列表
				FSubscriber& Sub = Subscribers.AddDefaulted_GetRef();
				Sub.Socket = Client.Socket;
				Sub.In = MoveTemp(Client.Buffer);
				ApplyTopics(Sub, Topics);
				Enqueue(Sub, Response);
				Clients.RemoveAt(i);
				UE_LOG(LogUELinkStream, Verbose, TEXT("UELink：订阅者连上（%d 个）"), Subscribers.Num());
				continue;
			}
			Reply(Client.Socket, Response);
		}
		Client.Socket->Close();
		Sockets->DestroySocket(Client.Socket);
		Clients.RemoveAt(i);
	}

	// 只在用得上（测试运行中、Live Coding 编译中）时才从缓冲拷行
	TArray<FAgentPanelLog::FEntry> Entries;
	if (bTestRunActive || bLiveCodingCompiling || bLiveCodingRequested)
	{
		int64 Dropped = 0;
		LogCursor = FAgentPanelLog::Get().EntriesSince(LogCursor, 20000, Entries, Dropped);
	}
	else
	{
		LogCursor = FAgentPanelLog::Get().LastSeq();
	}

	TickTests(Entries);
	TickLiveCoding(Entries);
	TickSubscribers();
	return true;
}

void FUELinkStream::Reply(FSocket* Socket, const FString& Json)
{
	FTCHARToUTF8 Utf8(*(Json + TEXT("\n")));
	int32 Sent = 0;
	Socket->SetNonBlocking(false);
	Socket->Send(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length(), Sent);
}

FString FUELinkStream::Handle(const FString& Line, bool& bOutSubscribe, TArray<FString>& OutTopics)
{
	bOutSubscribe = false;
	TSharedPtr<FJsonObject> Request;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Line);
	if (!FJsonSerializer::Deserialize(Reader, Request) || !Request.IsValid())
	{
		return UELinkStream::Result(false, TEXT("bad request"));
	}
	if (!TokenOk(Request))
	{
		return UELinkStream::Result(false, TEXT("bad token"));
	}

	FString Cmd;
	Request->TryGetStringField(TEXT("cmd"), Cmd);
	if (Cmd == TEXT("ping"))
	{
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetBoolField(TEXT("ok"), true);
		Obj->SetStringField(TEXT("project"), FApp::GetProjectName());
		Obj->SetStringField(TEXT("engine"), FEngineVersion::Current().ToString());
		Obj->SetNumberField(TEXT("protocol"), UELINK_STREAM_PROTOCOL);
		Obj->SetStringField(TEXT("plugin"), UELINK_VERSION);
		Obj->SetStringField(TEXT("name"), TEXT("UELink"));
		Obj->SetArrayField(TEXT("features"), UELinkStream::StringValues(Features()));
		return UELinkStream::ToJson(Obj);
	}

	if (Cmd == TEXT("subscribe"))
	{
		if (Subscribers.Num() >= UELinkStream::MaxSubscribers)
		{
			return UELinkStream::Result(false, TEXT("too many subscribers"));
		}
		bOutSubscribe = true;
		OutTopics = ReadTopics(Request);
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetBoolField(TEXT("ok"), true);
		Obj->SetNumberField(TEXT("protocol"), UELINK_STREAM_PROTOCOL);
		Obj->SetStringField(TEXT("plugin"), UELINK_VERSION);
		const FString Hint = RemovedTopicsHint(OutTopics);
		if (!Hint.IsEmpty())
		{
			Obj->SetStringField(TEXT("message"), Hint);
		}
		return UELinkStream::ToJson(Obj);
	}

	const FString Removed = RemovedCommandHint(Cmd);
	if (!Removed.IsEmpty())
	{
		return UELinkStream::Result(false, Removed);
	}

	// 旧 UEToVS 靠 "unknown command" 开头判断插件太旧，这句不能改
	return UELinkStream::Result(false, FString::Printf(TEXT("unknown command: %s"), *Cmd));
}

// ---------------------------------------------------------------------------------------------------------------------
// 触发 Live Coding（HTTP 的 livecoding 操作用）

bool FUELinkStream::TriggerLiveCoding(FString& Message, FString& Error)
{
#if AGENT_PANEL_LIVE_CODING
	ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME);
	if (LiveCoding == nullptr)
	{
		Error = TEXT("Live Coding module is not loaded");
		return false;
	}
	if (!LiveCoding->IsEnabledByDefault() && !LiveCoding->IsEnabledForSession())
	{
		Error = TEXT("Live Coding is disabled (Editor Preferences > Live Coding)");
		return false;
	}
	if (!LiveCoding->IsEnabledForSession())
	{
		LiveCoding->EnableForSession(true);
	}
	if (!LiveCoding->IsEnabledForSession())
	{
		Error = LiveCoding->GetEnableErrorText().ToString();
		return false;
	}
	if (LiveCoding->IsCompiling() || bLiveCodingRequested)
	{
		// 刚在编辑器里点了编译、下一次 Tick 还没来：先记成开始，客户端马上查 status 才不会读到上一次的结果
		if (!bLiveCodingCompiling && !bLiveCodingRequested)
		{
			BeginLiveCoding();
			bLiveCodingCompiling = true;
		}
		Message = TEXT("already compiling");
		return true;
	}
	BindLiveCoding();
	// 先记开始再触发：很快就编完的（没有改动）也不会漏掉，日志起点也在触发之前
	BeginLiveCoding();
	LiveCoding->Compile();
	bLiveCodingCompiling = LiveCoding->IsCompiling();
	bLiveCodingRequested = !bLiveCodingCompiling;
	LiveCodingRequestTime = FPlatformTime::Seconds();
	return true;
#else
	Error = TEXT("Live Coding is only available on Windows");
	return false;
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// 订阅

void FUELinkStream::ApplyTopics(FSubscriber& Sub, const TArray<FString>& Topics)
{
	Sub.ExtTopics.Reset();
	for (const FString& Topic : Topics)
	{
		if (Topic.Contains(TEXT(".")))
		{
			Sub.ExtTopics.Add(Topic);
		}
	}
}

void FUELinkStream::OnExtensionEvent(const FString& Topic, const TSharedRef<FJsonObject>& Event)
{
	// 先看有没有人要，没人订阅就不序列化（扩展可能每帧都推）
	bool bWanted = false;
	for (const FSubscriber& Sub : Subscribers)
	{
		bWanted |= !Sub.bDead && Sub.ExtTopics.Contains(Topic);
	}
	if (!bWanted)
	{
		return;
	}
	const TSharedRef<FJsonObject> Line = MakeShared<FJsonObject>();
	Line->SetStringField(TEXT("event"), Topic);
	for (const auto& Field : Event->Values)
	{
		const FString Key = UELINK_JSON_KEY(Field.Key);
		if (Key != TEXT("event"))
		{
			Line->SetField(Key, Field.Value);
		}
	}
	FString Json;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json);
	FJsonSerializer::Serialize(Line, Writer);
	for (FSubscriber& Sub : Subscribers)
	{
		if (Sub.ExtTopics.Contains(Topic))
		{
			Enqueue(Sub, Json);
		}
	}
}

void FUELinkStream::HandleSubscriberLine(FSubscriber& Sub, const FString& Line)
{
	TSharedPtr<FJsonObject> Request;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Line);
	if (!FJsonSerializer::Deserialize(Reader, Request) || !Request.IsValid() || !TokenOk(Request))
	{
		return;
	}
	FString Cmd;
	Request->TryGetStringField(TEXT("cmd"), Cmd);
	if (Cmd != TEXT("subscribe"))
	{
		return; // ping 走自己的连接
	}
	const TArray<FString> Topics = ReadTopics(Request);
	ApplyTopics(Sub, Topics);
	const TSharedRef<FJsonObject> Ack = MakeShared<FJsonObject>();
	Ack->SetStringField(TEXT("event"), TEXT("subscribed"));
	Ack->SetArrayField(TEXT("topics"), UELinkStream::StringValues(Topics));
	Enqueue(Sub, UELinkStream::ToJson(Ack));
}

void FUELinkStream::Enqueue(FSubscriber& Sub, const FString& JsonLine)
{
	if (Sub.bDead)
	{
		return;
	}
	FTCHARToUTF8 Utf8(*JsonLine);
	Sub.Out.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	Sub.Out.Add(static_cast<uint8>('\n'));
	if (Sub.Out.Num() - Sub.OutOffset > UELinkStream::HardOutCap)
	{
		// 客户端不读了：断开它，不让缓冲无限长
		Sub.bDead = true;
	}
}

void FUELinkStream::Flush(FSubscriber& Sub)
{
	ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	while (!Sub.bDead && Sub.OutOffset < Sub.Out.Num())
	{
		const int32 ToSend = FMath::Min(Sub.Out.Num() - Sub.OutOffset, 256 * 1024);
		int32 Sent = 0;
		if (!Sub.Socket->Send(Sub.Out.GetData() + Sub.OutOffset, ToSend, Sent))
		{
			if (Sockets->GetLastErrorCode() != SE_EWOULDBLOCK)
			{
				Sub.bDead = true;
			}
			break;
		}
		if (Sent <= 0)
		{
			break;
		}
		Sub.OutOffset += Sent;
	}
	if (Sub.OutOffset >= Sub.Out.Num())
	{
		Sub.Out.Reset();
		Sub.OutOffset = 0;
	}
	else if (Sub.OutOffset > 1024 * 1024)
	{
		Sub.Out.RemoveAt(0, Sub.OutOffset);
		Sub.OutOffset = 0;
	}
}

void FUELinkStream::TickSubscribers()
{
	ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	for (int32 i = Subscribers.Num() - 1; i >= 0; --i)
	{
		FSubscriber& Sub = Subscribers[i];
		if (!Sub.bDead)
		{
			uint8 Chunk[4096];
			int32 Read = 0;
			for (;;)
			{
				if (!Sub.Socket->Recv(Chunk, sizeof(Chunk), Read))
				{
					Sub.bDead = true; // 客户端关了（读到 0 字节）或套接字出错
					break;
				}
				if (Read <= 0)
				{
					break; // 暂时没数据
				}
				Sub.In.Append(Chunk, Read);
				if (Sub.In.Num() > 64 * 1024)
				{
					Sub.bDead = true;
					break;
				}
			}
		}
		while (!Sub.bDead)
		{
			bool bFound = false;
			const FString Line = FirstLine(Sub.In, bFound);
			if (!bFound)
			{
				break;
			}
			if (!Line.IsEmpty())
			{
				HandleSubscriberLine(Sub, Line);
			}
		}
		Flush(Sub);
		if (Sub.bDead)
		{
			Sub.Socket->Close();
			Sockets->DestroySocket(Sub.Socket);
			Subscribers.RemoveAt(i);
			UE_LOG(LogUELinkStream, Verbose, TEXT("UELink：订阅者断开（还剩 %d 个）"), Subscribers.Num());
		}
	}
}
