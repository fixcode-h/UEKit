// FJsonObject::Values 的键：5.4 是 FString，5.8 起是 UE::TSharedString，不能隐式转成 FString。
// 5.9 实测（GameTest 2.18.x）两种写法编不过：Values.GetKeys(TArray<FString>)（C2672），
// 以及把遍历出来的 Pair.Key 直接传给要 const FString& 的函数（C2665）。
// 这里查：Values.GetKeys(...)，和 `for (const auto& X : ...Values)` 循环体里直接当实参传、没包 *_JSON_KEY(...) 的 X.Key。
// 取全部键用 GameTestJson::Keys，单个键用 <插件>_JSON_KEY(Pair.Key)（在各插件的 Compat.h）。

/** 返回问题说明（带行号） */
export function findJsonKeyIssues(text) {
  const out = []
  const lineOf = (i) => text.slice(0, i).split('\n').length
  for (const m of text.matchAll(/\bValues\s*\.\s*GetKeys\s*\(/g))
    out.push(`第 ${lineOf(m.index)} 行 Values.GetKeys(...)：5.8 起键是 TSharedString，装不进 TArray<FString>，改用 GameTestJson::Keys 或逐个 *_JSON_KEY(Pair.Key)`)
  for (const m of text.matchAll(/for\s*\(\s*const\s+auto\s*&\s*(\w+)\s*:\s*[^;{]*?\bValues\s*\)/g)) {
    const name = m[1]
    const open = text.indexOf('{', m.index + m[0].length)
    if (open < 0) continue
    // 不带花括号的单行循环体只看到分号为止
    const between = text.slice(m.index + m[0].length, open)
    let end
    if (/;/.test(between)) end = m.index + m[0].length + between.indexOf(';')
    else {
      let depth = 0
      end = open
      for (; end < text.length; end++) {
        if (text[end] === '{') depth++
        else if (text[end] === '}' && --depth === 0) break
      }
    }
    const body = text.slice(m.index + m[0].length, end)
    // 只查直接当函数实参传的（前面是 ( 或 ,，后面是 , 或 )）；*X.Key、和 TEXT 比较在各版本都能编
    for (const k of body.matchAll(new RegExp(`([(,])\\s*${name}\\.Key\\s*(?=[,)])`, 'g'))) {
      const before = body.slice(Math.max(0, k.index - 20), k.index + 1)
      if (/_JSON_KEY\($/.test(before)) continue
      out.push(`第 ${lineOf(m.index + m[0].length + k.index)} 行 ${name}.Key 没包 *_JSON_KEY(...)：5.8 起是 TSharedString，传给 const FString& 编不过`)
    }
  }
  return out
}
