// 用到 <插件>Compat.h 里东西的文件，自己要（直接或经插件自己的头）include 它。
// 合并编译（unity build）时同一组里别的 .cpp 先 include 过，漏写也编得过；文件一多分组一变就报「未声明的标识符」
// （GameTest 2.9.1 的 GameTestApiGlobal.cpp 用 FStringOutputDevice 却没 include GameTestCompat.h，在别的项目里 C2065）。
// Compat 头里的宏、inline 函数自动认；它替别人 include 进来的类型写在 `// compat-provides: 名字 名字` 一行里。
import { readFileSync } from 'node:fs'
import path from 'node:path'

const strip = (text) =>
  text
    .replace(/\/\*[\s\S]*?\*\//g, '')
    .replace(/\/\/[^\n]*/g, '')
    .replace(/"(?:\\.|[^"\\\n])*"/g, '""')

function symbolsOf(text) {
  const out = new Set()
  for (const m of text.matchAll(/^\s*#\s*define\s+(\w+)/gm)) out.add(m[1])
  for (const m of text.matchAll(/^\s*(?:inline|FORCEINLINE)\b[^(;{]*?\b(\w+)\s*\(/gm)) out.add(m[1])
  for (const m of text.matchAll(/\/\/\s*compat-provides:\s*([\w ]+)/g)) for (const n of m[1].trim().split(/\s+/)) out.add(n)
  // 只是兜底的（`#ifndef X` 下再 define X，正主在 Build.cs 的 PublicDefinitions）不算：不 include 也有定义
  for (const m of text.matchAll(/^\s*#\s*ifndef\s+(\w+)\s*\n\s*#\s*define\s+\1\b/gm)) out.delete(m[1])
  // 头文件保护宏不算
  for (const n of [...out]) if (/_H(_|$)|^UE_INLINE/.test(n)) out.delete(n)
  return out
}

/** files：插件的源文件（绝对路径）；rel：显示用的相对路径。返回漏 include 的说明 */
export function findCompatMisses(files, rel) {
  const src = files.filter((f) => /\.(h|cpp)$/.test(f))
  const compats = src.filter((f) => /Compat\.h$/.test(f))
  if (!compats.length) return []
  const raw = new Map(src.map((f) => [f, readFileSync(f, 'utf8')]))
  const byBase = new Map(src.map((f) => [path.basename(f), f]))
  const includes = new Map(
    src.map((f) => [
      f,
      [...raw.get(f).matchAll(/^\s*#\s*include\s+"([^"]+)"/gm)].map((m) => byBase.get(path.basename(m[1]))).filter(Boolean),
    ]),
  )
  // 经插件自己的头间接 include 也算
  const reaches = (f, target, seen = new Set()) => {
    if (seen.has(f)) return false
    seen.add(f)
    return includes.get(f).some((g) => g === target || reaches(g, target, seen))
  }
  const out = []
  for (const compat of compats) {
    const syms = symbolsOf(raw.get(compat))
    if (!syms.size) continue
    const re = new RegExp(`\\b(${[...syms].join('|')})\\b`)
    for (const f of src) {
      if (f === compat) continue
      const m = re.exec(strip(raw.get(f)))
      if (m && !reaches(f, compat)) out.push(`${rel(f)} 用了 ${m[1]}，但没有 include ${path.basename(compat)}`)
    }
  }
  return out
}
