// 合并编译（unity build）下的重名检查。
// UBT 把同一个模块的几个 .cpp 拼成一个 Module.X.N.cpp 编：匿名命名空间里的名字在拼起来的整个文件里都看得见，
// 别的文件在函数里 `using namespace XxxImpl;` 再用同名的东西就会报「不明确的符号」（GameTest 2.0.0 的
// GameTestRpcVars.cpp 的 FGroup 和 GameTestRpcProps.cpp 的 GameTestRpcPropsImpl::FGroup 就是这样）。
// 哪些文件拼在一起随文件数变化，以前编过不代表以后编得过，所以按模块整体查：
// 匿名命名空间（或文件级 using 的命名空间）里的名字 ∩ 被 `using namespace` 的命名空间里的名字 = 不许有。
// 匿名命名空间里的变量也不许和模块里任何函数的局部变量、参数同名：拼起来后局部的遮住它，UE 把 C4459 当错误
// （GameTest 2.9.0 的 GameTestClock.cpp 的 Offset 和 GameTestRpc*.cpp 里的局部 Offset 就是这样）。
// 引擎头里的参数名也会撞（UELink 2.25.0 的 AgentPanelPerf.cpp 的 Capacity 在 UE 5.9 上撞了 MovieSceneComponentDebug.h 的参数），
// 引擎头查不全，所以匿名命名空间里的变量一律按 UE 全局变量的写法加 G 前缀（GMaxChars、GIsRecording），引擎的参数不会这样起名。
import { readFileSync } from 'node:fs'

