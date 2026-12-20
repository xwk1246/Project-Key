#!/bin/bash
# Isolation for the macOS runs (PROTOCOL.md section 3a): each input method runs as a fresh install with learning off,
# and gets its settings and user data back afterwards. Source this file, then:
#   isolate <code>   quit the input method, back up and reset its prefs, move its user data aside, turn learning off
#   restore <code>   quit it, delete what the run created, move the data back (SHA-256 checked), import the prefs
#   source_of <code>, app_of <code>   the input source id and the bundle that mac/run-ime.sh takes
# The codes are the fifteen systems of the third batch (PROTOCOL.md section 7.4). 善解 (bopomola) keeps its data in a
# sandbox container that cannot be moved from outside, so it has no isolation here; turn its learning off in its settings.
# The enabled input sources are the user's and are never changed.
# State: $PK/aside/<code>/ while isolated; permanent records in $PK/state/. $PK defaults to ~/pk-fair.
# Needs $PK/tisctl (`tisctl select <input source id>`) to deselect an input method before quitting it, and for
# Project Key the model set of the run in $PK/models-<set>/ with its checksums in $PK/models-<set>.sha256.
PK=${PK:-$HOME/pk-fair}
AS="$HOME/Library/Application Support"
IMS="$HOME/Library/Input Methods"
TIS=$PK/tisctl
LOG=$PK/iso.log
mkdir -p "$PK/state" "$PK/aside"

log() { echo "$(date '+%F %T') $*" | tee -a "$LOG" >&2; }

source_of() { case $1 in
  projectkey) echo org.projectkey.inputmethod.ProjectKey.ProjectKey.Bopomofo ;;
  bopomola) echo com.nyanako.inputmethod.shanjie.shanjie.zhuyin ;;
  lingxi) echo com.biggo.inputmethod.0c.Bopomofo ;;
  zingime) echo tw.zingime.inputmethod.ZingIME.ZingIME.Bopomofo ;;
  vchewing) echo org.atelierInmu.inputmethod.vChewing.IMECHT ;;
  mcbopomofo) echo org.openvanilla.inputmethod.McBopomofo.McBopomofo.Bopomofo ;;
  plainbopomofo) echo org.openvanilla.inputmethod.McBopomofo.McBopomofo.PlainBopomofo ;;
  chewing) echo tw.superime.inputmethod.ChaozhuyinMacOS.zhuyin ;;
  bpmhalf) echo com.waynesan.inputmethod.BopomofoHalf.BopomofoHalf.Bopomofo ;;
  apple) echo com.apple.inputmethod.TCIM.Zhuyin ;;
  chiakey) echo com.chiakey.inputmethod.ChiaKey.Hant ;;
  gouge) echo tw.local.inputmethod.GougeSmartInput.Zhuyin ;;
  ruhi) echo org.ruhos.ruhi.inputmethod.RuhI.RuhI.zhHant ;;
  zhiyin) echo org.zhiyin.inputmethod.Zhiyin ;;
  taipo) echo com.unknowntpo.inputmethod.Taipo.zhuyin ;;
esac; }

app_of() { case $1 in
  projectkey) echo "$IMS/ProjectKey.app" ;;
  bopomola) echo "$IMS/善解輸入法.app" ;;
  lingxi) echo "$IMS/0c.app" ;;
  zingime) echo "$IMS/ZingIME.app" ;;
  vchewing) echo "$IMS/vChewing.app" ;;
  mcbopomofo|plainbopomofo) echo "$IMS/McBopomofo.app" ;;
  chewing) echo "/Library/Input Methods/ChaozhuyinMacOS.app" ;;
  bpmhalf) echo "/Library/Input Methods/BopomofoHalf.app" ;;
  apple) echo "/System/Library/Input Methods/TCIM.app" ;;
  chiakey) echo "$IMS/ChiaKey.app" ;;
  gouge) echo "/Library/Input Methods/狗哥智慧輸入法.app" ;;
  ruhi) echo "/Library/Input Methods/RuhI.app" ;;
  zhiyin) echo "/Library/Input Methods/Zhiyin.app" ;;
  taipo) echo "$IMS/TaipoIME.app" ;;
