// 变量遮蔽检查（C4456 / C4457 / C4458）：UE 把这几条警告当错误，云端编不了 C++，只能靠这里拦。
// - C4456：内层作用域（块、for / if 的括号、lambda）的局部变量和外层同函数里的局部变量同名
//   （GameTest 2.15.0 的 GameTestRpcPropsLua.cpp：函数开头的 Key 和循环里的 Key，用户本地编译报错）。
// - C4457：局部变量和所在函数（或外层函数）的参数同名。
// - C4458：成员函数里的局部变量、参数和这个类的成员变量同名（2.13.0 的 Slot）。
// 只认 UE 写法的声明（类型 F/T/U/A/E/I 开头或基础类型、auto，名字大写开头或 b 开头），宁可漏也不误报；
// 拿不准的地方（宏、模板特化）不查。按 token 走，不做完整的 C++ 解析。
import { readFileSync } from 'node:fs'

const PRIMS = new Set([
  'bool', 'int', 'int8', 'int16', 'int32', 'int64', 'uint8', 'uint16', 'uint32', 'uint64',
  'float', 'double', 'auto', 'char', 'TCHAR', 'SIZE_T', 'size_t', 'ANSICHAR', 'UTF8CHAR', 'WIDECHAR',
])
const CONTROL = new Set(['for', 'if', 'while', 'switch', 'catch'])
const AFTER_PARAMS = new Set(['const', 'override', 'mutable', 'noexcept', 'final', 'volatile'])
const KEYWORDS = new Set([
  'return', 'delete', 'new', 'throw', 'case', 'goto', 'else', 'do', 'using', 'typedef', 'namespace', 'sizeof',
  'decltype', 'static_assert', 'co_return', 'operator', 'template', 'typename', 'friend', 'public', 'private', 'protected',
])

