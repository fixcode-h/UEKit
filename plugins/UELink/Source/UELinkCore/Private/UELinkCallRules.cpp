// 哪些引擎函数不从 editor.call / call 直接调（2.29.0）。
// 存盘、删除、改名、换地图、编译蓝图这些面板有专门的操作：那边会先查没保存的修改、只读、谁在引用、编不编得过，
// P4 先签出，删除前留备份，做完记得下改了哪些。直接调引擎函数这些全绕过去了，而且大多撤不回来。
// 只拦「有别的路可走」或「一定会卡住编辑器」的，别的函数照常能调。
#include "UELinkWrite.h"
#include "UELinkWriteOps.h"

#include "CoreGlobals.h"
#include "UObject/Class.h"

namespace AgentPanel
{
	// 不用匿名命名空间：单体编译时和别的文件的同名小函数会撞
	namespace CallRules
	{
		struct FRule
		{
			/** 声明这个函数的类，逗号隔开；空是任何 C++ 类的静态函数。只写类名不引头文件：这些类在编辑器模块和插件里，不一定有 */
			const TCHAR* Classes;
			/** 函数名，逗号隔开，不分大小写；开头或结尾的 * 匹配任意文字 */
			const TCHAR* Names;
			const TCHAR* Instead;
		};

		const FRule GCallRules[] = {
			{TEXT("EditorAssetLibrary,EditorAssetSubsystem,EditorLoadingAndSavingUtils,EditorLevelLibrary,LevelEditorSubsystem"), TEXT("Save*"),
				TEXT("保存改用 ue_save（asset.save）：它会先编译蓝图、编不过不存，P4 项目先签出")},
			{TEXT("EditorAssetLibrary,EditorAssetSubsystem"), TEXT("Delete*"),
				TEXT("删除资源改用 ue_asset action=delete（asset.delete）：它先查谁在引用、文件是不是只读，留好备份再删；整个目录就先列出里面的资源，用 paths 一次删")},
			{TEXT("EditorAssetLibrary,EditorAssetSubsystem"), TEXT("ConsolidateAssets"),
				TEXT("合并资源会把引用方全部改掉再删掉被合并的，撤不回来：先把每个引用方改成要留下的那个，再用 ue_asset action=delete（asset.delete）删多余的")},
			{TEXT("EditorAssetLibrary,EditorAssetSubsystem,EditorUtilityLibrary,AssetTools,AssetToolsImpl"), TEXT("Rename*"),
				TEXT("改名、移动资源改用 ue_asset action=rename（asset.rename）：它先查引用方有没有没保存的修改、编不编得过，再动手；整个目录就先列出里面的资源，用 items 一次改")},
			{TEXT("EditorLoadingAndSavingUtils,EditorLevelLibrary,LevelEditorSubsystem"), TEXT("LoadMap*,LoadLevel"),
				TEXT("换地图改用 ue_editor action=open_map（editor.map）：当前关卡有没保存的修改时它会先说，不会一声不响丢掉")},
			{TEXT("EditorLoadingAndSavingUtils,EditorLevelLibrary,LevelEditorSubsystem"), TEXT("NewBlankMap,NewMapFromTemplate,NewLevel*"),
				TEXT("新建关卡会把当前打开的关卡换掉，没保存的修改会丢：请用户在编辑器里新建，建好后用 ue_editor action=open_map（editor.map）打开")},
			{TEXT("EditorLoadingAndSavingUtils"), TEXT("UnloadPackages,ReloadPackages"),
				TEXT("放弃没保存的修改改用 ue_asset action=revert（asset.revert）：里面有用户手动改的会先说")},
			{TEXT("EditorLevelLibrary,EditorActorSubsystem"), TEXT("DestroyActor*,DeleteSelectedActors"),
				TEXT("删关卡里的 Actor 改用 ue_editor action=destroy（editor.destroy）：能用 ue_undo 撤回")},
			{TEXT("EditorLevelUtils"), TEXT("RemoveLevel*,MoveActors*,MoveSelectedActors*"),
				TEXT("移除子关卡、把 Actor 搬到别的关卡会断掉引用、丢掉没保存的修改：请用户在编辑器的「关卡」窗口里做")},
			{TEXT("EditorLevelLibrary,LevelEditorSubsystem"), TEXT("EditorPlaySimulate,EditorRequestBeginPlay"),
				TEXT("开 PIE 改用 ue_editor action=pie_start（pie）：它先编译改过的蓝图，有编不过的会列出来，不会弹窗卡住")},
			{TEXT("EditorLevelLibrary,LevelEditorSubsystem"), TEXT("EditorEndPlay,EditorRequestEndPlay"),
				TEXT("停 PIE 改用 ue_editor action=pie_stop（pie）")},
			{TEXT("BlueprintEditorLibrary"), TEXT("CompileBlueprint*"),
				TEXT("编译蓝图改用 ue_compile（bp.compile）：它回错误列表，也不会顺手存盘")},
			{TEXT("BlueprintEditorLibrary"), TEXT("ReparentBlueprint,Remove*,Rename*,Replace*"),
				TEXT("改蓝图结构改用 ue_blueprint action=edit（bp.edit）：编不过会整批撤掉；它没有的操作请用户在编辑器里做")},
			{TEXT("PythonScriptLibrary"), TEXT("ExecutePython*"),
				TEXT("执行 Python 改用 ue_python（python.run）：它会记下改了哪些资源")},
			{TEXT("KismetSystemLibrary"), TEXT("BeginTransaction,EndTransaction,CancelTransaction"),
				TEXT("不用自己开事务：每次调用已经包在一个里面；开了没关上，编辑器之后的改动会全并进去")},
			{TEXT(""), TEXT("ExecuteConsoleCommand"), TEXT("执行控制台命令改用 ue_console（console）")},
			{TEXT(""), TEXT("QuitEditor,QuitGame"), TEXT("要停 PIE 用 ue_editor action=pie_stop；关编辑器由用户自己来，没保存的改动会丢")},
			{TEXT(""), TEXT("*WithDialog"), TEXT("它会弹出窗口等人点，编辑器会一直卡着：用不带 Dialog 的那个，或者请用户自己操作")},
			{TEXT("EditorDialogLibrary"), TEXT("*"), TEXT("它会弹出窗口等人点，编辑器会一直卡着：有话直接跟用户说")},
		};

