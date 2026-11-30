// Copyright Epic Games, Inc. All Rights Reserved.

#include "Shot/GameTestFrameRing.h"

#include "Core/Flow/GameTestFlow.h"
#include "Core/GameTestClock.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunner.h"
#include "Core/GameTestTypes.h"
#include "Core/Run/GameTestRunObserver.h"
#include "GameTest.h"
#include "Integration/Live/GameTestLive.h"
#include "Observe/GameTestSlate.h"
#include "Observe/Overlay/GameTestClickMark.h"
#include "Shot/GameTestShot.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Widgets/SWidget.h"

namespace GameTestReplayImpl
{
	/** 一次 run 最多落几份回放：和失败证据的份数一样，onFail=continue 一路失败时不写几十个目录。 */
	constexpr int32 GReplayMaxDumps = 5;
	/** 连着截不到几次就停（窗口最小化、-nullrhi）：别每帧去试、每帧报错。 */
	constexpr int32 GReplayMaxErrors = 5;
	/** 回放 JPEG 的质量：只是看个大概，比实时预览低一点省内存。 */
	constexpr int32 GReplayQuality = 60;

	/** 屏幕绝对坐标 → 游戏视口里的 0–1；没有视口返回 false。 */
	bool ToViewport(const FVector2D& InScreen, FVector2D& OutNorm)
	{
		const TSharedPtr<SWidget> Viewport = GameTestSlate::GetGameViewportWidget();
		if (!Viewport.IsValid())
		{
			return false;
		}
		const FGeometry& Geometry = Viewport->GetCachedGeometry();
		const FVector2D Pos = FVector2D(Geometry.GetAbsolutePosition());
		const FVector2D Size = FVector2D(Geometry.GetAbsoluteSize());
		if (Size.X < 1.0 || Size.Y < 1.0)
		{
			return false;
		}
		OutNorm = (InScreen - Pos) / Size;
		return true;
	}

	const TCHAR* TouchStateName(FGameTestTouch::EState InState)
	{
		return InState == FGameTestTouch::EState::Succeeded ? TEXT("ok") : InState == FGameTestTouch::EState::Failed ? TEXT("failed") : TEXT("running");
	}

	TArray<TSharedPtr<FJsonValue>> Pair(const FVector2D& InValue)
	{
		return { MakeShared<FJsonValueNumber>(FMath::RoundToDouble(InValue.X * 1000.0) / 1000.0), MakeShared<FJsonValueNumber>(FMath::RoundToDouble(InValue.Y * 1000.0) / 1000.0) };
	}

	/**
	 * 失败前回放（M5）：run 期间按 fps 截游戏视口（含 UMG）存进环形缓冲，一步失败时把缓冲写成
	 * `<失败目录>/replay/frame-NN.jpg` + `frames.json`；通过的 run 只占内存，结束就丢。
	 * 截法和面板实时预览同一份（GameTestLiveFrame），画面没变时不重新压 JPEG、新帧共用上一帧的图。
	 */
	class FReplayObserver final : public IGameTestRunObserver
	{
	public:
		virtual FName GetKey() const override { return TEXT("replay"); }

		virtual void OnRunBegin(const FGameTestRunRequest& InRequest, const FGameTestRunner& InRunner) override
		{
			bEnabled = InRequest.bReplay;
			CurrentRunner = &InRunner;
			MaxWidth = FMath::Clamp(InRequest.ReplayMaxWidth, 160, 1920);
			Ring.Reset(InRequest.ReplayFps, InRequest.ReplaySeconds);
			RunStart = GameTestClock::Now();
			LastHash = 0;
			Errors = 0;
			Dumps = 0;
			LastClickSerial = GameTestClickMark::Last().Serial;
		}

		virtual void OnFrame(const FGameTestRunner& InRunner, double InNowSeconds) override
		{
			const FGameTestFlow* Flow = InRunner.GetFlow();
			if (!bEnabled || (Flow != nullptr && Flow->IsPaused()) || !Ring.IsDue(InNowSeconds - RunStart))
			{
				return;
			}
			Grab(InRunner, InNowSeconds);
		}

		virtual void OnStepFailed(FGameTestStepRecord& InOutRecord, const FGameTestStepFailure& InFailure) override
		{
			if (!bEnabled || Dumps >= GReplayMaxDumps || InFailure.StepDir.IsEmpty())
			{
				return;
			}
			// 失败那一刻补一帧：回放停在失败的画面上
			if (CurrentRunner != nullptr)
			{
				Grab(*CurrentRunner, GameTestClock::Now());
			}
			if (Ring.GetFrames().Num() == 0)
			{
				return;
			}
			++Dumps;
			Dump(InOutRecord, InFailure.StepDir);
		}

		virtual void OnRunEnd(FGameTestReport& InOutReport) override
		{
			// 通过的 run 不留：几 MB 的图只活到 run 结束
			Ring.Clear();
			CurrentRunner = nullptr;
		}

