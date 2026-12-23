// 推送通道协议的自动化测试（编辑器「会话前端 → 自动化」里的 UELink.Stream.Protocol）：直接喂请求看回执，不连端口、不起编译也不跑别的测试。
// 盯住三件事：去掉的旧命令要说清改用哪个、能力列表里不再报去掉的主题、旧客户端靠它判断的英文报错不能变。
#include "UELinkStream.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AgentPanelBridge.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

struct FUELinkStreamTestAccess
{
	/** Fields 是除令牌外的请求字段，例如 "cmd":"ping" */
	static TSharedPtr<FJsonObject> Send(const FString& Fields, const FString& Token)
	{
		bool bSubscribe = false;
		TArray<FString> Topics;
		const FString Reply = FUELinkStream::Get().Handle(FString::Printf(TEXT("{%s,\"token\":\"%s\"}"), *Fields, *Token), bSubscribe, Topics);
		TSharedPtr<FJsonObject> Out;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Reply);
		if (!FJsonSerializer::Deserialize(Reader, Out) || !Out.IsValid())
		{
			Out = MakeShared<FJsonObject>();
		}
		return Out;
	}

	static bool Ok(const TSharedPtr<FJsonObject>& Reply)
	{
		bool bOk = false;
		return Reply->TryGetBoolField(TEXT("ok"), bOk) && bOk;
	}

	static FString Message(const TSharedPtr<FJsonObject>& Reply)
	{
		FString Text;
		Reply->TryGetStringField(TEXT("message"), Text);
		return Text;
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUELinkStreamProtocolTest, "UELink.Stream.Protocol", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUELinkStreamProtocolTest::RunTest(const FString& Parameters)
{
	const FString Good = FAgentPanelBridge::Get().GetToken();
	if (Good.IsEmpty())
	{
		AddInfo(TEXT("这个进程没起 UELink 服务（没有令牌），跳过"));
		return true;
	}

	TestTrue(TEXT("令牌不对时拒绝"), FUELinkStreamTestAccess::Message(FUELinkStreamTestAccess::Send(TEXT("\"cmd\":\"ping\""), TEXT("x"))) == TEXT("bad token"));
	TestTrue(TEXT("ping 照常"), FUELinkStreamTestAccess::Ok(FUELinkStreamTestAccess::Send(TEXT("\"cmd\":\"ping\""), Good)));

	const TArray<FString> Features = FUELinkStream::Features();
	TestTrue(TEXT("能力里还有扩展事件"), Features.Contains(TEXT("extEvents")));
	for (const TCHAR* Gone : {TEXT("log"), TEXT("tests"), TEXT("liveCoding")})
	{
		TestFalse(FString::Printf(TEXT("能力里不再报 %s"), Gone), Features.Contains(Gone));
	}

	struct FRemoved
	{
		const TCHAR* Fields;
		const TCHAR* Op;
	};
	const FRemoved Removed[] = {
		{TEXT("\"cmd\":\"openAsset\",\"path\":\"/Game/A.A\""), TEXT("asset.open")},
		{TEXT("\"cmd\":\"browseAsset\",\"path\":\"/Game/A.A\""), TEXT("editor.select")},
		{TEXT("\"cmd\":\"liveCoding\""), TEXT("livecoding.status")},
		{TEXT("\"cmd\":\"runTests\",\"id\":\"r1\",\"filter\":\"\""), TEXT("tests.run")},
	};
	for (const FRemoved& Case : Removed)
	{
		const TSharedPtr<FJsonObject> Reply = FUELinkStreamTestAccess::Send(Case.Fields, Good);
		TestFalse(FString::Printf(TEXT("%s 不再执行"), Case.Fields), FUELinkStreamTestAccess::Ok(Reply));
		TestTrue(FString::Printf(TEXT("%s 说清改用 %s"), Case.Fields, Case.Op), FUELinkStreamTestAccess::Message(Reply).Contains(Case.Op));
	}
	TestTrue(TEXT("不认识的命令报错开头不变"), FUELinkStreamTestAccess::Message(FUELinkStreamTestAccess::Send(TEXT("\"cmd\":\"nope\""), Good)).StartsWith(TEXT("unknown command")));

	const TSharedPtr<FJsonObject> Old = FUELinkStreamTestAccess::Send(TEXT("\"cmd\":\"subscribe\",\"topics\":[\"log\",\"forge.job\"]"), Good);
	TestTrue(TEXT("带旧主题照样订阅成功"), FUELinkStreamTestAccess::Ok(Old));
	TestTrue(TEXT("回执说清 log 改用哪个"), FUELinkStreamTestAccess::Message(Old).Contains(TEXT("log.tail")));
	const TSharedPtr<FJsonObject> Now = FUELinkStreamTestAccess::Send(TEXT("\"cmd\":\"subscribe\",\"topics\":[\"forge.job\"]"), Good);
	TestTrue(TEXT("只订扩展主题没有提示"), FUELinkStreamTestAccess::Ok(Now) && FUELinkStreamTestAccess::Message(Now).IsEmpty());
	return true;
}

#endif
