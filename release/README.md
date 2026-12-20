# ZanPS 商业化与私有化发布指南

本目录用于管理 **Zan Photo Studio** 的商业版与私有化部署（OEM）发布配置与一键打包脚本。
编译时会自动把授权服务地址、协同服务地址、RS256 验签公钥、应用标题与品牌名通过 `--embed ...=zan_release.json` 内嵌进可执行程序，终端用户无需设置环境变量，也不必在登录框手动输入服务器地址。

## 目录结构

```text
release/
├── build.sh                          # 一键打包入口（macOS / Linux）
├── build_release.py                  # 核心打包脚本（四端统一配置格式）
├── README.md                         # 本文档
└── profiles/
    ├── local-dev/
    │   └── profile.json              # 本地联调配置（开箱即用）
    └── example-private/
        ├── profile.json              # 私有化客户 OEM 配置模板
        └── icons/                    # 客户定制图标（app.icns / app.png / app.ico）
```

## 常用打包命令

在 `ZanPS` 仓库根目录下执行：

```bash
# 1. 查看当前可用的全部发布配置
./release/build.sh --list

# 2. 交互式选择配置（或直接输入外部配置文件路径）并打出 macOS .app
./release/build.sh --bundle-app

# 3. 按名称指定配置打包
./release/build.sh --profile local-dev --bundle-app
./release/build.sh --profile example-private --bundle-app

# 4. 直接指定任意外部客户配置文件路径（同时兼容单应用配置与包含 apps.ps 的四端共享配置）
./release/build.sh --config /path/to/customer/profile.json --bundle-app

# 5. 仅输出裸可执行文件（不打 .app 包）
./release/build.sh --profile local-dev

# 6. 指定自定义输出目录 / 仅预演检查不编译
./release/build.sh --profile local-dev --out-dir /tmp/out --bundle-app
./release/build.sh --profile local-dev --dry-run
```

默认产物输出到：`build/release/<profileName>/ZanPS`（加 `--bundle-app` 时为 `build/release/<profileName>/ZanPS.app`）。

## `profile.json` 字段说明

| 字段 | 说明 |
| --- | --- |
| `profileName` | 配置名称，也用作默认产物子目录名 |
| `appTitle` | 主窗口标题、顶部品牌标签、登录与权益弹窗标题 |
| `executableName` | 生成的可执行文件名（及 `.app` 名称） |
| `bundleId` | macOS `CFBundleIdentifier`（如 `com.acme.ps`） |
| `brandName` | 套件品牌名（用于登录框、多端共享登录勾选文案及提示） |
| `vendorName` | 厂商名称 |
| `accountServerUrl` | 认证与商业权益校验服务端地址 |
| `collabServerUrl` | 实时协同 WebSocket 服务端地址 |
| `entitlementPublicKeyFile` | RS256 验签公钥 PEM 文件路径（支持相对 `profile.json` 的相对路径） |
| `entitlementPublicKeyPem` | 直接内联的 RS256 公钥 PEM 文本（若非空则优先于 `entitlementPublicKeyFile`） |
| `allowCustomServer` | 为 `false` 时锁定服务地址，登录窗口自动隐藏「认证服务」输入框 |
| `allowExternalOverride` | 为 `false` 时禁止外部 `zan_release.json` 或环境变量覆盖内嵌配置 |
| `iconIcns` / `iconPng` / `iconIco` | 定制图标路径；macOS 打包 `.app` 时优先使用 `iconIcns`，若仅提供 1024×1024 `iconPng` 会自动调用 `sips` + `iconutil` 转换生成 `.icns` |

## 新增私有化客户配置步骤

1. 复制模板目录：
   ```bash
   cp -R release/profiles/example-private release/profiles/<客户名>
   ```
2. 将客户专属 RS256 公钥放入 `release/profiles/<客户名>/entitlement_pub.pem`，图标放入 `release/profiles/<客户名>/icons/`。
3. 编辑 `release/profiles/<客户名>/profile.json`，修改 `profileName`、`appTitle`、`brandName`、`accountServerUrl`、`collabServerUrl`、`bundleId` 等字段。
4. 执行打包：
   ```bash
   ./release/build.sh --profile <客户名> --bundle-app
   ```

## 可选环境变量（覆盖默认工具链路径）

如仓库不在同一父目录下，可通过环境变量指定工具链位置：
- `ZANC_BIN`：`zanc` 编译器路径
- `ZAN_STDLIB_DIR`：`zan-lang/stdlib` 路径
- `ZAN_PACKAGES_DIR`：`zan-packages-split` 路径
- `ZAN_LLVM_LIB_DIR`：LLVM 动态库目录（`DYLD_LIBRARY_PATH`）
