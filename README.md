# Project Key（Linux 離線版）

Fcitx5 注音／拼音輸入法。這個分支只保留 Linux 版，建置與安裝不需要連線到 GitHub，只需要 apt 套件庫（內部 mirror 即可）。

上游專案：KoukeNeko/Project-Key。授權見 [LICENSE](LICENSE) 與 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

## 安裝（Ubuntu 24.04）

以一般使用者執行，不要加 `sudo`；需要管理員權限時會詢問密碼：

```sh
platforms/linux/install.sh
```

腳本會從 apt 安裝建置工具、建置並安裝兩個 `.deb`，再將 Fcitx5 設為輸入法框架。完成後登出再登入，按 Ctrl+Space 切換。

- 更新：取得新的原始碼後再執行一次。
- 移除：`platforms/linux/uninstall.sh`
- 只建置套件：`platforms/linux/package-deb.sh`，結果在 `platforms/linux/dist/`。可複製到相同版本的 Ubuntu，以 `sudo apt install ./*.deb` 安裝。
- 按鍵說明：[docs/input.md](docs/input.md)

自訂詞與學習紀錄會加密儲存，桌面環境需提供 Secret Service（例如 GNOME Keyring）。

## 與上游的差異

- 移除其他平台、CI、評測語料與模型訓練工具（`tools/prune.sh`）。
- McBopomofo 與中文模型放在 `vendor/`（`tools/vendor.sh`）。
- 不含日文輸入、語音輸入與進階模型。
- 不檢查更新，也不下載模型（CMake 選項 `PROJECTKEY_OFFLINE`，預設開啟）。

## 同步上游（在可連外網的 Linux 上）

```sh
git merge --no-commit upstream/main   # 已刪除的檔案會顯示衝突，由下一行處理
tools/prune.sh
git checkout --ours README.md         # README 有衝突時
git status                            # 解決其餘衝突
tools/vendor.sh                       # MCBOPOMOFO_COMMIT 或模型版本有變動時
git add -A && git commit
```
