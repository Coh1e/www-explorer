# www-explorer

www-explorer 是一个离线优先的本地文件浏览器，用 Rust 和 WebAssembly 构建。界面沿用 Linux 镜像站的单栏目录，键盘操作借鉴 Yazi。你可以在同一个目录里找书、读文档、打开 KeePass 密码库。

**首版预览**　[打开网页版](https://explorer.coh1e.com/) · [下载 Windows 便携版和自托管包](https://github.com/Coh1e/www-explorer/releases/latest)

请先用副本验证自己的密码库，保留独立备份。Android、iPhone 和 iPad 仍待真机验证。

## 浏览本地目录

选择一个文件夹作为根目录。文件浏览、索引、阅读和解密都在本机完成，文件不上传。

```text
Index of /Library/

Name                       Last modified       Size
---------------------------------------------------
Books/                     2026-12-10             -
Documents/                 2026-12-08             -
Personal.kdbx              2026-12-12        128 KiB
```

- **浏览**　`j` / `k` 移动，`h` 返回上级，`l` 或 `Enter` 打开，`gg` / `G` 跳至首尾。`Space` 临时预览，`Esc` 返回。触屏上点按打开，长按预览。
- **搜索**　`/` 查找相对路径、书名或作者。后台扫描可在「选项」中暂停、取消或重新开始。正文只在当前文档内搜索。
- **阅读**　用 MuPDF 打开 PDF 和 EPUB。`j` / `k` 翻页，`t` 打开目录，`/` 搜索，`b` 切换书签，`B` 查看书签。可拖选当前页文字，纯图片扫描件不提供文字识别。「选项」中可切换到浏览器内置 PDF 阅读器。
- **密码库**　用主密码解锁已有的 `.kdbx`。分组像目录，条目像文件。`u` 和 `p` 分别复制用户名和密码，`L` 上锁。离开虚拟目录后仍可返回，闲置五分钟自动锁定。

普通文件只读。应用将索引、阅读进度和书签保存在 `Library/.www-explorer/` 中，使用相对路径记录文件位置。把整个 `Library/` 连同隐藏目录复制到另一台电脑，重新授权后就能接着读。

大目录会先显示文件名，再补齐大小和时间。浏览和后台索引共用一次目录枚举。浏览器可能把打开文档的请求排在大目录读取之后。扫描期间，内置阅读器可复用最近 30 秒提取元数据时读到的 PDF 和 EPUB，内存缓存上限为 8 MiB。若文档刚被其他程序改过，请在扫描完成后重新打开。

只有主动修改的 KDBX 可以写回。首次保存会用另一个解析器复查原始密文，可能需要多等几秒。遇到无法无损保留的扩展字段或不兼容的加密设置时，应用会拒绝覆盖。保存 KDBX 3.1 时格式会升至 4.x，部分操作会将 4.0 升至 4.1。仅支持主密码，不支持密钥文件、硬件密钥和 TOTP。

写回前会验证新库、检查外部修改并保存原始密文到 `.www-explorer/backup-*.kdbx`。如需恢复，先保留现有文件，把备份复制到应用目录外再用 KeePass 验证。请避免在多个应用中同时编辑同一密码库。

索引和阅读状态是两个独立的 SQLite 文件，文件名、路径、文档元数据和书签可明文读取。密码库内部信息只在内存中搜索。复制的内容会进入系统剪贴板。

## 运行与交付

| 形式 | 首次使用 | 更新 |
| --- | --- | --- |
| 官网与 PWA | 访问 [explorer.coh1e.com](https://explorer.coh1e.com/)，显示「离线就绪」后可断网使用 | 后台下载，关闭所有旧版窗口后下次启动生效 |
| Windows 便携版 | 双击 `www-explorer.exe`，首次启动即可离线使用 | 手动替换 EXE |
| 自托管版 | 将 `www-explorer-web.zip` 解压到 HTTPS 静态站点 | 手动重新部署 |

推荐桌面 Chrome。Android Chrome 的目录写入取决于系统文件提供程序和浏览器授权。iPhone、iPad 和不支持目录授权的浏览器使用只读模式。只读时不能写回密码库，阅读状态仅在当前会话有效。

Windows 便携版优先使用已安装的 Chrome，其次使用 Edge。每次启动都在独立的临时浏览器环境中重新选择目录。关闭窗口后，启动器会停止本地静态服务并清理临时环境，保留目录中的阅读进度和书签。请直接关闭应用窗口。强制终止启动器进程可能留下浏览器窗口和临时配置。

## 从源码构建

需要稳定版 Rust、可编译 WASM 的 Clang 和 llvm-ar、Node.js 24 及 npm。Windows 便携版在 Windows 上构建。应用和启动器用 Rust 编写，入口和浏览器胶水由构建工具生成。

```sh
rustup target add wasm32-unknown-unknown
cargo install wasm-bindgen-cli --version 0.2.130 --locked
npm ci --ignore-scripts
cargo run --locked -p xtask -- web
cargo run --locked -p www-explorer -- --serve 8787
```

打开 [本机站点](http://127.0.0.1:8787/)。静态文件在 `dist/`。修改源码后重新构建并重启服务。

在 Windows 上运行 `cargo run --locked -p xtask -- release`，即可在 `target/release/` 得到 EXE、ZIP 和 `SHA256SUMS`。各版本使用同一份站点资源，页脚的 Source 可离线获取对应源码。

推送源码和提交 PR 会运行[持续集成](.github/workflows/release.yml)。推送版本标签（如 `v0.1.0`）后，GitHub Actions 测试并发布三个文件到 GitHub Releases，再把版本号和网站 ZIP 的 SHA-256 写入独立的 `pages` 分支。

Cloudflare Pages 通过 GitHub 集成只部署 `pages`，关闭预览部署，输出目录为 `dist`。构建命令下载对应版本并校验 ZIP。仓库无需保存 Cloudflare 令牌。

```sh
read -r tag hash < release.txt &&
  curl -fsSL --retry 4 --retry-all-errors "https://github.com/Coh1e/www-explorer/releases/download/$tag/www-explorer-web.zip" -o site.zip &&
  echo "$hash  site.zip" | sha256sum --check --strict &&
  unzip -qo site.zip -d dist
```

## 验证

基础检查见[开发约定](AGENTS.md)。以下测试使用合成文档和独立浏览器环境。先将环境变量 `EXPLORER_BROWSER` 设为 Chrome 或 Edge 可执行文件的绝对路径。

```sh
cargo run --locked -p xtask -- reader-smoke
cargo run --locked -p xtask -- browser-smoke
cargo test --locked -p www-explorer --test ui -- --ignored --nocapture
```

设置 `EXPLORER_LARGE=1` 后重新运行最后一条命令，可在临时浏览器私有文件系统中创建十万个空文件，检查扫描期间的导航、搜索和阅读。

## 项目文档

[产品规格](SPEC.md) · [开发约定](AGENTS.md) · [AGPL-3.0 许可证](LICENSE)