esac; }

# Preferences domain reachable from outside the sandbox; empty when there is none.
domain_of() { case $1 in
  projectkey) echo org.projectkey.SharedSettings ;;
  zingime) echo tw.zingime.inputmethod.ZingIME ;;
  vchewing) echo org.atelierInmu.inputmethod.vChewing ;;
  mcbopomofo|plainbopomofo) echo org.openvanilla.inputmethod.McBopomofo ;;
  chewing) echo tw.superime.inputmethod.ChaozhuyinMacOS ;;
  bpmhalf) echo com.waynesan.inputmethod.BopomofoHalf ;;
  apple) echo com.apple.inputmethod.CoreChineseEngineFramework ;;
  chiakey) echo com.chiakey.ChiaKey ;;  # global prefs; the IME reads ~/Library/Preferences/com.chiakey.ChiaKey.plist directly
  gouge) echo tw.local.inputmethod.GougeSmartInput ;;
  taipo) echo com.unknowntpo.inputmethod.Taipo ;;  # shared by the IME and the Taipo settings app
esac; }

# User data moved aside before a run; whatever is at these paths after the run was made by the run and is deleted.
data_of() { case $1 in
  projectkey) echo "$AS/ProjectKey" ;;
  lingxi) printf '%s\n' "$AS/0c/user.json" "$AS/0c/input-method-stats.json" "$AS/0c/notification-permission.json" \
                        "$AS/0c/update/agent-notice.json" "$AS/0c/settings.json" ;;
  mcbopomofo|plainbopomofo) echo "$AS/McBopomofo" ;;
  zingime) printf '%s\n' "$AS/ZingIME/data.txt" "$AS/ZingIME/exclude-phrases.txt" "$AS/ZingIME/Memory" ;;
  chewing) printf '%s\n' "$AS/Chaozhuyin/user_words_phrases.db" "$AS/Chaozhuyin/pid" "$AS/Chaozhuyin/preferences.dat" ;;
  bpmhalf) printf '%s\n' "$AS/BopomofoHalf" ;;
  apple) printf '%s\n' "$HOME/Library/Dictionaries/DynamicPhraseLexicon_zh_Hant_zhuyin.db"{,-wal,-shm} ;;
  chiakey) echo "$AS/ChiaKey" ;;  # its installed lexicon is copied back in by apply_settings
  gouge) echo "$AS/QingyuZhuyin" ;;
  ruhi) echo "$AS/RuhI" ;;
  zhiyin) echo "$AS/Zhiyin" ;;  # learned counts (model.json, no switch to turn learning off), config, daemon socket and log
  taipo) echo "$AS/Taipo" ;;  # user.json (learned words), typing traces, downloaded voice models
esac; }

# The settings a run needs on top of the defaults: learning off, update checks and nags off.
apply_settings() { local d; d=$(domain_of "$1"); case $1 in
  projectkey) defaults write "$d" MigratedInputMethodDefaults -bool YES
              defaults write "$d" RememberChoices -bool NO ;;
  vchewing) defaults write "$d" FetchSuggestionsFromPerceptionOverrideModel -bool NO
            defaults write "$d" UserPhrasesDatabaseBypassed -bool YES
            defaults write "$d" CheckUpdateAutomatically -bool NO ;;
  zingime) defaults write "$d" ChineseSelectionMemoryEnabled -bool NO
           defaults write "$d" SentenceMemoryEnabled -bool NO
           defaults write "$d" EnglishUsageMemoryEnabled -bool NO
           defaults write "$d" CheckUpdateAutomatically -bool NO ;;
  mcbopomofo|plainbopomofo) defaults write "$d" CheckUpdateAutomatically -bool NO ;;
  lingxi) printf '{"personal_learning": false}\n' > "$AS/0c/settings.json" ;;
  apple) defaults write "$d" AdjustWordFrequencyZhuyin -bool NO
         defaults write "$d" adjustWordFrequency -bool NO ;;
  # ChiaKey has no learning switch; its learning DB was moved aside with the rest. Its prefs are "true"/"false" strings.
  chiakey) defaults write "$d" ShouldAutoUpdateApplication -string false
           defaults write "$d" ShouldAutoUpdateLexicon -string false
           defaults write "$d" ShouldCheckUpdateOnLaunch -string false
           mkdir -p "$AS/ChiaKey" && cp -cR "$PK/aside/chiakey/data.1/Lexicons" "$AS/ChiaKey/" ;;
  gouge) defaults write "$d" GougeLearnsChoices -bool NO
         defaults write "$d" GougeChecksForUpdates -bool NO
         defaults write "$d" GougeSyncsWithICloud -bool NO ;;
  taipo) defaults write "$d" learningEnabled -bool NO
         defaults write "$d" typingTraceEnabled -bool NO ;;
  # RuhI defaults to the Hsu layout; the driver types Dachen. variant_memory_enabled is its variant-form (台/臺) learning;
  # its recent-word cache (user_cache_lm.tsv) and user bigrams have no switch and start empty in the moved-aside folder.
  ruhi) mkdir -p "$AS/RuhI" && printf '{"chinese_keyboard_mode": "standard", "initial_keyboard_mode": "standard", "variant_memory_enabled": false}\n' > "$AS/RuhI/config.json" ;;
