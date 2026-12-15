# www-explorer

从 [README.md](README.md) 了解项目现状，按改动范围查阅 [SPEC.md](SPEC.md) 的行为约定和验收条件。

## 开发

- 应用和启动器只写 Rust。浏览器入口与胶水代码由工具生成，不手写 HTML、CSS、JS 或 TS。
- 用 `Result` 和 `?` 传递可恢复错误。文件访问、解密或保存失败时，保留错误上下文，避免 `unwrap()`。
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
