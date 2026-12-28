# 更新步驟

這份文件分成兩部分：

- **A. 公司電腦上更新**：給使用者。只需要內部 GitLab 和 apt mirror。
- **B. 從上游同步新版**：給維護者。需要能連外網的 Linux，建議用 Ubuntu 24.04。

## A. 公司電腦上更新

1. 讓內部 pipeline 重新 clone `internal` 分支到 GitLab。
2. 在要更新的電腦上取得新版原始碼：已經 clone 過就執行 `git pull`，或重新 clone。
3. 以一般使用者執行安裝腳本，不要加 `sudo`：

   ```sh
   platforms/linux/install.sh
   ```

   腳本會重新建置並覆蓋安裝兩個 `.deb`。自訂詞、學習紀錄與設定都會保留。更新完成後會自動開啟「更新摘要」。
4. 使用 GNOME 的話，登出再登入，新版的 GNOME Shell 擴充功能才會載入。

如果這台電腦裝過上游的線上版（用 `curl ... | sh` 安裝），請先執行 `platforms/linux/uninstall.sh` 再安裝。否則線上版留下的 apt 套件庫設定（`/etc/apt/sources.list.d/projectkey.list`）會讓 `apt update` 一直連不到外部而報錯。

已經有建好的 `.deb` 時，也可以直接在相同版本的 Ubuntu 上執行 `sudo apt install ./fcitx5-projectkey*.deb`。這種方式只更新程式，不會開啟更新摘要。

## B. 從上游同步新版

以下指令都在 repo 根目錄執行。第一次需要先加入上游：`git remote add upstream https://github.com/KoukeNeko/Project-Key.git`。

需要的工具：`git curl make python3 xz-utils`；最後驗證時還需要 `install.sh` 列出的建置套件。

### 1. 先閱讀上游的更新內容

```sh
git fetch upstream --tags
git log --oneline main..upstream/main
ls distribution/release-notes/          # 切到 main 合併後即可閱讀新版的發行說明
```

請特別留意：Linux 的新功能是否會連網（第 4 步會檢查）、模型版本是否變更，以及預設值變更。

### 2. 同步 `main`（完整的上游，只移除其他平台）

```sh
git switch main
git merge --no-commit upstream/main     # iOS、macOS、Windows 的檔案會顯示衝突
git rm -rq platforms/ios platforms/macos platforms/windows
git status                              # 確認沒有其他衝突
git commit
```

### 3. 同步 `internal`

```sh
git switch internal
git merge --no-commit main
tools/prune.sh                          # 刪除其他平台、CI、評測、訓練工具與 wiki
git checkout --ours README.md UPDATING.md platforms/linux/install.sh
git diff --name-only --diff-filter=U    # 列出剩下的衝突
```

剩下的衝突通常出現在離線修改過的檔案，處理原則如下：

| 檔案 | 處理方式 |
| --- | --- |
| `platforms/linux/install.sh` | 保留 `internal` 版本，再手動補上上游的非網路修正（用 `git diff <上次同步的 main> main -- platforms/linux/install.sh` 查看）。 |
| `tools/bigram-trainer/fetch-models.sh` | 採用上游版本（`git checkout --theirs`），再補回開頭的 `vendored=../../vendor/models` 區塊。 |
| 設定視窗程式（`platforms/linux/Settings/*`） | 採用上游版本，再補回 `#ifdef PROJECTKEY_OFFLINE`，見下方清單。 |
| `.gitattributes` | 採用上游版本，在檔尾補回 `vendor/** -text`。 |

需要 `PROJECTKEY_OFFLINE` 的地方（上游移動檔案時，依函式名稱尋找）：

- `Sources/ProjectKey.cpp` 的 `checkForUpdate()`：直接 return，不檢查更新。
- `GtkUpdates.cpp` 的 `CheckForUpdate()`、`QtUpdates.cpp` 的 `CheckForUpdateQt()`：只顯示目前版本。
- `GtkUpdates.cpp` 與 `QtUpdates.cpp` 的 `CheckForModels()`：直接 return，不下載模型與附加元件。
- `Gtk.cpp` 與 `Qt.cpp` 的 `kCheckForUpdatesRow`：隱藏「自動檢查更新」開關。

### 4. 檢查新增的連網程式

```sh
git diff <上次同步的 internal> -- platforms/linux core/engine ':!*Test*' |
  grep -E '^\+.*(soup_message_new|QNetworkRequest|popen|curl |https://)'
```

有新增結果時，確認 `PROJECTKEY_OFFLINE` 是否已涵蓋；沒有涵蓋就補上。

### 5. 更新 `vendor/`

只有 `MCBOPOMOFO_COMMIT` 或 `tools/bigram-trainer/models.sha256` 有變動時才需要：

```sh
git diff ORIG_HEAD -- MCBOPOMOFO_COMMIT tools/bigram-trainer/models.sha256
tools/vendor.sh                         # 下載並壓縮，約 3 分鐘
```

`vendor/models` 的每個檔案會壓縮並分割，單檔不超過 45 MB。

### 6. 驗證並提交

```sh
platforms/linux/test.sh                 # 建置並執行測試
git add -A
git commit
git push origin main internal
```

建議在斷網的 Ubuntu 24.04 上再執行一次 `platforms/linux/install.sh`，確認建置不需要網路。

如果建置或測試因為 `tools/` 底下的檔案不存在而失敗，表示上游新增了建置需要的檔案。請把它加到 `tools/prune.sh` 的保留清單（`grep -zvxE` 那一行），再用 `git checkout main -- <檔案>` 取回。
