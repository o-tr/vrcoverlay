# QR 動画の作成サーバー

画面は Vite でビルドした静的ファイルを nginx が配信し、作成 API は Node.js 24 上の Hono が提供します。C++ の `anchor-board` が QR を描画します。MP4 は FFmpeg で、WebM は内蔵の VP8 エンコーダーで作成します。作品ページへのアクセスや作品のダウンロードは行いません。ブラウザーに S3 の書き込み権限は渡しません。

## S3 と起動方法

AWS SDK のリージョンは `auto`、パス形式は `forcePathStyle: true` です。バックエンドが直接アップロードします。

- S3 互換ストレージに専用バケットを用意します。バケットの作成やアクセス設定の変更はアプリから行いません。
- 作成サーバーには選択した形式の接頭辞（既定は `v6/`）の読み取り・書き込み・未完了の分割アップロードの中断を許可します。未作成オブジェクトの HEAD が 404 になる権限も必要です。Amazon S3 の場合は [HeadObject の権限](https://docs.aws.amazon.com/AmazonS3/latest/API/API_HeadObject.html) を参照してください。403 やタイムアウトを未作成とは扱いません。
- VRChat は公開 URL（例：`https://media.example.org/movies/v6/<SHA-256>.mp4`）を直接読みます。このパスでは認証なしの GET・HEAD とバイト範囲の取得が必要です。書き込みと一覧取得は一般に公開しません。
- 作成画面と API に独自のアカウント機能はありません。外部から利用させる場合は作成 API の利用者制限やレート制限をリバースプロキシ側で行ってください。

プロジェクト直下で `.env.example` を `.env` にコピーし、接続先・バケット名・公開ベース URL の例を実環境の値に置き換えます。`S3_NORMAL_ACCESS_KEY` と `S3_NORMAL_SECRET_KEY` に専用の値を設定します。`.env` は Git と Docker のビルド対象から除外しています。作成側と Windows 側で `url-patterns.txt` を揃えてください。

~~~sh
docker compose up -d --build
~~~

[作成画面](http://127.0.0.1:17864/) を開きます。`web`（nginx）が画面を配信し、`/api/` を `generator` に中継します。Compose はこの PC のループバックだけで待ち受けます。作品 URL を入力し、初回のみ長さを指定します。作成済みの場合は保存されている長さと URL を返します。サーバーを止めても S3 の動画は削除されません。

## 画面の開発

`generator/` で API と Vite の開発サーバーを別々に起動します。API の起動には、上記の S3 の 5 変数、ビルド済みの `anchor-board` が必要です。MP4 を作成する場合は FFmpeg と ffprobe も用意してください。Vite は `/api` を `127.0.0.1:3000` に中継します。

~~~sh
npm ci --ignore-scripts
node --env-file=../.env server.mjs
npm run dev
~~~

画面のソースは `web/`、ブラウザーと API で共有する URL の処理は `shared/`、本番の nginx 設定は `nginx.conf.template` です。`npm run build` の出力は `dist/` です。

## 生成と再利用

1. `POST /api/jobs` に JSON で `{"url":"https://www.netflix.com/watch/81756595","seconds":8679}` を送ります。作成画面と API は Netflix・ニコニコ動画・ABEMA の対応する視聴 URL からクエリをすべて取り除き、その後で URL を許可リストと照合します。ほかのサービスでは `utm_source`・`gclid`・`fbclid` など既知の計測用パラメーターだけを除去します。フラグメントは受け付けません。許可リストに合わない URL は生成や S3 の照会を行いません。視聴者のアプリも QR の URL を従来どおり照合します。
2. キーは選択した形式の接頭辞（既定は `v6/`）と、上記の処理後の URL の SHA-256（小文字の 64 桁）と拡張子（`.mp4` または `.webm`）の連結です。長さを変えてもキーは変わりません。既存なら 200 で `movieUrl`、`seconds`、`reused: true` を返します。`seconds` を省略した場合は既存動画の取得のみ可能です。
3. 新規の場合は 202 と `key` を返します。`GET /api/jobs/<key>` で `queued`、`generating`、`uploading`、`ready` または `failed` を確認できます。Web 画面では作成中の URL に `#job=<key>` が付きます。再読み込みすると、そのキーで進捗の取得を再開します。完了・失敗・期限切れでキーは消えます。同時に同じ URL を送った場合も 1 回だけ生成します。同時に処理するジョブは 1 件、待ち行列は最大 8 件です。1 件の処理は最大 30 分、一時ファイルは 128 MiB 以内です。
4. 生成が正常終了したファイルを S3 へ送信します。MP4 は送信前に尺・フレーム数・形式を ffprobe で確認します。16 MiB を超えるデータは分割して送ります。[条件付き書き込み](https://docs.aws.amazon.com/AmazonS3/latest/userguide/conditional-writes.html) を使い、保存後は HEAD で容量と `seconds` メタデータを照合します。作成用の一時ファイルは削除します。
5. 完了後、作成状況は 15 分間保持します。再起動後や期限後も同じ作品 URL を送れば S3 の既存動画を利用できます。長さを誤って登録したときは、運用者が対象オブジェクトを確認したうえで差し替えてください。画面からの上書きはできません。

既定の v6 の MP4 は 1024×576、H.264、1 fps（QR の更新と同じ）、30 秒間隔のキーフレーム、無音 AAC（8 kHz モノラル）で、3 時間で約 12 MB です。四隅の QR は 1 マスを 8×8 px とし、H.264 の変換ブロックの境界に揃えています。解像度だけを下げると境界がずれて容量が増えるので、変更するときは 1 マスを 8 px の倍数に保ってください。中央の QR は HTTPS の作品 URL そのものです。プレイヤーのタイトルや操作バーに隠れにくいよう、四隅の QR は上端から約 10%、下端から約 15% 離しています。誤り訂正レベルはすべて H です。四隅は 17 桁の数字で、`((41 × 4 + 位置) × 86400 + 経過秒数) × 2^32 + 照合値` です。位置は左上から時計回りに 0〜3、照合値は URL の FNV-1a 32 ビット値です。照合値は別の動画の時計を取り違えないために使います。この値から URL を検索する仕組みはありません。

以前の動画は `v3/`（960×540・5 fps）、`v4/`（960×540・1 fps）、`v5/`（888×496・1 fps）にあり、新規の動画は既定で `v6/` に保存します。以前の動画の四隅は `VRC3:A:000094:XXXXXXXX` の形式です。新しい視聴アプリは両方の形式を読めるので、以前の MP4 URL は引き続き使えます。`v6/` に対応する前の視聴アプリは新しい動画を読めないため、先に視聴アプリを配布してください。作成 API は新しい形式だけを照会し、以前の動画を上書き・削除しません。移行時は `v3/`・`v4/`・`v5/` の公開読み取りを維持したまま、`v6/` の公開読み取りと作成用権限を追加してください。

### 中央時計の試験運用

API の環境変数に `QR_MOVIE_FORMAT=v7` を設定すると、中央の QR だけを毎秒更新します。中央は `V7:00094:https://…`（経過秒数は 5 桁）、四隅は `V7:A:XXXXXXXX`（位置 A〜D と URL の照合値）です。解像度、フレームレート、誤り訂正レベルは v6 と同じです。

先に v7 対応の視聴アプリを配布し、`v7/` にも上記のストレージ権限を設定してください。旧アプリでは v7 の同期ができません。中央が隠れると四隅で位置を追跡し、再生中の時刻は最後の観測から最大 20 秒間推定します。中央が再び読めるまでシークや一時停止は検出できません。

既存の MP4 を維持するには、切り替え後も以前の接頭辞の公開読み取りを残してください。未指定または `QR_MOVIE_FORMAT=v6` で既定の四隅の時計に戻ります。

### 動画形式の選択

Compose では `.env`、Kubernetes では作成 API の環境変数 `QR_MOVIE_FORMAT` で指定します。指定を変えると保存先も変わります。以前のリンクを維持するために、旧形式の公開読み取りは残してください。

| 設定値 | 出力 | QR の 1 マス | 時刻 | S3 の接頭辞 |
|---|---|---|---|---|
| `v6`（既定） | MP4 1024×576 | 8×8 px | 四隅 | `v6/` |
| `v7` | MP4 1024×576 | 8×8 px | 中央 | `v7/` |
| `v7-webm` | WebM 1024×576 | 8×8 px | 中央 | `v7-webm/` |
| `v7-webm-2px` | WebM 256×144 | 2×2 px | 中央 | `v7-webm-2px/` |

WebM は VP8・1 fps で音声トラックを含みません。配信時の Content-Type は `video/webm` です。v7 対応の視聴アプリを先に配布し、利用する VRChat プレイヤーで再生とシークを確認してください。

軽量版を試すには `QR_MOVIE_FORMAT=v7-webm-2px` を指定し、`v7-webm-2px/` に上記のストレージ権限を設定してから API を起動します。生成時には FFmpeg も ffprobe も起動しません。2×2 px 版は 4×4 px のブロックに入る 16 通りの QR パターンを符号化し、時計の細い線は別に処理します。8×8 px 版は 4×4 px の単色タイルを使います。両形式とも 30 秒ごとにキーフレームを置き、シーク表をファイルの先頭に書くために圧縮済みのクラスタをメモリに保持します。

単体での生成と検証には PowerShell 7.4 以降を使用します。検証には FFmpeg、ffprobe、ビルド済みの `anchor-tests` が必要です。

~~~powershell
$url = 'https://www.netflix.com/watch/81756595'
build/Release/anchor-board.exe --url $url --webm-2px 8679 > small.webm
build/Release/anchor-board.exe --url $url --center-clock --webm 8679 > full.webm
./tests/check-qr-movie.ps1 -Url $url -Seconds 8679 -Movie small.webm -EveryFrame
~~~

## 配置とテスト

[配置例](../deploy/generator) は 1 レプリカの Deployment（nginx と API の 2 コンテナ）と ClusterIP Service、ポート 3000（nginx の 8080 へ転送）、`/api/healthz`、一時作業用 `emptyDir` で構成します。実環境の値は非公開の overlay で設定します。同じ名前空間に `vrcoverlay-s3` Secret を別途用意し、`S3_NORMAL_ACCESS_KEY` と `S3_NORMAL_SECRET_KEY` を設定してください。GHCR の 2 つのイメージ（`vrcoverlay-generator` と `vrcoverlay-generator-web`）のタグは実際にビルドした版に合わせてください。

ローカルでは Git の対象外の `deploy/local/kustomization.yaml` に以下を置けます。`deploy/local/config.env` に `PUBLIC_ORIGIN`（作成画面の HTTPS オリジン）と次の表の S3 の 3 項目を設定してください。認証情報はこのファイルに含めません。

~~~yaml
apiVersion: kustomize.config.k8s.io/v1beta1
kind: Kustomization
resources:
  - ../generator
configMapGenerator:
  - name: vrcoverlay-config
    behavior: merge
    envs:
      - config.env
~~~

| 設定 | 指定方法・既定値 |
|---|---|
| `S3_NORMAL_ENDPOINT` | 必須。API から接続する S3 互換ストレージの URL |
| `S3_NORMAL_BUCKET` | 必須。専用バケットの名前 |
| `S3_NORMAL_PUBLIC_BASE_URL` | 必須。視聴者がアクセスする URL（例：`https://media.example.org/movies`） |
| `QR_MOVIE_FORMAT` | `v6`（上記の動画形式から選択） |
| `MAX_SECONDS` | 14400（4 時間、設定可能な上限は 86400） |
| `URL_PATTERNS` | プロジェクト直下の `url-patterns.txt` |
| `PUBLIC_ORIGIN` | 未指定時はローカルホスト。指定する場合は末尾の / を省略 |
| `API_UPSTREAM` | nginx の中継先。`127.0.0.1:3000`（Compose では `generator:3000`） |

`S3_NORMAL_PUBLIC_BASE_URL` は画面の Content-Security-Policy にも使うため、`web` コンテナにも同じ値を末尾の / なしで指定します。

`tests/check-qr-movie.ps1` の `-Endpoint` で配信を確認する際は、`-PublicBaseUrl` または環境変数 `S3_NORMAL_PUBLIC_BASE_URL` で照合先を指定します。

以下のテストは本番バケットや視聴アカウントを使用しません。プロジェクト直下で実行します。

~~~sh
docker compose --env-file .env.example config --quiet
kubectl kustomize deploy/generator
docker build -f generator/Dockerfile --target test .
~~~

Windows で直接テストする場合は Node.js 24、FFmpeg、ffprobe と Windows ビルドを用意します。

~~~powershell
npm ci --prefix generator --ignore-scripts
$env:ANCHOR_BOARD = (Resolve-Path .\build\ci\Release\anchor-board.exe).Path
npm test --prefix generator
~~~

ローカルの S3 互換実装でも確認できます。検証には [SeaweedFS の単体起動](https://github.com/seaweedfs/seaweedfs#quick-start) を使用しました。テスト用の認証情報と公開ベース URL を指定し、実環境と分離してください。