		bool Hit(const TCHAR* List, const FString& Name)
		{
			TArray<FString> Items;
			FString(List).ParseIntoArray(Items, TEXT(","));
			return Items.ContainsByPredicate([&Name](const FString& One)
			{
				if (One.EndsWith(TEXT("*")))
				{
					return Name.StartsWith(One.LeftChop(1), ESearchCase::IgnoreCase);
				}
				return One.StartsWith(TEXT("*")) ? Name.EndsWith(One.RightChop(1), ESearchCase::IgnoreCase) : Name.Equals(One, ESearchCase::IgnoreCase);
			});
		}
	}

	FString UseInstead(const UFunction* Func)
	{
		// 打包的游戏、用编辑器程序跑的游戏进程里没有那些专门的操作，也没有要保护的资源
		if (!Func || !GIsEditor)
		{
			return FString();
		}
		// 按函数声明在哪个类看：从子类、从对象上调都一样
		const UClass* Owner = Func->GetOwnerClass();
		const FString Library = Owner ? Owner->GetName() : FString();
		const FString Name = Func->GetName();
		// 项目自己的蓝图里也常有叫 QuitGame 的函数，不写类名的只管 C++ 静态函数
		const bool bNativeStatic = Func->HasAnyFunctionFlags(FUNC_Static) && Func->HasAnyFunctionFlags(FUNC_Native);
		for (const CallRules::FRule& Rule : CallRules::GCallRules)
		{
			const bool bAnyClass = *Rule.Classes == 0;
			if ((bAnyClass ? bNativeStatic : CallRules::Hit(Rule.Classes, Library)) && CallRules::Hit(Rule.Names, Name))
			{
				return Rule.Instead;
			}
		}
		// 整表重填会释放所有行的内存，运行中的代码手里的行指针就成了野指针
		if (Library == TEXT("DataTableFunctionLibrary") && Name.StartsWith(TEXT("FillDataTable")) && WriteOps::PlayingInEditor())
		{
			return TEXT("正在 PIE，整表重填会释放运行中的代码正在用的行，编辑器可能崩：先 ue_editor action=pie_stop，或者只改值，用 ue_asset action=set（datatable.set）");
		}
		return FString();
	}
}
