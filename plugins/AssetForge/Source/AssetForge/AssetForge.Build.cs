// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;

/**
 * AssetForge：配置驱动的资产管道。界面在 Agent 面板网页上，操作经 UELink 的 /rpc 调用（forge.*）。
 *
 * 这是一个 Editor 模块——它依赖 UMGEditor（`UWidgetBlueprint` 住在 Editor/UMGEditor），
 * 而 UMGEditor 只在 Editor target 下存在。插件 uplugin 里因此声明 Type = Editor，
 * 不靠每个文件里的 #if WITH_EDITOR 兜底。
 */
public class AssetForge : ModuleRules
{
	public AssetForge(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		// Public：出现在本模块对外头文件签名里的模块。
		// Json / JsonUtilities 是因为契约层直接持有 TSharedPtr<FJsonObject>——
		// 测试模块要 include 这些头文件，所以必须放 Public 侧（判据见 ue-architecture-standards §3）。
		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"Json",
			"JsonUtilities",
			// Settings/AssetForgeSettings.h 是公开头（测试引用它），它继承 UDeveloperSettings。
			"DeveloperSettings",
		});

		// UELinkCore：操作挂到 UELink 的 /rpc 上（FAgentPanelBridge），不自己开 HTTP 服务。
		PrivateDependencyModuleNames.Add("UELinkCore");

		// Private：只在 .cpp 内部使用。
		// UnrealEd 提供 FKismetEditorUtilities（蓝图创建与编译）、AssetTools 提供 IAssetTools，
		// UMG 提供 UWidgetTree/UPanelWidget，UMGEditor 提供 UWidgetBlueprint。
		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"UnrealEd",
			"UMG",
			"UMGEditor",
			"AssetTools",
			// AssetRegistry：列出未纳管资产、按注册表判类型（不加载资产）。
			"AssetRegistry",
			// AIModule：行为树的 UBehaviorTree / UBTCompositeNode 都在这里。
			"AIModule",
			// Slate / SlateCore：内容浏览器右键菜单（FMenuBuilder）和完成通知（SNotificationList）。
			"Slate",
			"SlateCore",
			// EditorSubsystem：资产健康检查走 UEditorValidatorSubsystem。
			"EditorSubsystem",
			// ContentBrowser：内容浏览器资产的右键菜单扩展（FAssetForgeAssetMenu 的注册点）。
			"ContentBrowser",
			// DataValidation：资产健康检查的通用路径——对所有资产类型跑编辑器验证器
			// （错误与警告都要，见 Core/ForgeAssetHealth.cpp）。
			"DataValidation",
			// MovieScene / MovieSceneTracks：UMG 动画的生成——UMovieScene、属性轨道
			// 与 float 通道（UMovieSceneFloatTrack/Section）都在这里
			//（margin 轨道与 UWidgetAnimation 本身在 UMG 模块，已在上方）。
			"MovieScene",
			"MovieSceneTracks",
			// Projects：IPluginManager 找插件自己的目录，安装插件自带的示例（Service/ForgeSamples.cpp）。
			"Projects",
		});

		// 本模块按层建子目录（Core/ Registry/ State/ Service/ Settings/ Integration/ Kinds/<Kind>/）。
		// UBT 不会自动把模块根加进 include 路径——
		// 不加这一行，跨子目录的 #include "Core/ForgeDoc.h" 会报 C1083。
		PublicIncludePaths.Add(ModuleDirectory);
	}
}
