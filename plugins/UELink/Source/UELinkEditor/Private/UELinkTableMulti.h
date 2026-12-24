// DataTable 改单元格和增删行（datatable.set / datatable.rows）。一次改多行（2.14.0）：row 给数组或通配符、或带 where
// （按别的列的值挑行）时，同一列改成同一个值，整批在一个编辑器事务里。
// 2.29.0 起都先在临时值上转换、转换得了才动表：写到一半才发现值不对时，表已经改花、还标了脏
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

class UDataTable;

namespace AgentPanel
{
	/** 这次 datatable.set 要不要按多行处理：row 是数组、带通配符，或给了 where */
	bool IsMultiRowSet(const TSharedPtr<FJsonObject>& A);
	/** 多行改：Out 写 count、rows（[{row, prev, value}]，多了只列前 200 行）、tx；一行都没挑中返回 false。dryRun 只算不写 */
	bool SetTableRows(UDataTable* DT, const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error);
	/** 改一格：Out 写 prev、value、tx。失败时什么都没变、不标脏、不留事务；dryRun 只算不写 */
	bool SetTableCell(UDataTable* DT, const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error);
	/** 增删行：action = add / remove / duplicate / rename（后两个要 to）。Out 写 tx；dryRun 只检查行在不在、名字重不重 */
	bool EditTableRows(UDataTable* DT, const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error);
}