	private:
		void Grab(const FGameTestRunner& InRunner, double InNowSeconds)
		{
			CurrentRunner = &InRunner;
			if (Errors >= GReplayMaxErrors)
			{
				return;
			}
			FGameTestReplayFrame Frame;
			Frame.RunSeconds = InNowSeconds - RunStart;
			TArray64<uint8> Jpeg;
			uint32 Hash = 0;
			FString Error;
			if (!GameTestLiveFrame::CaptureJpeg(MaxWidth, GReplayQuality, LastHash, Jpeg, Frame.Width, Frame.Height, Hash, Error))
			{
				if (++Errors == GReplayMaxErrors)
				{
					UE_LOG(LogGameTest, Display, TEXT("失败前回放这次 run 不录了：%s"), *Error);
				}
				return;
			}
			Errors = 0;
			if (Jpeg.Num() == 0)
			{
				// 画面没变：共用上一帧的图，尺寸也照抄
				Frame.Jpeg = Ring.LastJpeg();
				if (!Frame.Jpeg.IsValid())
				{
					return;
				}
				Frame.Width = Ring.GetFrames().Last().Width;
				Frame.Height = Ring.GetFrames().Last().Height;
			}
			else
			{
				Frame.Jpeg = MakeShared<TArray64<uint8>>(MoveTemp(Jpeg));
			}
			LastHash = Hash;

			Frame.Step = InRunner.GetBanner().StepText;
			const GameTestClickMark::FMark& Click = GameTestClickMark::Last();
			if (Click.Serial != 0 && Click.Serial != LastClickSerial && ToViewport(Click.Screen, Frame.Click))
			{
				Frame.bClick = true;
				Frame.ClickKind = GameTestClickMark::KindText(Click.Kind);
			}
			LastClickSerial = Click.Serial;
			const FGameTestTouch& Touch = InRunner.GetTouch();
			if (Touch.Serial != 0 && Touch.bHasRect && ToViewport(Touch.Min, Frame.BoxMin) && ToViewport(Touch.Max, Frame.BoxMax))
			{
				Frame.bBox = true;
				Frame.BoxState = TouchStateName(Touch.State);
			}
			Ring.Push(MoveTemp(Frame));
		}

		void Dump(FGameTestStepRecord& InOutRecord, const FString& InStepDir) const
		{
			const FString Dir = FPaths::Combine(InStepDir, TEXT("replay"));
			IFileManager::Get().MakeDirectory(*Dir, /*Tree=*/true);
			const TArray<FGameTestReplayFrame>& Frames = Ring.GetFrames();
			const double FailAt = Frames.Last().RunSeconds;
			TArray<TSharedPtr<FJsonValue>> Items;
			TMap<const TArray64<uint8>*, FString> Written;
			for (int32 Index = 0; Index < Frames.Num(); ++Index)
			{
				const FGameTestReplayFrame& Frame = Frames[Index];
				if (!Frame.Jpeg.IsValid())
				{
					continue;
				}
				// 画面没变的帧共用一张图，只写一次
				FString* File = Written.Find(Frame.Jpeg.Get());
				if (File == nullptr)
				{
					const FString Name = FString::Printf(TEXT("frame-%02d.jpg"), Written.Num());
					if (!FFileHelper::SaveArrayToFile(*Frame.Jpeg, *FPaths::Combine(Dir, Name)))
					{
						continue;
					}
					File = &Written.Add(Frame.Jpeg.Get(), Name);
				}
				const TSharedPtr<FJsonObject> Item = MakeShared<FJsonObject>();
				Item->SetStringField(TEXT("file"), *File);
				// 离失败还有几秒（负数），回放条上写「-3.5 秒」
				Item->SetNumberField(TEXT("t"), FMath::RoundToDouble((Frame.RunSeconds - FailAt) * 100.0) / 100.0);
				Item->SetNumberField(TEXT("atMs"), FMath::RoundToDouble(Frame.RunSeconds * 1000.0));
				if (!Frame.Step.IsEmpty())
				{
					Item->SetStringField(TEXT("step"), Frame.Step);
				}
				if (Frame.bClick)
				{
					Item->SetArrayField(TEXT("click"), Pair(Frame.Click));
					Item->SetStringField(TEXT("clickKind"), Frame.ClickKind);
				}
				if (Frame.bBox)
				{
					Item->SetArrayField(TEXT("boxMin"), Pair(Frame.BoxMin));
					Item->SetArrayField(TEXT("boxMax"), Pair(Frame.BoxMax));
					Item->SetStringField(TEXT("boxState"), Frame.BoxState);
				}
				Items.Add(MakeShared<FJsonValueObject>(Item));
			}
			if (Items.Num() == 0)
			{
				return;
			}
			const TSharedPtr<FJsonObject> Index = MakeShared<FJsonObject>();
			Index->SetNumberField(TEXT("width"), Frames.Last().Width);
			Index->SetNumberField(TEXT("height"), Frames.Last().Height);
			Index->SetNumberField(TEXT("fps"), FMath::RoundToDouble(1.0 / Ring.Interval()));
			Index->SetArrayField(TEXT("frames"), Items);
			const FString IndexPath = FPaths::Combine(Dir, TEXT("frames.json"));
			FFileHelper::SaveStringToFile(GameTestJson::ToPrettyString(Index), *IndexPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

			const TSharedPtr<FJsonObject> Summary = MakeShared<FJsonObject>();
			Summary->SetStringField(TEXT("dir"), GameTestShot::ToProjectRelative(Dir));
			Summary->SetNumberField(TEXT("frames"), Items.Num());
			Summary->SetNumberField(TEXT("seconds"), FMath::RoundToDouble((FailAt - Frames[0].RunSeconds) * 10.0) / 10.0);
			if (!InOutRecord.Payload.IsValid())
			{
				InOutRecord.Payload = MakeShared<FJsonObject>();
			}
			InOutRecord.Payload->SetObjectField(TEXT("replay"), Summary);
		}

		FGameTestFrameRing Ring;
		const FGameTestRunner* CurrentRunner = nullptr;
		bool bEnabled = false;
		int32 MaxWidth = 640;
		double RunStart = 0.0;
		uint32 LastHash = 0;
		int32 Errors = 0;
		int32 Dumps = 0;
		int64 LastClickSerial = 0;
	};
}

namespace GameTestBuiltin
{
	void RegisterRunObserverReplay()
	{
		FGameTestRunObservers::Get().Register(MakeShared<GameTestReplayImpl::FReplayObserver>());
	}
}
