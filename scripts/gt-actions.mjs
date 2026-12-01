// GameTest 的动作清单从 C++ 登记表生成（不手抄）：MakeBuiltinActions() 和各可选模块的 GameTestActions::Register({...})。
// 用途两个：
// 1. check.mjs 核对 docs/game-test.md 的动作表和登记表一致（动作名、字段），文档不会和代码脱节；
// 2. 写 docs/game-test-actions.json，Agent 面板的 UE 插件把它和三份 GameTest 文档一起打包，
//    让 Agent 在编辑器没开时也能 `ue_gametest look what=docs` / `what=actions` 查写法，不去翻插件源码。
// 只用 Node 自带模块（CI 不 npm install）。node scripts/gt-actions.mjs --write 重写 JSON。
import { readFileSync, writeFileSync } from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'
import { walk } from './lib.mjs'

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..')
const GT = path.join(ROOT, 'plugins', 'GameTest')
export const ACTIONS_JSON = path.join(ROOT, 'docs', 'game-test-actions.json')
const DOC = path.join(ROOT, 'docs', 'game-test.md')

/** C++ 字符串字面量（只认 TEXT("…")）→ JS 字符串 */
const unescape = (s) => s.replace(/\\(["\\nt])/g, (_, c) => ({ n: '\n', t: '\t' })[c] ?? c)
const LIT = String.raw`TEXT\("((?:\\.|[^"\\])*)"\)`
// { TEXT("名"), TEXT("字段"), 要target, 仅编辑器, TEXT("说明") ...
const ENTRY = new RegExp(String.raw`\{\s*${LIT}\s*,\s*${LIT}\s*,\s*(true|false)\s*,\s*(true|false)\s*,\s*${LIT}`, 'g')

/** 登记表 → [{name, params, target?, editorOnly?, module, summary}]，顺序 = 主模块在前、再按模块目录名 */
export function readActions() {
  const files = walk(path.join(GT, 'Source')).filter((f) => f.endsWith('.cpp') && !/[\\/]GameTestTests[\\/]/.test(f))
  const out = []
  for (const f of files) {
    const text = readFileSync(f, 'utf8')
    const isMain = /[\\/]Core[\\/]GameTestAction\.cpp$/.test(f)
    if (!isMain && !text.includes('GameTestActions::Register(')) continue
    const module = path.relative(path.join(GT, 'Source'), f).split(path.sep)[0]
    // 看得见的动作（2.15.0，步间隔只停在它们后面）：主模块在 MarkVisibleBuiltins 的名单里，可选模块在登记处写 /*bVisible=*/true
    const mainVisible = isMain
      ? new Set([...(text.match(/MarkVisibleBuiltins[\s\S]*?Visible\s*=\s*\{([\s\S]*?)\};/)?.[1] ?? '').matchAll(new RegExp(LIT, 'g'))].map((x) => unescape(x[1])))
      : new Set()
    for (const m of text.matchAll(ENTRY)) {
      const [, name, params, target, editorOnly, summary] = m
      const rest = text.slice(m.index, text.indexOf('}', m.index + m[0].length) + 1)
      const visible = mainVisible.has(unescape(name)) || rest.includes('/*bVisible=*/true')
      out.push({
        name: unescape(name),
        params: params ? params.split(',').map((x) => x.trim()).filter(Boolean) : [],
        ...(target === 'true' ? { target: true } : {}),
        ...(editorOnly === 'true' ? { editorOnly: true } : {}),
        ...(visible ? { visible: true } : {}),
        module,
        summary: unescape(summary),
      })
    }
  }
  const rank = (a) => (a.module === 'GameTest' ? 0 : 1)
  return out.sort((a, b) => rank(a) - rank(b) || (rank(a) ? a.module.localeCompare(b.module) : 0))
}

/** 公共字段（每个动作都收）：GameTestActions::GetCommonParams() */
export function readCommonParams() {
  const text = readFileSync(path.join(GT, 'Source', 'GameTest', 'Core', 'GameTestAction.cpp'), 'utf8')
  const body = text.match(/GetCommonParams\(\)\s*\{[\s\S]*?Common\s*=\s*\{([\s\S]*?)\};/)?.[1] ?? ''
  return [...body.replace(/\/\/[^\n]*/g, '').matchAll(new RegExp(LIT, 'g'))].map((m) => unescape(m[1]))
}

const version = () => JSON.parse(readFileSync(path.join(GT, 'GameTest.uplugin'), 'utf8')).VersionName

export const buildJson = () =>
  `${JSON.stringify({ plugin: 'GameTest', version: version(), common: readCommonParams(), actions: readActions() }, null, 2)}\n`

/** docs/game-test.md「## 动作」下的表：{动作: 字段[]} */
function docActions() {
  const text = readFileSync(DOC, 'utf8')
  // 只认「| 动作 | 字段 |」开头的那一张表：同一节后面还有移动、阻挡界面这些字段表
  const sec = text.split(/^\|\s*动作\s*\|\s*字段\s*\|[^\n]*\n/m)[1] ?? ''
  const table = sec.slice(0, sec.search(/^(?!\|)/m) >>> 0)
  const rows = new Map()
  for (const line of table.split('\n')) {
    const m = line.match(/^\|\s*`([^`]+)`\s*\|([^|]*)\|/)
    if (!m) continue
    rows.set(m[1], [...m[2].matchAll(/`([^`]+)`/g)].map((x) => x[1]))
  }
  return rows
}

/** 文档和登记表对不上的地方（check.mjs 用）；JSON 不是最新也算 */
export function findActionDocDrift() {
  const out = []
  const doc = docActions()
  const code = readActions()
  for (const a of code) {
    const row = doc.get(a.name)
    if (!row) {
      out.push(`docs/game-test.md 的动作表缺 \`${a.name}\`（${a.module} 登记了，字段 ${a.params.join(', ') || '—'}）`)
      continue
    }
    const miss = a.params.filter((p) => !row.includes(p))
    const extra = row.filter((p) => !a.params.includes(p))
    if (miss.length || extra.length)
      out.push(
        `docs/game-test.md 动作 \`${a.name}\` 的字段和登记表不一致：${miss.length ? `缺 ${miss.join(', ')}` : ''}${miss.length && extra.length ? '；' : ''}${extra.length ? `多了 ${extra.join(', ')}` : ''}`,
      )
  }
  const names = new Set(code.map((a) => a.name))
  for (const name of doc.keys()) if (!names.has(name)) out.push(`docs/game-test.md 的动作表有 \`${name}\`，但代码里没登记（删掉或改成现在的名字）`)
  let json = ''
  try {
    json = readFileSync(ACTIONS_JSON, 'utf8')
  } catch {}
  if (json !== buildJson()) out.push('docs/game-test-actions.json 不是最新的：跑 node scripts/gt-actions.mjs --write')
  return out
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  if (process.argv.includes('--write')) {
    writeFileSync(ACTIONS_JSON, buildJson())
    console.log(`✓ 写了 ${path.relative(ROOT, ACTIONS_JSON)}（${readActions().length} 个动作）`)
  } else {
    const drift = findActionDocDrift()
    for (const d of drift) console.log(`✗ ${d}`)
    if (drift.length) process.exit(1)
    console.log('✓ GameTest 动作表和登记表一致')
  }
}
