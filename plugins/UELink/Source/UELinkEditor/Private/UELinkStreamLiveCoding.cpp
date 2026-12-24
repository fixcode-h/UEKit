// Live Coding：不管是谁触发的（面板的 Agent、编辑器里点按钮或按快捷键），都跟踪到结束（每 tick 只问一次 IsCompiling，很便宜），
// 把 LogLiveCoding 的输出、LiveCodingConsole 日志末尾的编译器输出和结果记下来给 livecoding.status。从 UEToVSLink 搬过来。
#include "UELinkStream.h"
#include "UELinkStreamJson.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Serialization/Archive.h"

#if AGENT_PANEL_LIVE_CODING
#include "ILiveCodingModule.h"
#endif

// 共用工具一律写全 UELinkStream::：单体构建（unity）会把同模块的 .cpp 拼在一起，别的文件的 using namespace 会漏进来

void FUELinkStream::BindLiveCoding()
{
#if AGENT_PANEL_LIVE_CODING
	if (bLiveCodingBound)
	{
		return;
	}
	if (ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME))
	{
		PatchCompleteHandle = LiveCoding->GetOnPatchCompleteDelegate().AddRaw(this, &FUELinkStream::OnLiveCodingPatchComplete);
		bLiveCodingBound = true;
	}
#endif
}

void FUELinkStream::UnbindLiveCoding()
{
#if AGENT_PANEL_LIVE_CODING
	if (bLiveCodingBound)
	{
		if (ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME))
		{
			LiveCoding->GetOnPatchCompleteDelegate().Remove(PatchCompleteHandle);
		}
		PatchCompleteHandle.Reset();
		bLiveCodingBound = false;
	}
#endif
}

void FUELinkStream::OnLiveCodingPatchComplete()
{
	bLiveCodingPatched = true;
}

FString FUELinkStream::FindLiveCodingConsoleLog() const
{
	// LiveCodingConsole 是单独的程序，它的 Saved 目录在哪取决于源码版还是安装版引擎：几处都看，取最新的
	const TCHAR* Relative = TEXT("Programs/LiveCodingConsole/Saved/Logs/LiveCodingConsole.log");
	const FString Candidates[] = {
		FPaths::Combine(FPaths::EngineDir(), Relative),
		FPaths::Combine(FPaths::EngineUserDir(), Relative),
		FPaths::Combine(FPaths::EngineVersionAgnosticUserDir(), Relative),
	};
	FString Best;
	FDateTime BestTime = FDateTime::MinValue();
	for (const FString& Candidate : Candidates)
	{
		const FDateTime Stamp = IFileManager::Get().GetTimeStamp(*Candidate);
		if (Stamp > BestTime)
		{
			BestTime = Stamp;
			Best = Candidate;
		}
	}
	return Best;
}

void FUELinkStream::ReadLiveCodingConsoleTail(TArray<FString>& OutLines) const
{
	if (LiveCodingConsolePath.IsEmpty())
	{
		return;
	}
	TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*LiveCodingConsolePath, FILEREAD_AllowWrite));
	if (!Reader.IsValid())
	{
		return;
	}
	const int64 Size = Reader->TotalSize();
	if (Size <= 0)
	{
		return;
	}
	uint8 Bom[2] = {0, 0};
	if (Size >= 2)
	{
		Reader->Serialize(Bom, 2);
	}
	const bool bUtf16 = Bom[0] == 0xFF && Bom[1] == 0xFE;

	int64 Start = LiveCodingConsoleStartBytes <= Size ? LiveCodingConsoleStartBytes : 0; // 日志轮转或被截短了：从头读
	Start = FMath::Max(Start, Size - UELinkStream::MaxConsoleTailBytes);
	if (bUtf16)
	{
		Start = FMath::Max<int64>(2, Start & ~static_cast<int64>(1));
	}
	const int64 Count = Size - Start;
	if (Count <= 0)
	{
		return;
	}
	TArray<uint8> Bytes;
	Bytes.SetNumUninitialized(static_cast<int32>(Count));
	Reader->Seek(Start);
	Reader->Serialize(Bytes.GetData(), Count);
	if (Reader->IsError())
	{
		return;
	}

	FString Text;
	if (bUtf16)
	{
		const int32 Chars = static_cast<int32>(Count / 2);
		Text.Reserve(Chars);
		const uint8* Data = Bytes.GetData();
		for (int32 i = 0; i < Chars; ++i)
		{
			Text.AppendChar(static_cast<TCHAR>(Data[i * 2] | (Data[i * 2 + 1] << 8)));
		}
	}
	else
	{
		FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
		Text = FString(Converted.Length(), Converted.Get());
	}

	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines);
	const int32 First = FMath::Max(0, Lines.Num() - UELinkStream::MaxConsoleTailLines);
	for (int32 i = First; i < Lines.Num(); ++i)
	{
		OutLines.Add(UELinkStream::Clip(Lines[i], UELinkStream::MaxMessageChars));
	}
}

void FUELinkStream::BeginLiveCoding()
{
	++LiveCodingSerial;
	bLiveCodingPatched = false;
	bLiveCodingSawError = false;
	LiveCodingHints.Reset();
	LiveCodingOutput.Reset();
	LiveCodingPhase = TEXT("compiling");
	LiveCodingResult.Reset();
	LiveCodingMessage.Reset();
	LiveCodingStart = FPlatformTime::Seconds();
	LiveCodingConsolePath = FindLiveCodingConsoleLog();
	LiveCodingConsoleStartBytes = LiveCodingConsolePath.IsEmpty() ? 0 : FMath::Max<int64>(0, IFileManager::Get().FileSize(*LiveCodingConsolePath));
}

