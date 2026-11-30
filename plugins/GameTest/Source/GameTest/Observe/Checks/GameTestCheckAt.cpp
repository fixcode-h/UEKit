// Copyright Epic Games, Inc. All Rights Reserved.

#include "Components/SceneComponent.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Core/Script/GameTestRefs.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "GameFramework/Actor.h"
#include "Observe/Checks/GameTestCheck.h"
#include "Observe/Ref/GameTestRefResolve.h"

/**
 * 判断：对象实际在哪（2.10.0）`{"at": {"obj": "npc", "point": [x, y, z], "tol": 10, "base": "feet", "axes": "xyz"}}`。
 * 碰杯那次 Agent 只能自己写 Lua 读坐标，读成了中心点（和脚底差半个胶囊高），日志说摆好了、实际没动也没发现。
 * 这里直接读世界里的实际位置：`base` = feet（默认，碰撞体底部）/ center（Actor 原点）；`axes` = xy 时不比高度。
 * 引用命中多个时不挑：全部列出每个在哪、离目标多远（看得见的模型和逻辑对象可能是两个 Actor，由业务决定），让人看清对的是哪个。
 */
namespace GameTestCheckAtImpl
{
	struct FSpec
	{
		TSharedPtr<FJsonValue> Obj;
		FVector Point = FVector::ZeroVector;
		double Tol = 10.0;
		bool bFeet = true;
		bool bIgnoreZ = false;
	};

	bool ToPoint(const FGameTestValue& InValue, FVector& OutPoint)
	{
		if (InValue.Type == EGameTestValueType::Vector)
		{
			OutPoint = InValue.GetVector();
			return true;
		}
		if (const AActor* Actor = Cast<AActor>(InValue.GetObject()))
		{
			OutPoint = Actor->GetActorLocation();
			return true;
		}
		const TArray<FGameTestValue>& Items = InValue.GetArray();
		double C[3] = { 0.0, 0.0, 0.0 };
		if (Items.Num() == 3 && Items[0].TryNumber(C[0]) && Items[1].TryNumber(C[1]) && Items[2].TryNumber(C[2]))
		{
			OutPoint = FVector(C[0], C[1], C[2]);
			return true;
		}
		return false;
	}

	/** 对象的位置：Actor 按 base 取脚底或原点；场景组件取组件位置；别的（控件）没有世界位置。 */
	bool LocationOf(const UObject* InObject, bool bInFeet, FVector& OutLocation)
	{
		if (const AActor* Actor = Cast<AActor>(InObject))
		{
			OutLocation = Actor->GetActorLocation();
			if (bInFeet)
			{
				float Radius = 0.f;
				float HalfHeight = 0.f;
				Actor->GetSimpleCollisionCylinder(Radius, HalfHeight);
				OutLocation.Z -= HalfHeight;
			}
			return true;
		}
		if (const USceneComponent* Component = Cast<USceneComponent>(InObject))
		{
			OutLocation = Component->GetComponentLocation();
			return true;
		}
		return false;
	}

	double DistanceOf(const FVector& InA, const FVector& InB, bool bInIgnoreZ)
	{
		return bInIgnoreZ ? FVector::Dist2D(InA, InB) : FVector::Dist(InA, InB);
	}

	FString VecText(const FVector& InV)
	{
		return FString::Printf(TEXT("(%.0f, %.0f, %.0f)"), InV.X, InV.Y, InV.Z);
	}

	bool ReadSpec(const FJsonObject& InJson, FGameTestFlowContext& InContext, FSpec& OutSpec, FString& OutError)
	{
		const TSharedPtr<FJsonObject>* Spec = nullptr;
		if (!InJson.TryGetObjectField(TEXT("at"), Spec) || !Spec || !Spec->IsValid())
		{
			OutError = TEXT("at 写法不对");
			return false;
		}
		const FJsonObject& S = **Spec;
		OutSpec.Obj = S.TryGetField(TEXT("obj"));
		if (!ToPoint(GameTestRefs::EvalJson(S.TryGetField(TEXT("point")), InContext), OutSpec.Point))
		{
			OutError = TEXT("at.point 读不到（写 [x, y, z]、$变量或 =表达式）");
			return false;
		}
		if (S.HasField(TEXT("tol")) && !GameTestRefs::EvalJson(S.TryGetField(TEXT("tol")), InContext).TryNumber(OutSpec.Tol))
		{
			OutError = TEXT("at.tol 要是数字");
			return false;
		}
		FString Base;
		FString Axes;
		S.TryGetStringField(TEXT("base"), Base);
		S.TryGetStringField(TEXT("axes"), Axes);
		OutSpec.bFeet = !Base.Equals(TEXT("center"), ESearchCase::IgnoreCase);
		OutSpec.bIgnoreZ = Axes.Equals(TEXT("xy"), ESearchCase::IgnoreCase);
		return true;
	}

	class FCheckAt final : public IGameTestCheck
	{
	public:
		virtual FName GetKey() const override { return TEXT("at"); }
		virtual FString GetSummary() const override { return TEXT("对象实际在某个位置（容差内）"); }
		virtual bool Matches(const FJsonObject& InJson) const override { return InJson.HasField(TEXT("at")); }
		virtual bool UsesCompareKeys() const override { return false; }

