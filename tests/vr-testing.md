# ダミー HMD での追跡試験

Windows x64 の開発環境専用です。視聴アプリと SteamVR 入力は配布用のビルドを使います。ダミー HMD と出力測定用のコンポーネントは隔離環境だけで動かします。

## 入力と測定

`anchor-scene` は左右に QR スクリーンを描いて SteamVR に提出します。自動試験中はデスクトップウィンドウを作りません。視聴アプリが開けるのは試験用のローカルページだけです。ページの前に許可外の URL を提示し、許可したページが 1 回だけ開くことも確認します。

- `-ViewerFirst` を `-Direct` と組み合わせると、ビューアが SteamVR を勝手に起動せず待機し、後から起動した隔離シーンに接続して同期できることを確認します。
- `-Direct` ではスクリーンの移動、角の遮蔽、2 秒間の消失、復帰を順に試し、短い遮蔽で再生が途切れないことを確認します。
- `-Occlusion` はすべての QR を 12 秒間隠し、10 秒後の非表示とミュート、同じページでの復帰を検証します。再び隠し、最後の QR から 60 秒でページが閉じることを確認します。
- `-Occlusion -CustomSettings` はテスト専用ファイルで追跡間隔 27 ms、最大 25 fps、中央 QR 1100 ms、非表示・消音 3 秒、ページ終了 16 秒を指定します。再探索開始から 2 秒で 1800 ms 間隔の待機に移り、入力断と誤認せずに復帰できるかも調べます。実際の表示状態とビューアのイベント両方で時刻を照合します。どの試験でも普段の `settings.ini` は参照しません。
- `-Walk` では HMD の位置を固定し、ゲーム内の横移動、前後移動、旋回、反転、停止を再現します。定速で横移動中の `display_ms` は最終映像の左右の縁のずれを移動速度からミリ秒に換算した概算値です。正なら遅れ、負なら先行です。`display_abs_ms` はその絶対値です。`pose_ms` は最新のシーン座標と SteamVR に設定された位置を比較するため、最終映像とは異なる値になります。
- `-Hold` では、四隅のうち 1 個だけが見える区間、時刻の入った中央だけが見える区間、全体の復帰、再び角 1 個という順に試します。復帰時にシークします。
- `-Sweep` では仮想 HMD が 90 Hz で動作します。10 秒間で左右への回転、速い往復、横を向いて戻る動きと、うなずき約 10 度、首の傾き約 6 度、左右各 12 cm・上下各 4 cm・前後各 7 cm の移動を組み合わせます。最速の 4 秒間は中央と角 3 個を隠します。
- `-EyeWidth` と `-EyeHeight` は片眼の提出サイズ、`-ResizeWidth` と `-ResizeHeight` は再生開始後に切り替えるサイズです。`-Bgra` で色形式を変えられます。`-OffAxis` は左右で異なる視野と 69 mm の瞳孔間距離を試します。試験シーンは投影行列から視線を計算し、視聴アプリは各眼の投影範囲を個別に取得します。`-FullSize` はテスト HMD の推奨解像度を提出サイズに合わせます。指定しないと、大きなテクスチャの右と下に空き領域が残る場合も検証できます。
- `-DynamicResolution` はダミー HMD の `SetRecommendedRenderTargetSize` で縦横を初期値の 80%、100%、90%、80%、90%、100% に変えます。シーンと視聴アプリは別々に OpenVR から変更を受け取ります。`-ReuseTexture` では同じ画像の一部に描画して `VRTextureBounds_t` で指定し、`-IgnoreRecommendation` では変更後も元のサイズで描画します。`-Hold` と組み合わせると、最初の変更以降に測定したすべての左右の重なりを検査します。
- `-RestartViewer` は隔離シーンの許可外 URL を検出した最初のテスト用ビューアだけを強制終了し、新しく起動したビューアの再接続と再生を確認します。各自動試験で、起動時の `vrserver` と `vrcompositor` が試験シーン終了まで継続して動作したことを確認します。
- 本番用のアドオンが GPU で合成前の左右画像を渡し、視聴アプリが要求したフレームだけを読みます。検証側はダミー HMD の `IVRVirtualDisplay` に届いた最終出力を使います。この出力は追跡に渡しません。

首振り試験では 2 通りのずれを測ります。`scene.log` は SteamVR の絶対座標に固定したオーバーレイと既知のスクリーンを両目に投影し、各フレームで視野内にある最大 18 点の最大誤差を記録します。`optical.log` は仮想 HMD に渡された最終画像から、スクリーンの外側に描いた色の目盛りと RGB 動画の境界の距離を測ります。各目の縦横 16 本ずつの走査線を使い、目盛りを判別できない交点は除外します。画像の保存は行いません。出力には測れた境界の数、中央値、95・99 パーセンタイル、最大値とその時刻、3 px を超える箇所があったフレーム数が含まれます。

## 隔離環境

