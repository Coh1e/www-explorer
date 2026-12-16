# www-explorer

从 [README.md](README.md) 了解项目现状，按改动范围查阅 [SPEC.md](SPEC.md) 的行为约定和验收条件。

## 开发

- 应用、原生 DOM 创建、样式管理、启动器和构建工具使用 C17。使用 CMake 组织构建。优先使用生成式 C/WASM 绑定，允许手写必要的浏览器桥接 JS，不手写 HTML、CSS 或 TS。
- 检查返回值，明确资源所有权和释放路径。文件访问、解密或保存失败时，保留错误上下文。
- 普通文件只读。应用状态写入授权根目录下的 `.www-explorer/`。写回 KDBX 遵循规格第 7.7 节。
- 用合成数据测试。主密码和解密内容不得进入日志、索引或测试快照。

## 验证

改动文档后，检查相对链接并运行 `git diff --check`。

引入 `Cargo.toml` 后，为行为变更补充测试，并在仓库根目录运行以下检查。

```sh
cargo fmt --all --check
cargo clippy --workspace --all-targets
cargo test --workspace
```

涉及浏览器或 Windows 启动器时，按规格第 10 节验证相关场景，说明未验证项。