TSharedPtr<FJsonObject> FUELinkStream::LiveCodingStatus() const
{
	TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
#if AGENT_PANEL_LIVE_CODING
	Out->SetBoolField(TEXT("available"), FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME) != nullptr);
#else
	Out->SetBoolField(TEXT("available"), false);
#endif
	Out->SetNumberField(TEXT("serial"), LiveCodingSerial);
	Out->SetStringField(TEXT("phase"), LiveCodingPhase);
	if (!LiveCodingResult.IsEmpty())
	{
		// success / failed / noChanges / cancelled / unknown
		Out->SetStringField(TEXT("result"), LiveCodingResult);
	}
	if (!LiveCodingMessage.IsEmpty())
	{
		Out->SetStringField(TEXT("message"), LiveCodingMessage);
	}
	const bool bRunning = bLiveCodingCompiling || bLiveCodingRequested;
	Out->SetNumberField(TEXT("durationMs"), bRunning ? (FPlatformTime::Seconds() - LiveCodingStart) * 1000.0 : LiveCodingDurationMs);
	Out->SetArrayField(TEXT("output"), UELinkStream::StringValues(LiveCodingOutput));
	return Out;
}

void FUELinkStream::TickLiveCoding(const TArray<FAgentPanelLog::FEntry>& Entries)
{
#if AGENT_PANEL_LIVE_CODING
	ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME);
	if (LiveCoding == nullptr)
	{
		return;
	}
	BindLiveCoding();
	const bool bCompiling = LiveCoding->IsCompiling();

	if (bCompiling && !bLiveCodingCompiling)
	{
		bLiveCodingCompiling = true;
		// 面板触发的在 TriggerLiveCoding 里已经记过开始；编辑器里点按钮、按快捷键触发的到这里才知道
		if (!bLiveCodingRequested)
		{
			BeginLiveCoding();
			// 这一 tick 的日志是在知道开始编译之前取的（Tick 里只在编译中才取），下一 tick 起才有 LogLiveCoding 的行
			return;
		}
		bLiveCodingRequested = false;
	}
	if (!bLiveCodingCompiling && !bLiveCodingRequested)
	{
		return;
	}

	for (const FAgentPanelLog::FEntry& Entry : Entries)
	{
		if (Entry.Category != FName(TEXT("LogLiveCoding")))
		{
			continue;
		}
		LiveCodingOutput.Add(Entry.Text);
		LiveCodingHints.Add(Entry.Text);
		bLiveCodingSawError |= Entry.Verbosity <= ELogVerbosity::Error;
	}

	if (bCompiling)
	{
		return;
	}
	bool bNeverStarted = false;
	if (bLiveCodingRequested)
	{
		// 触发了但一直没看到开始编：再等几秒，打上补丁了说明已经编完
		if (!bLiveCodingPatched && FPlatformTime::Seconds() - LiveCodingRequestTime < 10.0)
		{
			return;
		}
		bLiveCodingRequested = false;
		bNeverStarted = !bLiveCodingPatched;
	}

	// 编完了：编译器的输出在 Live Coding 控制台的日志里，不在编辑器日志里
	TArray<FString> Tail;
	if (LiveCodingConsolePath.IsEmpty())
	{
		// 这台机器第一次用 Live Coding：触发那一刻控制台程序还没建日志，编完再找一次（从头读）
		LiveCodingConsolePath = FindLiveCodingConsoleLog();
	}
	ReadLiveCodingConsoleTail(Tail);
	bool bTailError = false;
	for (const FString& Line : Tail)
	{
		bTailError |= Line.Contains(TEXT(": error ")) || Line.Contains(TEXT(": fatal error "));
	}
	LiveCodingOutput.Append(Tail);
	if (LiveCodingOutput.Num() > UELinkStream::MaxStatusOutputLines)
	{
		LiveCodingOutput.RemoveAt(0, LiveCodingOutput.Num() - UELinkStream::MaxStatusOutputLines);
	}

	FString Result = TEXT("unknown");
	FString Message;
	for (const FString& Hint : LiveCodingHints)
	{
		if (Hint.Contains(TEXT("No changes"), ESearchCase::IgnoreCase) || Hint.Contains(TEXT("No code changes"), ESearchCase::IgnoreCase))
		{
			Result = TEXT("noChanges");
			Message = Hint;
		}
		else if (Hint.Contains(TEXT("cancel"), ESearchCase::IgnoreCase))
		{
			Result = TEXT("cancelled");
			Message = Hint;
		}
		else if (Hint.Contains(TEXT("fail"), ESearchCase::IgnoreCase))
		{
			Result = TEXT("failed");
			Message = Hint;
		}
		else if (Hint.Contains(TEXT("succeeded"), ESearchCase::IgnoreCase) && Result == TEXT("unknown"))
		{
			Result = TEXT("success");
			Message = Hint;
		}
	}
	if (bLiveCodingPatched && Result != TEXT("failed"))
	{
		Result = TEXT("success");
	}
	if (bTailError || (bLiveCodingSawError && Result == TEXT("unknown")))
	{
		Result = TEXT("failed");
	}

	if (bNeverStarted && Result == TEXT("unknown") && Message.IsEmpty())
	{
		Message = TEXT("触发后 10 秒没看到 Live Coding 开始编译：看一下 Live Coding 的控制台窗口和 UE 的输出日志");
	}

	LiveCodingDurationMs = (FPlatformTime::Seconds() - LiveCodingStart) * 1000.0;
	LiveCodingPhase = TEXT("finished");
	LiveCodingResult = Result;
	LiveCodingMessage = Message;
	bLiveCodingCompiling = false;
	LiveCodingHints.Empty();
#endif
}