`tests/nullvr.ps1 -Isolated` はリポジトリ直下の `build/motion-test/` を使用します。あらかじめ通常の SteamVR を終了し、ダミー専用のランタイムを用意してください。インストール先へのリンクは使えません。

| 相対パス | 内容 |
|---|---|
| `runtime/` | 独立した SteamVR のテスト用コピー。ドライバーは sweep のみ。標準の null が残っていても無効化されます |
| `sdk/` | [OpenVR ドライバー用のヘッダー](https://github.com/ValveSoftware/openvr/blob/master/headers/openvr_driver.h) |
| `fixtures/` | 任意のテスト用バイナリのビルド先 |
| `null-test/` | 実行ごとの試験用設定と直近のログ。画像の書き出しは別途 `-Evidence` を指定した場合のみ |

~~~powershell
pwsh -NoProfile -File installer/build.ps1 -Build build/ci
$work = (Resolve-Path -LiteralPath build/motion-test).Path
cmake -S . -B "$work/fixtures" -A x64 "-DOVERLAYSYNC_TEST_SDK:PATH=$work/sdk"
cmake --build "$work/fixtures" --config Release --target driver_sweep
~~~

ビルドではファイルの配置や登録は行いません。すべての試験で `runtime/drivers/sweep/bin/win64/driver_sweep.dll` と `runtime/drivers/sweep/driver.vrdrivermanifest` を使います。仮想ディスプレイは HMD 自身が提供します。

~~~json
{"name":"sweep","directory":"","alwaysActivate":false,"resourceOnly":false,"hmd_presence":["*.*"]}
~~~

インストーラーの試験は、隔離済みの `runtime/bin/win64/` から SteamVR の配置確認用の実行ファイル 3 個だけを専用の空フォルダーにコピーします。テスト用セットアップはその一時配置にのみ書き込み、スタートメニュー、レジストリ、WebView2 を変更しません。OverlaySync と ReShade の両方の利用規約に同意したときだけ導入・更新できること、規約の原文と配布ファイルが一致すること、競合時の中止、削除、変更済みファイルの保存を検査します。配布版のサイレント実行では同意を代行できません。

~~~powershell
pwsh -NoProfile -File installer/smoke.ps1 -Build build/ci
~~~

追跡試験には、隔離コピーの `runtime/bin/win64/` に `build/ci/Release/OverlaySync.addon64`、`build/installer-tools/ReShade64.dll`（ファイル名を `dxgi.dll` に変更）、`installer/ReShade.ini`（読み取り専用）を置きます。アドオンは ReShade 6.9.1 の API 21 を使います。通常の SteamVR への手動コピーは行いません。

~~~powershell
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Walk -FullSize -EyeWidth 2116 -EyeHeight 2116
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Direct -ViewerFirst
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Occlusion -FullSize
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Occlusion -CustomSettings
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Sweep -SeekOnly -OffAxis -FullSize -EyeWidth 2096 -EyeHeight 2424
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Direct -SeekOnly -EyeWidth 1304 -EyeHeight 1520 -ResizeWidth 2144 -ResizeHeight 2320 -FullSize
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Hold -SeekOnly -EyeWidth 1728 -EyeHeight 1856 -Bgra
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Hold -SeekOnly -DynamicResolution -OffAxis -EyeWidth 2080 -EyeHeight 2400 -ReuseTexture
pwsh -NoProfile -File tests/nullvr.ps1 -Build build/ci -Isolated -Direct -SeekOnly -RestartViewer -EyeWidth 1440 -EyeHeight 1600 -ResizeWidth 3040 -ResizeHeight 3256
~~~

各試験は 1 本ずつ実行します。隔離環境からアドオンだけを外した状態で `-Direct -MissingInput` を指定すると、QR が画面に映っていても位置が確定せず、再生も始まらないことを確認できます。照合用の時刻と姿勢は視聴アプリに渡していません。結果が示すのはこの合成シーンでの位置と同期の精度です。実機での描画や無線転送の遅延は含みません。

## 2×2 WebM の距離と角度を変える試験

`projection-replay` は左右で非対称の視野を使い、幅 8.45 m のスクリーンを距離 7.5〜30 m に置いたときの検出数、推定した幅と四隅の誤差を出力します。v9 の 256×144 の画像をそのまま投影します。最後の列は視点を右に 25 cm、上に 5 cm、手前に 10 cm ずらしたあとの四隅の最大誤差です。

PowerShell 7.4 以降と FFmpeg を使って、先頭の 32 秒間を 1 秒につき 1 枚ずつ照合する例です。`$url` は動画に記録した作品 URL、`$file` はローカルの QR 動画です。

~~~powershell
cmake --build build/ci --config Release --target projection-replay
ffmpeg -v error -nostdin -i $file -frames:v 32 -pix_fmt gray -f rawvideo - |
    & build/ci/Release/projection-replay.exe $url 1 32
~~~
