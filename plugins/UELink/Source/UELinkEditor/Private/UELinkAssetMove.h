// 改名 / 移动（asset.rename）、删除（asset.delete）、撤回一步（asset.undo）。2.29.0 从 AgentPanelAssetOps.cpp 拆出来
#pragma once

#include "CoreMinimal.h"

namespace UELinkAssetMove
{
	void RegisterOps();
}
