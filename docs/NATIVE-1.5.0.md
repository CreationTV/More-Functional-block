# 增强型合成器 1.5.0 · 后台测试版

保留原 Add-on 的放置器、破坏器和增强型合成器。只在 Windows BDS 1.26.51.1、LeviLamina 26.51.9 的新测试世界加载过。配套插件有版本依赖，升级服务端后请勿沿用这个 DLL。

## 在独立测试世界使用

1. 关闭测试服。把 plugins 里的 EnhancedCrafter 整个目录放到测试服的 plugins 下，保留配套 manifest.json。插件只装在服务端。不要在玩家在线时热卸载。
2. 将 More Functional block.mcaddon 按 ZIP 解压，Placer_BP 放到 behavior_packs，Placer_RP 放到 resource_packs。两个包在世界包清单中均使用 [1,5,0]。沿用 UUID，行为包为 8f2f0f0c-6a31-4f5a-9b7e-0a6b2f5c1d01，资源包为 8f2f0f0c-6a31-4f5a-9b7e-0a6b2f5c1d05。启用即将推出的创作者功能，客户端须加载资源包。
3. 启动后查看 EnhancedCrafter 的 crafter tick active, scoreboard ready 日志。进入世界后等约两秒再右键。握手未生效时使用旧版表单。
4. 用原生九格摆好配方，清空光标后点击右侧锁图标。图标提示文字显示合成结果。锁定会把每个非空格中的一件原料移入单独模板位，其余保留为生产库存。再点一次解锁。模板与库存合并超出上限时按原逻辑退回背包，空间不足则保持锁定。

## 验收边界

- 已在全新世界确认插件、行为包加载，服务端心跳，三个计分项，放置方块，向第 1 格写入原木及第 19 格写入按钮，正常停服。脚本模拟覆盖模板留存、锁定、解锁、关闭、过期请求。隔离测试只绑定本机主监听，BDS 的其他网络端点仍可用。
- 没有操作真实客户端。尚未实机验证界面路由、鼠标和触屏拖拽、右侧图标点击、多人并发和旧世界升级。资源包用 19 格容器区分界面，其他同容量的自定义容器可能受影响。服务端逻辑只针对 mineblyat:enhanced_crafter。保留旧版和存档备份，切勿直接覆盖正式世界。
- 本版以容器交互为主。结果预览在锁图标提示里。比较器、相邻红石灯、投掷器直接进料和内置配方范围沿用旧版限制。

## 许可与依赖

本项目自有部分沿用 PolyForm Noncommercial 1.0.0，详见 LICENSE 及 THIRD_PARTY_NOTICES.md。先前版本授权继续有效。LeviLamina 26.51.9 是独立安装的 LGPLv3 动态依赖，附许可文本，源码见 https://github.com/LiteLDev/LeviLamina/tree/v26.51.9 。插件构建还使用 LiteLDev/SymbolProvider v1.3.0，来源 https://github.com/LiteLDev/SymbolProvider/tree/6c93ec45c8455992ee726d92df60316c8e731c44 ，其源文件保留上游公有领域声明。未附游戏服务端或完整 SDK。
## 源码构建

在仓库根目录运行 `npm ci` 和 `npm run build`。插件由仓库根目录下 `EnhancedCrafter` 目录的 C++20 源码生成。外部构建需要另备 SDK（下述示例假定 SDK 位于仓库同级的 `sdk150` 目录，也可以把 `-SdkRoot` 指向实际 SDK 路径）和 VS x64 工具链。SDK 目录结构、导入库及 prelink 所需文件见 `EnhancedCrafter/build-native.ps1`。

    powershell.exe -NoProfile -File .\EnhancedCrafter\build-native.ps1 -SdkRoot ..\sdk150 -ProjectDir .\EnhancedCrafter -OutputDir .\bin\EnhancedCrafter -BuildRoot .\native-build

插件入口使用 26.51.9 SDK 的两个符号。服务端版本变化时需按对应的 SDK 重新核对并编译。源码快照不含 node_modules 和本地构建缓存。