esac; }

# Keys that are state, not settings, and stay when the rest of the domain is reset: ZingIME's trial, onboarding and
# updater state (resetting the trial would sidestep its licence); the Chinese engine's finished data migrations.
keep_of() { case $1 in
  zingime) echo '^(TrialStartDate|TrialReminderLastShownDay|OnboardingCompletedVersion|NumericKeypadDefaultMigrated|SU.*|NextUpdateCheckDate|ZingIMEUsageStats\..*|BopomofoFontAnnotationSupportMenuItemEnabledByInstalledFontsCheck_V1|NSWindow Frame .*)$' ;;
  apple) echo '^migrationComplete.*$' ;;
  gouge) echo '^(GougeLastRunVersion|GougeLastUpdateCheck|GougeSyncDeviceID|GougeDogCelebrated|GougeUnreadNotesFrom)$' ;;
esac; }

quit_im() {  # deselect it first: the system relaunches a selected input method that is killed
  local app; app=$(app_of "$1")
  "$TIS" select com.apple.keylayout.ABC > /dev/null
  pkill -f "^$app/Contents/" 2>/dev/null
  for _ in $(seq 50); do pgrep -f "^$app/Contents/" >/dev/null || break; sleep 0.2; done
  pkill -9 -f "^$app/Contents/" 2>/dev/null; sleep 2
  ! pgrep -f "^$app/Contents/" >/dev/null
}

im_version() {  # version build exe-sha256
  local app exe; app=$(app_of "$1"); exe=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$app/Contents/Info.plist")
  local ext=""  # 0c's engine and ZingIME's and ChiaKey's lexicons live outside the bundle and can update themselves
  case $1 in
    chiakey) ext=" ext:$(find "$AS/ChiaKey/Lexicons/versions" -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256 | cut -c1-16)" ;;
    lingxi) ext=" ext:$(find "$AS/0c/bin" -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256 | cut -c1-16)" ;;
    zingime) ext=" ext:$(find "$AS/ZingIME/Lexicon" -type f ! -name last-check.json -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256 | cut -c1-16)" ;;
  esac
  echo "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist" 2>/dev/null || echo -) $(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$app/Contents/Info.plist") $(shasum -a 256 "$app/Contents/MacOS/$exe" | cut -d' ' -f1)$ext"
}


