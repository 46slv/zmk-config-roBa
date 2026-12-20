# roBaの実機ビルドと書き込み記録

Windowsの詳細画面に右・左の「実機のビルド」と「前回の手動書き込み記録」を別々に表示します。旧ファーム、未接続、未応答の場合は「未確認」です。電池残量やファイル日時、右側のIDから左側のIDを推測しません。

## 左右一組で保管

GitHub Actionsの Build から roBa-pair-<commit>-<run>-<attempt> を保存してください。manifest.json と roBa_R-<ID>.uf2／roBa_L-<ID>.uf2 を含みます。完全なGitコミット、一組のID、各UF2のSHA-256、CIへのリンクを記録しています。戻したいIDの組から左右のファイルを選べます。組に settings_reset は入りません。必要な版はActionsの保持期限内に保存してください。

ビルドIDは実機が報告した識別ラベルです。実機がUF2の全バイトを再ハッシュしたことや、後で変更された設定・配列が同じことを保証しません。CIの部分再実行で別試行が混ざった場合は拒否するため、両側を同じ試行で再ビルドしてください。

ローカルの場合は [通常のビルド手順](BUILD_AND_FLASH_NOTES.md) のNixシェルでクリーンなコミットを使います。ビルド組名は作り直すたびに変え、左右で同じ値を使います。組名なしは従来どおり作成できますが、実機での識別とペア検証はできません。

~~~bash
export ROBA_BUILD_SET="local-$(date -u +%Y%m%dT%H%M%S)"
just build roBa_R -p
just build roBa_L -p
R=config/zmk-config-roBa
F=firmware/zmk-config-roBa
python3 "$R/tools/roba_firmware_pair.py" \
  --commit "$(git -C "$R" rev-parse HEAD)" --build-set "$ROBA_BUILD_SET" \
  --right "$F/roBa_R-seeeduino_xiao_ble.uf2" \
  --left "$F/roBa_L-seeeduino_xiao_ble.uf2" \
  --out "$F/pair-$ROBA_BUILD_SET"
~~~

## 書き込みの記録は手動

自分で指定側に書き込んだ**後**で下のコマンドを実行します。対象UF2がmanifestのSHA-256と一致した場合だけ、その側の欄を更新します。ファームを書き込むコマンドではありません。

~~~powershell
.\windows\Record-RoBaFlash.ps1 -Manifest .\保存したビルド組\manifest.json -Side R -ConfirmedAlreadyFlashed
~~~

左を実際に書いた後は -Side L で別に記録します。左右の記録が異なる版でも、記録どおり表示します。表示の「再取得」で更新します。

## 通信と旧ファーム

- 12バイトの状態パケット、USB Input Report ID 1、BLE状態characteristic末尾1001は変更なし。新しい読み取り口はUSB Feature Report ID 2、および右の暗号化BLE characteristic末尾1002です。
- 左は既存の暗号化済み分割リンクで右へ自身のIDを返す場合に限ります。右は新規接続や再ペアリングを試みません。新しい右＋旧い左は右のみ、新しい左＋旧い右では両方「未確認」が正常です。左右が新しくても左が応答しない場合は「未確認」です。
- 付加パケットは版1、存在フラグ1バイト、右8バイト、左8バイト。値が取れなくても、従来のレイヤー・電池を表示します。入力内容や認証情報は追加送信しません。
- 実機の書き込み、混在ペア、USB/BLEからの実際の応答は別確認です。Windowsの自動テストは旧パケット、片側だけのIDと手動記録との分離を検証します。