const DECL =
  /^(?:template\s*<[^>]*>\s*)?(?:static\s+)?(?:constexpr\s+|const\s+|inline\s+)*(?:(?:struct|class|enum class|enum|using)\s+(\w+)|[\w:<>,*& ]+?[\s*&](\w+)\s*(?:\(|=|\[|;|\{))/

function strip(text) {
  return text
    .replace(/\/\*[\s\S]*?\*\//g, '')
    .replace(/\/\/[^\n]*/g, '')
    .replace(/"(?:\\.|[^"\\\n])*"/g, '""')
}

/** 命名空间体里最外层声明的名字；vars 给了时把其中的变量（不是函数、类型）另记一份 */
function topNames(body, vars) {
  const out = new Set()
  let depth = 0
  let line = ''
  const take = (s) => {
    const m = DECL.exec(s.replace(/\s+/g, ' ').trim())
    const name = m && (m[1] ?? m[2])
    if (name) out.add(name)
    if (vars && m?.[2] && !/\(\s*$/.test(m[0]) && !/^(?:return|using|typedef|friend|namespace)\b/.test(m[0])) vars.add(m[2])
  }
  for (const ch of body) {
    if (ch === '{') {
      if (depth === 0) take(line + '{')
      depth++
      line = ''
    } else if (ch === '}') {
      depth--
      line = ''
    } else if (ch === ';' && depth === 0) {
      take(line + ';')
      line = ''
    } else if (depth === 0) line += ch
  }
  return out
}

// 引擎在全局作用域定义的常见类型名。插件自己在命名空间里起了同名类型、别处再 `using namespace` 进来用，
// 名字查找会撞上引擎的那个（GameTest 2.0.1 的 GameTestRpcHighlightImpl::FBox 被当成 UE::Math::TBox<double>）。
// 局部（函数里）的同名类型不算：局部作用域先找到自己的。
export const ENGINE_NAMES = new Set(
  (
    'FBox FBox2D FBoxSphereBounds FSphere FPlane FRay FVector FVector2D FVector3f FVector4 FRotator FQuat FTransform FMatrix ' +
    'FIntPoint FIntRect FIntVector FColor FLinearColor FName FString FText FGuid FDateTime FTimespan FFrame FField FFieldPath ' +
    'FProperty FKey FKeyEvent FPointerEvent FInputChord FReply FGeometry FMargin FSlateRect FSlateBrush FSlateColor FSlateFontInfo ' +
    'FWidgetPath FArrangedWidget FArrangedChildren FHitResult FTimerHandle FDelegateHandle FSoftObjectPath FSoftClassPath ' +
    'FTopLevelAssetPath FAssetData FJsonObject FJsonValue FArchive FOutputDevice FMemory FCrc FPaths FParse FApp FCommandLine ' +
    'FPlatformTime FCriticalSection FScopeLock FEvent FRunnable FRunnableThread FTSTicker FTicker FSocket FViewport FCanvas ' +
    'FSceneView FObjectInitializer FStructOnScope FCoreStyle FAppStyle FTextBlockStyle FButtonStyle FCheckBoxStyle ' +
    'FEdGraphPinType FPropertyChangedEvent FEditPropertyChain FInstancedStruct FInstancedPropertyBag FLatentActionInfo ' +
    'FTableRowBase FKeyHandle FRichCurve FFloatRange FInt32Range FColorList FCurveSequence FAnimNotifyEvent FScriptDelegate'
  ).split(' ')
)

/** files：同一个模块的 .cpp（绝对路径）；rel：显示用的相对路径。返回冲突说明 */
export function findUnityClashes(files, rel) {
  const local = new Map() // 名字 → 文件（匿名命名空间、文件级 using 的命名空间）
  const used = new Map() // 名字 → 文件（函数里 using 的命名空间）
  const anonVars = new Map() // 变量名 → 文件（匿名命名空间里的变量）
  const add = (map, name, file) => map.set(name, [...(map.get(name) ?? []), file])
  const sources = []
  for (const f of files) {
    const src = strip(readFileSync(f, 'utf8'))
    sources.push([f, src])
    const fileUsing = new Set([...src.matchAll(/^using namespace (\w+);/gm)].map((m) => m[1]))
    const anyUsing = new Set([...src.matchAll(/using namespace (\w+);/g)].map((m) => m[1]))
    for (const m of src.matchAll(/^namespace(?:[ \t]+(\w+))?\s*\{/gm)) {
      let i = m.index + m[0].length
      let depth = 1
      const start = i
      while (depth && i < src.length) {
        if (src[i] === '{') depth++
        else if (src[i] === '}') depth--
        i++
      }
      const ns = m[1]
      const vars = new Set()
      const names = topNames(src.slice(start, i - 1), ns ? undefined : vars)
      for (const v of vars) add(anonVars, v, rel(f))
      const target = !ns || fileUsing.has(ns) ? local : anyUsing.has(ns) ? used : null
      if (target) for (const n of names) add(target, n, rel(f))
    }
  }
  const out = []
  for (const [name, at] of anonVars)
    if (!/^G[A-Z]/.test(name)) out.push(`${name}：${at.join('、')} 匿名命名空间里的变量要加 G 前缀（G${name.replace(/^b(?=[A-Z])/, 'Is')}），免得撞上引擎头里的同名参数（C4459）`)
  // 局部变量、参数：缩进过的行里「类型 名字 =/;/{/,/)」（类型至少一个词、和名字在同一行，排除 return 这类语句；模板实参里的逗号不认）
  for (const [name, at] of anonVars) {
    const re = new RegExp(`(?:^[ \\t]+(?:const[ \\t]+)?|[(,][ \\t]*(?:const[ \\t]+)?)(?!return\\b|delete\\b|else\\b)[A-Za-z_][\\w:<>]*[ \\t*&]+${name}\\s*(?:=|;|\\{|,|\\)|\\[)`, 'gm')
    // 匿名命名空间里那一行本身也长这样，按声明次数扣掉
    const hit = sources.flatMap(([f, src]) => [...src.matchAll(re)].map(() => rel(f)))
    const extra = [...hit]
    for (const f of at) extra.splice(extra.indexOf(f), extra.indexOf(f) < 0 ? 0 : 1)
    if (extra.length) out.push(`${name}：${at.join('、')} 匿名命名空间里的变量 和 ${[...new Set(extra)].join('、')} 里的局部变量或参数同名（拼起来编译时 C4459）`)
  }
  for (const map of [local, used])
    for (const [name, at] of map)
      if (ENGINE_NAMES.has(name)) out.push(`${name}：${[...new Set(at)].join('、')} 里的 ${name} 和引擎的全局类型同名`)
  for (const [name, at] of local) {
    const other = used.get(name)?.filter((f) => !at.includes(f))
    if (other?.length) out.push(`${name}：${at.join('、')} 的匿名命名空间 和 ${other.join('、')} 里 using 的命名空间`)
  }
  return out
}