isolate() {
  local code=$1 A=$PK/aside/$1 d n=0 p
  if [ -e "$A" ]; then log "isolate $code: $A exists (a restore did not finish); refusing"; return 1; fi
  mkdir -p "$A"
  quit_im "$code" || { log "isolate $code: cannot quit"; return 1; }
  d=$(domain_of "$code")
  if [ -n "$d" ]; then
    if defaults read "$d" >/dev/null 2>&1; then
      defaults export "$d" "$A/prefs.plist" || return 1
      [ -e "$PK/state/prefs-$d.plist" ] || cp "$A/prefs.plist" "$PK/state/prefs-$d.plist"
      if [ -n "$(keep_of "$code")" ]; then
        python3 -I -c 'import sys,plistlib; print("\n".join(plistlib.load(open(sys.argv[1],"rb")).keys()))' "$A/prefs.plist" \
          | grep -Ev "$(keep_of "$code")" | while IFS= read -r k; do [ -n "$k" ] && defaults delete "$d" "$k"; done
      else
        defaults delete "$d"
      fi
    else
      touch "$A/prefs.absent"
    fi
  fi
  : > "$A/data.list"; : > "$A/data.sha256"
  while IFS= read -r p; do
    [ -z "$p" ] && continue
    n=$((n + 1))
    if [ -e "$p" ]; then
      find "$p" -type f -print0 | xargs -0 shasum -a 256 >> "$A/data.sha256"
      mv "$p" "$A/data.$n" || { log "isolate $code: cannot move $p"; return 1; }
      printf '%s\tpresent\t%s\n' "$n" "$p" >> "$A/data.list"
    else
      printf '%s\tabsent\t%s\n' "$n" "$p" >> "$A/data.list"
    fi
  done < <(data_of "$code")
  cp "$A/data.sha256" "$PK/state/data-$code.sha256" 2>/dev/null
  apply_settings "$code"
  if [ "$code" = projectkey ]; then
    local set=${PK_MODELSET:-2026-12-11}  # the model set the run uses, so that the installed one's own download does not decide it
    local m="$AS/ProjectKey/models/$set"
    mkdir -p "$m" && cp -c "$PK/models-$set"/{data.txt,bigram.bin,chars.bin,sentence.bin} "$m"/ && printf '%s\n' "$set" > "$m/models-version.txt" || return 1
    (cd "$m" && shasum -a 256 -c --quiet "$PK/models-$set.sha256") >> "$LOG" 2>&1 || { log "isolate projectkey: model SHA-256 mismatch"; return 1; }
  fi
  touch "$A/ISOLATED"
  log "isolated $code ($(im_version "$code"))"
}

restore() {
  local code=$1 A=$PK/aside/$1 d n st p ok=1
  [ -e "$A" ] || return 0
  quit_im "$code" || { log "restore $code: cannot quit"; ok=0; }
  if [ -f "$A/data.list" ]; then
    while IFS=$'\t' read -r n st p; do
      if [ "$st" = present ] && [ ! -e "$A/data.$n" ]; then
        if [ -e "$p" ]; then continue; fi  # already moved back by an earlier, interrupted restore
        log "restore $code: aside copy of $p missing"; ok=0; continue
      fi
      rm -rf "$p"
      if [ "$st" = present ]; then mv "$A/data.$n" "$p" || { log "restore $code: cannot move back $p"; ok=0; }; fi
    done < "$A/data.list"
    if [ -s "$A/data.sha256" ]; then
      if shasum -a 256 -c --quiet "$A/data.sha256" >> "$LOG" 2>&1; then
        log "restore $code: data SHA-256 verified ($(wc -l < "$A/data.sha256" | tr -d ' ') files)"
      else log "restore $code: DATA SHA-256 MISMATCH"; ok=0; fi
    fi
  fi
  d=$(domain_of "$code")
  if [ -n "$d" ]; then
    defaults delete "$d" 2>/dev/null
    if [ -f "$A/prefs.plist" ]; then
      defaults import "$d" "$A/prefs.plist"
      defaults export "$d" "$A/prefs-after.plist"
      if python3 -I -c 'import sys,plistlib; l=lambda f: plistlib.load(open(f,"rb")); sys.exit(l(sys.argv[1]) != l(sys.argv[2]))' "$A/prefs.plist" "$A/prefs-after.plist"; then
        log "restore $code: prefs $d identical to the original"
      else log "restore $code: PREFS $d DIFFER"; ok=0; fi
    # A deleted domain can stay behind as an empty plist, which `defaults read` prints as "{}".
    elif [ -n "$(defaults read "$d" 2>/dev/null | tr -d ' \n{}')" ]; then log "restore $code: PREFS $d still present"; ok=0
    else log "restore $code: prefs $d absent, as before"; fi
  fi
  if [ $ok = 1 ]; then rm -rf "$A"; log "restored $code"; else log "restore $code INCOMPLETE: $A kept"; return 1; fi
}
