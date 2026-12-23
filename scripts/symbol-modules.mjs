// 用到的引擎类型和 Build.cs 的依赖对得上：直接用了哪个引擎模块的东西，就要在自己的 Build.cs 里写上那个模块。
// 没写也常常过得了编译（别的依赖顺带把 include 路径带进来了），链接时才报 LNK2019；云端编不了 UE，要等用户升级插件、
// 本地编几分钟后才知道，再等一个修订版。发生过：UELink 2.9.0 漏 TraceLog、GameTest 2.13.1 漏 InputCore、AssetForgeTests 漏 InputCore。
// 只列常见的、误报少的；以后每修一次这类链接错误，就在同一个提交里往表里加一条。
// 认 include 和类型名，注释里提到的不算；include 从引号开头比，插件自己的 Kinds/BehaviorTree/…、
// 按反射比对的类型名字符串（TEXT("GameplayTagContainer")）都不算用了那个模块。

const include = (...paths) => new RegExp(`#\\s*include\\s*"(?:${paths.join('|')})`)

const RULES = [
  [/\bEKeys::|\bFKey\b|\bFInputChord\b/, 'InputCore'],
  [include('InputCoreTypes\\.h'), 'InputCore'],
  [/\bUE_TRACE_(CHANNEL|EVENT|LOG)\w*\s*\(/, 'TraceLog'],
  [include('Trace/Trace\\.h'), 'TraceLog'],
  [/\bFSlateApplication\b|\bSNew\s*\(/, 'Slate'],
  [include('Framework/', 'Widgets/(Input|Layout|Views|Text|Images)/'), 'Slate'],
  [/\bESelectInfo::|\bETextCommit::|\bFSlate(Brush|Color|FontInfo)\b|\bSWidget\b/, 'SlateCore'],
  [include('Styling/', 'SlateCore\\.h', 'Rendering/DrawElements\\.h', 'Layout/'), 'SlateCore'],
  [include('Blueprint/(UserWidget|WidgetTree|WidgetLayoutLibrary)\\.h', 'Components/(Widget|PanelWidget|CanvasPanel|Button|TextBlock|Image)\\.h'), 'UMG'],
  [include('WidgetBlueprint\\.h', 'WidgetBlueprintEditor\\.h'), 'UMGEditor'],
  [include('AssetRegistry/'), 'AssetRegistry'],
  [include('Kismet2/', 'Editor\\.h', 'EditorUtilityLibrary\\.h', 'FileHelpers\\.h', 'ScopedTransaction\\.h'), 'UnrealEd'],
  [include('K2Node', 'EdGraphSchema_K2'), 'BlueprintGraph'],
  [include('LevelEditor\\.h'), 'LevelEditor'],
  [include('ContentBrowser'), 'ContentBrowser'],
  [include('AssetToolsModule\\.h', 'IAssetTools\\.h'), 'AssetTools'],
  [include('Dom/Json', 'Serialization/Json'), 'Json'],
  [/\bIImageWrapperModule\b/, 'ImageWrapper'],
  [include('ImageCore\\.h'), 'ImageCore'],
  [include('NavigationSystem\\.h', 'NavigationPath\\.h'), 'NavigationSystem'],
  [include('BehaviorTree/', 'AIController\\.h', 'EnvironmentQuery/', 'Perception/'), 'AIModule'],
  [include('GameplayTag'), 'GameplayTags'],
  [include('AbilitySystem', 'Abilities/', 'AttributeSet\\.h'), 'GameplayAbilities'],
  [include('EnhancedInput', 'InputAction\\.h', 'InputMappingContext\\.h'), 'EnhancedInput'],
  [include('CommonActivatableWidget\\.h', 'CommonUI'), 'CommonUI'],
  [include('MovieScene\\.h', 'MovieSceneSection\\.h', 'MovieSceneTrack\\.h'), 'MovieScene'],
  [include('Tracks/MovieScene', 'Sections/MovieScene'), 'MovieSceneTracks'],
  [include('HttpServer', 'IHttpRouter\\.h'), 'HTTPServer'],
  [include('Sockets\\.h', 'SocketSubsystem\\.h'), 'Sockets'],
  [include('Common/Tcp', 'Interfaces/IPv4/'), 'Networking'],
  [include('RenderingThread\\.h', 'RenderTimer\\.h', 'RenderCore\\.h'), 'RenderCore'],
  [include('RHI', 'DynamicRHI\\.h'), 'RHI'],
  [/\bIPluginManager::/, 'Projects'],
  [include('Engine/DeveloperSettings\\.h'), 'DeveloperSettings'],
  [include('ILiveCodingModule\\.h'), 'LiveCoding'],
]

const strip = (text) => text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '')

/** sources：这个模块目录下的 { rel, text }；返回问题说明，一个缺的模块一条 */
export function findMissingModules(moduleName, buildCs, sources) {
  // 注释里提到的模块名不算依赖（Build.cs 里常写「不依赖 X，因为…」）
  const deps = new Set([...strip(buildCs).matchAll(/"(\w+)"/g)].map((m) => m[1]))
  const clean = sources.map((s) => ({ rel: s.rel, text: strip(s.text) }))
  const missing = new Map()
  for (const [re, mod] of RULES) {
    if (deps.has(mod) || missing.has(mod)) continue
    const hit = clean.find((s) => re.test(s.text))
    if (hit) missing.set(mod, hit.rel)
  }
  return [...missing].map(([mod, rel]) => `${rel} 用了 ${mod} 模块的类型，${moduleName}.Build.cs 没依赖 "${mod}"：链接时会报 LNK2019`)
}