		virtual const TArray<FString>& GetFields() const override
		{
			static const TArray<FString> Fields = { TEXT("at") };
			return Fields;
		}

		virtual void Validate(const FJsonObject& InJson, FGameTestDiagSink& InSink) const override
		{
			const TSharedPtr<FJsonObject>* Spec = nullptr;
			if (!InJson.TryGetObjectField(TEXT("at"), Spec) || !Spec || !Spec->IsValid())
			{
				InSink.Error(TEXT("bad_type"), TEXT("at 要写成对象 {obj, point, tol?, base?, axes?}"));
				return;
			}
			if (!(*Spec)->HasField(TEXT("obj")) || !(*Spec)->HasField(TEXT("point")))
			{
				InSink.Error(TEXT("bad_type"), TEXT("at 要写 obj（对象引用）和 point（[x, y, z]、$变量或 =表达式）"));
			}
			static const TArray<FString> Known = { TEXT("obj"), TEXT("point"), TEXT("tol"), TEXT("base"), TEXT("axes") };
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : (*Spec)->Values)
			{
				if (!Known.Contains(Pair.Key))
				{
					InSink.Error(TEXT("unknown_field"), FString::Printf(TEXT("at 不认 %s（只认 obj、point、tol、base、axes）"), *Pair.Key));
				}
			}
			FString Base;
			if ((*Spec)->TryGetStringField(TEXT("base"), Base) && Base != TEXT("feet") && Base != TEXT("center"))
			{
				InSink.Error(TEXT("bad_value"), TEXT("at.base 只能是 feet（碰撞体底部，默认）或 center（Actor 原点）"));
			}
			FString Axes;
			if ((*Spec)->TryGetStringField(TEXT("axes"), Axes) && Axes != TEXT("xy") && Axes != TEXT("xyz"))
			{
				InSink.Error(TEXT("bad_value"), TEXT("at.axes 只能是 xyz（默认）或 xy（不比高度）"));
			}
		}

		virtual void Evaluate(const FJsonObject& InJson, FGameTestFlowContext& InContext, FGameTestCheckResult& OutResult) const override
		{
			FSpec Spec;
			FString Error;
			if (!GameTestCheckAtImpl::ReadSpec(InJson, InContext, Spec, Error))
			{
				OutResult.Unresolved = Error;
				return;
			}
			const FGameTestRefResult Ref = GameTestRefResolve::Resolve(Spec.Obj, InContext);
			TArray<UObject*> Found;
			if (Ref.IsOk())
			{
				Found.Add(Ref.Get());
			}
			else
			{
				for (const FGameTestRefCandidate& Candidate : Ref.Matches)
				{
					if (UObject* Object = Candidate.Object.Get())
					{
						Found.Add(Object);
					}
				}
			}
			if (Found.Num() == 0)
			{
				OutResult.Unresolved = Ref.Error.IsEmpty() ? FString(TEXT("找不到对象")) : Ref.Error;
				return;
			}
			const FString Target = VecText(Spec.Point);
			if (Found.Num() > 1)
			{
				// 命中多个：全部列出来，不替人挑
				TArray<FString> Lines;
				for (const UObject* Object : Found)
				{
					FVector Location;
					Lines.Add(LocationOf(Object, Spec.bFeet, Location)
								  ? FString::Printf(TEXT("%s 在 %s，距 %.1f"), *GetNameSafe(Object), *VecText(Location), DistanceOf(Location, Spec.Point, Spec.bIgnoreZ))
								  : FString::Printf(TEXT("%s 没有世界位置"), *GetNameSafe(Object)));
				}
				OutResult.Unresolved = FString::Printf(TEXT("引用命中 %d 个，先确认要看哪个（加标识区分）：%s"), Found.Num(), *FString::Join(Lines, TEXT("；")));
				return;
			}
			FVector Location;
			if (!LocationOf(Found[0], Spec.bFeet, Location))
			{
				OutResult.Unresolved = FString::Printf(TEXT("%s 不是 Actor 或场景组件，没有世界位置"), *GetNameSafe(Found[0]));
				return;
			}
			const double Distance = DistanceOf(Location, Spec.Point, Spec.bIgnoreZ);
			OutResult.Actual = FGameTestValue::FromVector(Location);
			OutResult.bHolds = Distance <= Spec.Tol;
			OutResult.Say = FString::Printf(TEXT("%s 的%s在 %s，距目标 %s %.1f（容差 %.1f）"), *GetNameSafe(Found[0]), Spec.bFeet ? TEXT("脚底") : TEXT("原点"), *VecText(Location), *Target, Distance, Spec.Tol);
		}

		virtual FString Describe(const FJsonObject& InJson) const override
		{
			const TSharedPtr<FJsonObject>* Spec = nullptr;
			FGameTestTarget Target;
			if (InJson.TryGetObjectField(TEXT("at"), Spec) && Spec && Spec->IsValid())
			{
				Target.Obj = (*Spec)->TryGetField(TEXT("obj"));
			}
			return FString::Printf(TEXT("%s 在目标位置"), *Target.Describe());
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterCheckAt()
	{
		GameTestChecks::Get().Register(MakeShared<GameTestCheckAtImpl::FCheckAt>());
	}
}
