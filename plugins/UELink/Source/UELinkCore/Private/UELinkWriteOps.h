// 会改东西的两个通用操作：set（改属性）、call（调函数）。2.29.0 从 AgentPanelRuntimeOps.cpp 拆出来
#pragma once

class FAgentPanelBridge;

namespace AgentPanel
{
	void RegisterWriteOps(FAgentPanelBridge& Bridge);

	namespace WriteOps
	{
		/** 编辑器里正在跑 PIE（UELinkCore 不依赖 UnrealEd，按世界类型看） */
		bool PlayingInEditor();
	}
}
