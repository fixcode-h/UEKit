// 头文件里命名空间下导出（XXX_API）的自由函数，要有 .cpp 在同名命名空间里（或写全名 `命名空间::函数`）实现。
// 编译期查不出来，链接时才报 LNK2019「无法解析的外部符号」（GameTest 2.9.3 批量给匿名命名空间变量加 G 前缀时
// 把 `namespace GameTestRefs` 也改成了 `GGameTestRefs`，各处调用全部链接失败）。
import { readFileSync } from 'node:fs'

const strip = (text) =>
  text
    .replace(/\/\*[\s\S]*?\*\//g, '')
    .replace(/\/\/[^\n]*/g, '')
    .replace(/"(?:\\.|[^"\\\n])*"/g, '""')

/** files：插件的源文件（绝对路径）；rel：显示用的相对路径。返回缺实现的说明 */
export function findMissingApiDefs(files, rel) {
  const headers = files.filter((f) => f.endsWith('.h'))
  const cpps = files.filter((f) => f.endsWith('.cpp'))
  const cppText = cpps.map((f) => strip(readFileSync(f, 'utf8'))).join('\n')
  // 只留顶格的行：全名定义从行首写起，函数体里的调用都有缩进
  const topLevel = cppText.replace(/^[ \t]+[^\n]*/gm, '')
  const defined = new Set([...cppText.matchAll(/^\s*namespace\s+(\w+)\s*\{/gm)].map((m) => m[1]))
  const out = []
  for (const h of headers) {
    const text = strip(readFileSync(h, 'utf8'))
    for (const m of text.matchAll(/^namespace\s+(\w+)\s*\{([\s\S]*?)^\}/gm)) {
      const [, ns, body] = m
      // 只看导出的自由函数声明（以分号结尾，不是 inline 定义）
      const fns = [...body.matchAll(/\b\w+_API\b[^;{}()]*?\b(\w+)\s*\([^;{}]*\)\s*;/g)].map((x) => x[1])
      if (!fns.length || defined.has(ns)) continue
      // 写全名的定义从行首开始（`返回类型 命名空间::函数(`）；调用处前面有缩进、`=`、`(` 或 return，不算
      const missing = fns.filter((fn) => !new RegExp(`^(?!return\\b)[\\w:<>,&* \\t]*?\\b${ns}::${fn}\\s*\\(`, 'm').test(topLevel))
      if (missing.length) out.push(`${rel(h)} 的 namespace ${ns} 声明了 ${missing.join('、')}，但没有 .cpp 实现（链接时会报 LNK2019）`)
    }
  }
  return out
}
