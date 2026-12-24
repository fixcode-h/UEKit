// 没保存的改动：列出来（asset.dirty）、存盘（asset.save）、放弃（asset.revert）。2.29.0 从 AgentPanelBridgeEditor.cpp 拆出来
#pragma once

#include "CoreMinimal.h"

namespace UELinkAssetSave
{
	void RegisterOps();
}
