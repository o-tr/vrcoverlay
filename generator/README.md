# QR 動画の作成サーバー

画面は Vite でビルドした静的ファイルを nginx が配信し、作成 API は Node.js 24 上の Hono が提供します。C++ の `anchor-board` が QR を描画し、内蔵の VP8 エンコーダーで WebM を作成します。作品の映像や音声はダウンロードしません。ブラウザーに S3 の書き込み権限は渡しません。

## S3 と起動方法

AWS SDK のリージョンは `auto`、パス形式は `forcePathStyle: true` です。バックエンドが直接アップロードします。

- S3 互換ストレージに専用バケットを用意します。バケットの作成やアクセス設定の変更はアプリから行いません。
- 作成サーバーには `v9/` 以下の読み取り・書き込み・未完了の分割アップロードの中断を許可します。未作成オブジェクトの HEAD が 404 になる権限も必要です。Amazon S3 の場合は [HeadObject の権限](https://docs.aws.amazon.com/AmazonS3/latest/API/API_HeadObject.html) を参照してください。403 やタイムアウトを未作成とは扱いません。
- VRChat は公開 URL（例：`https://media.example.org/movies/v9/<SHA-256>.webm`）を直接読みます。このパスでは認証なしの GET・HEAD とバイト範囲の取得が必要です。書き込みと一覧取得は一般に公開しません。
- 作成画面と API に独自のアカウント機能はありません。外部から利用させる場合は作成 API の利用者制限やレート制限をリバースプロキシ側で行ってください。

プロジェクト直下で `.env.example` を `.env` にコピーし、接続先・バケット名・公開ベース URL の例を実環境の値に置き換えます。`S3_NORMAL_ACCESS_KEY` と `S3_NORMAL_SECRET_KEY` に専用の値を設定します。`.env` は Git と Docker のビルド対象から除外しています。作成側と Windows 側で `url-patterns.txt` を揃えてください。

~~~sh
docker compose up -d --build
~~~

[作成画面](http://127.0.0.1:17864/) を開きます。`web`（nginx）が画面を配信し、`/api/` を `generator` に中継します。Compose はこの PC のループバックだけで待ち受けます。作品 URL を入力すると作成済みの動画を自動で探します。初回は本編の長さを確認して作成します。サーバーを止めても S3 の動画は削除されません。

## 画面の開発

`generator/` で API と Vite の開発サーバーを別々に起動します。API の起動には、上記の S3 の 5 変数、ビルド済みの `anchor-board` が必要です。本番環境には FFmpeg と ffprobe は不要です。Vite は `/api` を `127.0.0.1:3000` に中継します。

~~~sh
npm ci --ignore-scripts
node --env-file=../.env server.mjs
npm run dev
~~~

画面のソースは `web/`、ブラウザーと API で共有する URL の処理は `shared/`、本番の nginx 設定は `nginx.conf.template` です。`npm run build` の出力は `dist/` です。

## URL の確認と作品情報

作成画面と API は Netflix・Prime Video・ニコニコ動画・ABEMA の対応する視聴 URL からクエリをすべて取り除き、ほかのサービスでは `utm_source`・`gclid`・`fbclid` など既知の計測用パラメーターだけを除去します。Prime Video の QR とキャッシュキーにはクエリなしの作品 URL を使い、視聴アプリがページを開くときに `?autoplay=1` を付けます。フラグメントは受け付けません。許可リストに合わない URL は配信元や S3 に問い合わせません。

- URL 入力時は `POST /api/lookup` に JSON で `{"url":"https://www.nicovideo.jp/watch/sm9"}` を送ります。照会だけで生成は始まりません。作成済みなら `state: "ready"` と `movieUrl`、作成中なら現在の進捗と `key` を返します。未作成なら `state: "missing"` と `title`、`seconds` を返します。取得できない項目は `null` です。
- 作成済みの場合は QR 動画の URL を先に表示します。`seconds` は保存済み WebM の長さです。配信元の情報がキャッシュにあれば `title` と `contentSeconds` を返します。`fetchMetadata: true` の場合は同じ JSON を `POST /api/metadata` に送り、タイトルと本編の秒数を追加で表示できます。この照会が失敗しても動画 URL は使えます。
- ニコニコ動画（`sm`・`so`）は `ext.nicovideo.jp` の `getthumbinfo`、ABEMA は `abema.tv` の対象エピソードにある公開 JSON-LD の `VideoObject` を使います。サーバーから HTTPS で取得し、Cookie・元のクエリは送りません。リダイレクトには追従せず、取得は最長 3 秒です。Netflix・Prime Video や長さを取得できない場合は手入力します。
- 作品情報のキャッシュは API プロセスのメモリ内で最大 1,024 件です。同じ URL の同時照会はまとめ、長さを取得できた場合は 24 時間、取得できなかった場合は 1 分間保持します。照会で長さを取得できなかったときは作成時に一度再確認します。保存済み WebM の確認結果は URL 照会に限り 1 分間再利用します。キャッシュは再起動で消えます。タイトルは S3 に書き込みません。

## 生成と再利用

1. `POST /api/jobs` に JSON で `{"url":"https://www.netflix.com/watch/81756595","seconds":8679}` を送ります。秒数は 1 から `MAX_SECONDS` までの整数です。サーバーが配信元から取得した秒数と 1 秒でも違う場合は `409 Conflict` と `error`、正しい `seconds`、`title` を返し、生成しません。画面には正しい長さが反映されます。内容を確認してからもう一度作成を押してください。
2. キーは接頭辞 `v9/` と、上記の処理後の URL の SHA-256（小文字の 64 桁）と拡張子 `.webm` の連結です。長さを変えてもキーは変わりません。既存なら 200 で `movieUrl`、`seconds`、`reused: true` を返します。`seconds` を省略した場合は既存動画の取得のみ可能です。
3. 新規の場合は 202 と `key` を返します。`GET /api/jobs/<key>` で `queued`、`generating`、`uploading`、`ready` または `failed` を確認できます。Web 画面では作成中の URL に `#job=<key>` が付きます。再読み込みすると、そのキーで進捗の取得を再開します。完了・失敗・期限切れでキーは消えます。同時に同じ URL を送った場合も 1 回だけ生成します。同時に処理するジョブは 1 件、待ち行列は最大 8 件です。1 件の処理は最大 30 分、一時ファイルは 128 MiB 以内です。
4. 生成が正常終了したファイルを S3 へ送信します。16 MiB を超えるデータは分割して送ります。[条件付き書き込み](https://docs.aws.amazon.com/AmazonS3/latest/userguide/conditional-writes.html) を使い、保存後は HEAD で容量と `seconds` メタデータを照合します。作成用の一時ファイルは削除します。
5. 完了後、作成状況は 15 分間保持します。再起動後や期限後も同じ作品 URL を送れば S3 の既存動画を利用できます。長さを誤って登録したときは、運用者が対象オブジェクトを確認したうえで差し替えてください。画面からの上書きはできません。

## v9 動画と移行方法

作成サーバーの API・Web と視聴アプリのバージョンは v0.10.0 です。動画の形式と保存先は `v9/<SHA-256>.webm` のままです。v0.9.0 で作成した動画と URL は引き続き使えます。

v8 以前の動画は参照も上書きもしません。v8 以前から移行する場合は、作成サーバーと視聴アプリの両方を更新し、作品ごとに v9 動画を作成して VRChat に登録した URL を変更してください。

旧構成から移行するときは、非公開の設定で ConfigMap の参照を `overlaysync-config` に、Secret の参照を `overlaysync-s3` に合わせ、ストレージのアクセス権と公開パスに `v9/` を追加します。新しい Deployment `overlaysync-generator` の起動を確認し、Ingress などの転送先を Service `overlaysync-generator-svc` のポート 3000 に切り替えてください。

- 256×144、1 fps、VP8、音声トラックなし。Content-Type は `video/webm` です。利用する VRChat プレイヤーで再生とシークを確認してください。
- 中央の QR は黒地に白、1 マス 2×2 px、誤り訂正レベル L です。`V9:00094:https://…` の形式で作品 URL と経過秒数を記録します。中央の下には OverlaySync のロゴを表示します。
- 四隅は白い外枠と 8×8 マスの識別用パターンです。角の番号、向き、作品 URL の FNV-1a 32 ビット照合値を格納します。外枠の直線から画面の姿勢を測り、中央の QR の歪みを補正します。四隅だけで新しい作品を開くことはありません。
- 視聴アプリは中央が隠れても四隅で位置を追跡し、再生中の時刻は最後の観測から最大 20 秒間推定します。シークや一時停止の検出には中央の QR が必要です。
- 4×4 px のブロックに入る 16 通りの QR パターンを符号化します。キーフレームの間隔は 30 秒です。シーク表をファイルの先頭に書くため、圧縮済みのクラスタをメモリに保持します。

単体での生成と検証には PowerShell 7.4 以降を使用します。検証には FFmpeg、ffprobe、ビルド済みの `anchor-tests` が必要です。

~~~powershell
$url = 'https://www.netflix.com/watch/81756595'
build/Release/anchor-board.exe --url $url --webm 8679 > movie.webm
./tests/check-qr-movie.ps1 -Url $url -Seconds 8679 -Movie movie.webm -EveryFrame
~~~

## 配置とテスト

[配置例](../deploy/generator) は 1 レプリカの Deployment（nginx と API の 2 コンテナ）と ClusterIP Service、ポート 3000（nginx の 8080 へ転送）、`/api/healthz`、一時作業用 `emptyDir` で構成します。実環境の値は非公開の overlay で設定します。同じ名前空間に `overlaysync-s3` Secret を別途用意し、`S3_NORMAL_ACCESS_KEY` と `S3_NORMAL_SECRET_KEY` を設定してください。GHCR の 2 つのイメージ（`overlaysync-generator` と `overlaysync-generator-web`）のタグは実際にビルドした版に合わせてください。

ローカルでは Git の対象外の `deploy/local/kustomization.yaml` に以下を置けます。`deploy/local/config.env` に `PUBLIC_ORIGIN`（作成画面の HTTPS オリジン）と次の表の S3 の 3 項目を設定してください。認証情報はこのファイルに含めません。

~~~yaml
apiVersion: kustomize.config.k8s.io/v1beta1
kind: Kustomization
resources:
  - ../generator
configMapGenerator:
  - name: overlaysync-config
    behavior: merge
    envs:
      - config.env
~~~

| 設定 | 指定方法・既定値 |
|---|---|
| `S3_NORMAL_ENDPOINT` | 必須。API から接続する S3 互換ストレージの URL |
| `S3_NORMAL_BUCKET` | 必須。専用バケットの名前 |
| `S3_NORMAL_PUBLIC_BASE_URL` | 必須。視聴者がアクセスする URL（例：`https://media.example.org/movies`） |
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
