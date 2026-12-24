// 改蓝图的一步撤掉、重做以后，把编译重建过的默认值也带回去（2.29.0）。ue_undo 撤的和用户在编辑器里按 Ctrl+Z / Ctrl+Y 的都管：
// 引擎的撤销只还原记进事务的对象，类默认值、子蓝图和关卡实例上的值在编译时换成了新对象，光撤销回不来，生成的类也还是撤之前的
#pragma once

#include "CoreMinimal.h"
#include "UELinkBpDefaults.h"

namespace UELinkBp
{
	/** 改成功的一批留一份，只留最近几十批。Kept 是动手前的值（FEdit::KeptDefaults），这里再抄一份现在的，重做时用 */
	void KeepForUndo(const FString& TxId, UBlueprint* BP, const FDefaultsKept& Kept);
	/** UndoTx 撤完 TxId 之后调。没有要还原的返回 true；写不回去时返回 false 并在 Error 里列出来 */
	bool RestoreForUndo(const FString& TxId, FString& Error);
	/**
	 * 用户在编辑器里撤销或重做了一步（不知道是哪一步）时调：对照撤销栈找出是哪几批蓝图修改，下一帧重新编译并把默认值写回去。
	 * 不在撤销的当中做：那时引擎还在换对象。正在 PIE、正在拖动时等它结束再做
	 */
	void NoteUserUndo();
	/** 上面排着还没做的马上做掉：接着改、接着撤同一个蓝图之前调，不然晚一步的写回会盖掉新改的值 */
	void SettleUserUndo();
}