function strip(text) {
  // 一遍扫完注释和字符串：分开替换时字符串里的 "SelfTest/*.json" 会被当成块注释开头，后面整段都丢了
  const blank = (m) => m.replace(/[^\n]/g, ' ')
  return text
    .replace(/R"(\w*)\([\s\S]*?\)\1"|\/\*[\s\S]*?\*\/|\/\/[^\n]*|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'/g, (m) =>
      m.startsWith('/') ? blank(m) : m[0] === "'" ? "''" : '""' + m.replace(/[^\n]/g, ''),
    )
    .replace(/^\s*#[^\n]*(?:\\\n[^\n]*)*/gm, blank)
}

function tokenize(text) {
  const out = []
  const re = /([A-Za-z_]\w*)|(::|->|&&|\|\||[{}()[\];,<>=*&:.?!+\-/%^|~])|(\n)|\s+|(\d[\w.']*)|(.)/g
  let line = 1
  let m
  while ((m = re.exec(text))) {
    if (m[3]) line++
    else if (m[1] || m[2] || m[4] || m[5]) out.push({ t: m[0], line })
    else line += (m[0].match(/\n/g) ?? []).length
  }
  return out
}

const isTypeStart = (t) => PRIMS.has(t) || /^[FTUAEIS][A-Z]\w*$/.test(t) || /^[A-Z]\w*Impl$/.test(t)
const isVarName = (t) => /^(?:[A-Z]\w*|b[A-Z]\w*)$/.test(t) && !/^[A-Z0-9_]+$/.test(t)

/**
 * 从 toks[i] 起试着读一个声明「类型 名字」：返回 { name, end }（end 是名字后的下标），不是声明返回 null。
 * 类型：可选 const / static / constexpr，然后 Ident(::Ident)* 可带 <…>，然后若干 * / &，再 const。
 */
function readDecl(toks, i, stop) {
  let j = i
  while (j < stop && ['const', 'static', 'constexpr', 'volatile', 'mutable'].includes(toks[j].t)) j++
  if (j >= stop || !isTypeStart(toks[j].t)) return null
  // 限定名：Ns::FType（第一段可以是任意命名空间名）
  j++
  while (j + 1 < stop && toks[j].t === '::' && /^\w+$/.test(toks[j + 1].t)) j += 2
  if (j < stop && toks[j].t === '<') {
    let depth = 0
    for (; j < stop; j++) {
      if (toks[j].t === '<') depth++
      else if (toks[j].t === '>') {
        depth--
        if (depth === 0) {
          j++
          break
        }
      } else if (toks[j].t === '>>') {
        depth -= 2
      } else if ([';', '{', '}'].includes(toks[j].t)) return null
    }
    if (depth !== 0) return null
    while (j + 1 < stop && toks[j].t === '::' && /^\w+$/.test(toks[j + 1].t)) j += 2
  }
  while (j < stop && ['*', '&', '&&', 'const'].includes(toks[j].t)) j++
  if (j >= stop || !isVarName(toks[j].t)) return null
  const next = toks[j + 1]?.t
  if (!['=', ';', '(', '{', '[', ':', ',', ')'].includes(next)) return null
  return { name: toks[j].t, line: toks[j].line, end: j + 1 }
}

/** 一段括号里的声明（参数表、for / if 头）：按顶层逗号、分号切开，每段开头读一个声明 */
function declsInParens(toks, a, b) {
  const out = []
  let start = a
  let depth = 0
  for (let k = a; k <= b; k++) {
    const t = toks[k]?.t
    if (k === b || ((t === ',' || t === ';') && depth === 0)) {
      const d = readDecl(toks, start, k)
      if (d) out.push(d)
      start = k + 1
      continue
    }
    if (t === '(' || t === '[' || t === '{' || t === '<') depth++
    else if (t === ')' || t === ']' || t === '}' || t === '>') depth = Math.max(0, depth - 1)
  }
  return out
}

function matchParen(toks, i) {
  let depth = 0
  for (let k = i; k < toks.length; k++) {
    if (toks[k].t === '(') depth++
    else if (toks[k].t === ')' && --depth === 0) return k
  }
  return -1
}

/** 类成员变量：类体顶层「类型 名字 ;」或「= …;」「{…};」 */
function memberVars(toks, a, b) {
  const out = new Set()
  let start = a
  let depth = 0
  for (let k = a; k < b; k++) {
    const t = toks[k].t
    if (depth === 0 && (t === ';' || t === '{')) {
      const d = readDecl(toks, start, k + 1)
      if (d && ['=', ';', '{', '['].includes(toks[d.end]?.t)) out.add(d.name)
    }
    if (t === '{') depth++
    else if (t === '}') depth--
    if (depth === 0 && (t === ';' || t === '}' || t === ':')) start = k + 1
  }
  return out
}

/** 头文件和源文件里所有类的成员变量：类名 → 名字集合（out-of-line 定义的成员函数按类名查） */
export function collectMembers(files) {
  const map = new Map()
  for (const f of files) {
    const toks = tokenize(strip(readFileSync(f, 'utf8')))
    for (let i = 0; i < toks.length; i++) {
      if (!['class', 'struct'].includes(toks[i].t)) continue
      // class GAMETEST_API FName : public X {   → 名字是 { 或 : 前最后一个标识符
      let j = i + 1
      let name
      for (; j < toks.length && j < i + 40; j++) {
        if (toks[j].t === ';' || toks[j].t === '(') break
        if (toks[j].t === '{' || (toks[j].t === ':' && toks[j + 1]?.t !== ':')) break
        if (/^\w+$/.test(toks[j].t) && toks[j].t !== 'final') name = toks[j].t
      }
      if (!name) continue
      while (j < toks.length && toks[j].t !== '{' && toks[j].t !== ';') j++
      if (toks[j]?.t !== '{') continue
      let depth = 0
      let k = j
      for (; k < toks.length; k++) {
        if (toks[k].t === '{') depth++
        else if (toks[k].t === '}' && --depth === 0) break
      }
      const set = map.get(name) ?? new Set()
      for (const v of memberVars(toks, j + 1, k)) set.add(v)
      // 静态成员函数里没有 this，局部变量和成员同名不报 C4458：记成 "static:名字"
      for (let x = j + 1; x < k; x++) {
        if (toks[x].t !== 'static') continue
        for (let y = x + 1; y < k && y < x + 30; y++) {
          if (toks[y].t === ';' || toks[y].t === '{' || toks[y].t === '=') break
          if (toks[y].t === '(' && /^\w+$/.test(toks[y - 1].t)) {
            set.add(`static:${toks[y - 1].t}`)
            break
          }
        }
      }
      map.set(name, set)
    }
  }
  return map
}

/** 一个文件里的遮蔽：返回 [{ line, name, code, why }] */
export function findShadows(file, members = new Map()) {
  const toks = tokenize(strip(readFileSync(file, 'utf8')))
  const issues = []
  // 作用域栈：{ kind: 'outer' | 'fn' | 'block' | 'init' | 'class', names: Map<name, 'param'|'local'>, cls }
  const stack = [{ kind: 'outer', names: new Map() }]
  let pending = null // 将进入的函数 / 块带的名字 { decls, kind, cls }
  let stmtStart = 0
  const inFn = () => stack.some((s) => s.kind === 'fn' || s.kind === 'lambda')
  const clsMembers = () => {
    for (let s = stack.length - 1; s >= 0; s--) if (stack[s].cls) return members.get(stack[s].cls) ?? stack[s].own
    return undefined
  }
  const declare = (d, as) => {
    // 同一个函数里外层作用域有同名的
    for (let s = stack.length - 1; s >= 0; s--) {
      const sc = stack[s]
      if (sc.kind === 'outer' || sc.kind === 'class') break
      if (sc.kind === 'lambda' && s < stack.length - 1) break
      const prev = sc.names.get(d.name)
      if (prev && s < stack.length - 1) {
        issues.push({ line: d.line, name: d.name, code: prev === 'param' ? 'C4457' : 'C4456', why: `内层的 ${d.name} 遮住了外层的${prev === 'param' ? '参数' : '局部变量'}` })
        break
      }
      if (prev && s === stack.length - 1 && as === 'local' && prev === 'param' && (sc.kind === 'fn' || sc.kind === 'lambda')) {
        issues.push({ line: d.line, name: d.name, code: 'C4457', why: `局部变量 ${d.name} 和参数同名` })
        break
      }
    }
    const mem = clsMembers()
    if (mem?.has(d.name)) issues.push({ line: d.line, name: d.name, code: 'C4458', why: `${d.name} 和类的成员变量同名` })
    stack[stack.length - 1].names.set(d.name, as)
  }

  for (let i = 0; i < toks.length; i++) {
    const t = toks[i].t
    if (t === '(') {
      const close = matchParen(toks, i)
      if (close < 0) continue
      const prev = toks[i - 1]?.t
      // 括号后跟（const / override …）再跟 { 或 ->：参数表（函数或 lambda）
      let k = close + 1
      while (k < toks.length && AFTER_PARAMS.has(toks[k].t)) k++
      if (toks[k]?.t === '->') while (k < toks.length && toks[k].t !== '{' && toks[k].t !== ';') k++
      const opensBody = toks[k]?.t === '{'
      if (CONTROL.has(prev)) {
        pending = { decls: declsInParens(toks, i + 1, close), kind: 'block', ctrl: true }
        // for / if 的头里的声明先登记到「头」作用域：不带大括号的单句也算
        if (inFn()) {
          stack.push({ kind: 'block', names: new Map(), header: true, until: close })
          for (const d of pending.decls) declare(d, 'local')
          pending = null
        }
        i = close
        continue
      }
      if (opensBody) {
        const isLambda = prev === ']'
        // Class::Method( … ) {  → 成员函数，记下类名查成员
        let cls
        if (!inFn() && toks[i - 2]?.t === '::' && !members.get(toks[i - 3]?.t)?.has(`static:${prev}`)) cls = toks[i - 3]?.t
        // lambda 是另一个函数：里面的名字和外面的同名 MSVC 不报（老代码这样写都编过），按函数边界算
        pending = { decls: declsInParens(toks, i + 1, close), kind: isLambda ? 'lambda' : inFn() ? 'block' : 'fn', cls }
        i = k - 1
        continue
      }
      continue
    }
    if (t === '{') {
      const prev = toks[i - 1]?.t
      const headerScope = stack[stack.length - 1].header ? stack[stack.length - 1] : null
      if (pending) {
        const sc = { kind: pending.kind, names: new Map() }
        if (pending.cls) sc.cls = pending.cls
        stack.push(sc)
        for (const d of pending.decls) declare(d, pending.kind === 'fn' || pending.kind === 'lambda' ? 'param' : 'local')
        pending = null
      } else if (headerScope && !inFnBlockOpened(headerScope)) {
        headerScope.opened = true
        stack.push({ kind: 'block', names: new Map() })
      } else if (['=', ',', '(', 'return', '[', '{'].includes(prev) || (inFn() && /^\w+$/.test(prev ?? '') && !KEYWORDS.has(prev) && prev !== 'else' && prev !== 'do' && prev !== 'try')) {
        // 初始化列表 {…}：不是作用域
        stack.push({ kind: 'init', names: new Map() })
      } else {
        // namespace / class / struct / enum / 普通块
        let k = i - 1
        let kind = inFn() ? 'block' : 'outer'
        let own
        for (; k >= 0 && k > i - 40; k--) {
          const x = toks[k].t
          if (x === ';' || x === '}' || x === '{') break
          if (x === 'class' || x === 'struct') {
            kind = 'class'
            break
          }
        }
        const sc = { kind, names: new Map() }
        if (kind === 'class') {
          let close = i
          let depth = 0
          for (; close < toks.length; close++) {
            if (toks[close].t === '{') depth++
            else if (toks[close].t === '}' && --depth === 0) break
          }
          own = memberVars(toks, i + 1, close)
          sc.cls = '#local'
          sc.own = own
        }
        stack.push(sc)
      }
      stmtStart = i + 1
      continue
    }
    if (t === '}') {
      if (stack.length > 1) stack.pop()
      // 单句 for / if 头作用域在块结束时一起出栈
      while (stack.length > 1 && stack[stack.length - 1].header && stack[stack.length - 1].opened) stack.pop()
      stmtStart = i + 1
      continue
    }
    if (t === ';') {
      const top = stack[stack.length - 1]
      // 不带大括号的 for / if：一句结束就出栈
      if (top.header && !top.opened && i > top.until) stack.pop()
      stmtStart = i + 1
      continue
    }
    // 语句开头的声明（只在函数里）
    if (i === stmtStart && inFn() && stack[stack.length - 1].kind !== 'init' && stack[stack.length - 1].kind !== 'class') {
      if (KEYWORDS.has(t)) continue
      const d = readDecl(toks, i, toks.length)
      if (d && toks[d.end]?.t !== ')' && toks[d.end]?.t !== ':') {
        declare(d, 'local')
        // 一行声明几个：FString A, B;
        let k = d.end
        while (toks[k]?.t === '=' || toks[k]?.t === '(' || toks[k]?.t === '{' || toks[k]?.t === ',') {
          if (toks[k].t === ',' && isVarName(toks[k + 1]?.t ?? '') && [';', '=', ','].includes(toks[k + 2]?.t)) {
            declare({ name: toks[k + 1].t, line: toks[k + 1].line }, 'local')
            k += 2
            continue
          }
          break
        }
      }
    }
  }
  return issues

  function inFnBlockOpened(h) {
    return h.opened
  }
}
