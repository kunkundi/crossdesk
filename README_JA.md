<div align="center">
  <img src="docs/images/crossdesk-banner.svg" width="420" alt="左にアイコン、右に 2 色のワードマークを配した CrossDesk のロゴ" />
  <p>コンピューター、ブラウザ、モバイルデバイス、ターミナルから使える軽量なクロスプラットフォームのリモートデスクトップです。DeskHub で複数のデスクトップをまとめて表示・操作できます。</p>
  <p><a href="https://www.crossdesk.cn/">Web サイト</a> · <a href="https://github.com/kunkundi/crossdesk/releases">ダウンロード</a> · <a href="#quick-start">クイックスタート</a> · <a href="#build">ビルドガイド</a> · <a href="https://web.crossdesk.cn/">Web クライアントを開く</a> · <a href="README.md">English</a> · <a href="README_ZH.md">中文</a> · <a href="README_RU.md">Русский</a></p>
</div>

<div align="center">

[![Platforms](https://img.shields.io/badge/platform-Windows%20%7C%20macOS%20%7C%20Linux%20%7C%20iOS%20%7C%20Android%20%7C%20HarmonyOS-blue?style=flat)](#download)

[![Clients](https://img.shields.io/badge/client-Desktop%20%7C%20Mobile%20%7C%20Web%20%7C%20CLI-2ea44f?style=flat)](#download)

[![Release](https://img.shields.io/github/v/release/kunkundi/crossdesk?style=flat)](https://github.com/kunkundi/crossdesk/releases)
[![npm](https://img.shields.io/npm/v/%40chunkdash%2Fcrossdesk-cli?style=flat)](https://www.npmjs.com/package/@chunkdash/crossdesk-cli)
[![Build](https://img.shields.io/github/actions/workflow/status/kunkundi/crossdesk/build.yml?style=flat&label=build)](https://github.com/kunkundi/crossdesk/actions/workflows/build.yml)
[![License: GPL v3](https://img.shields.io/badge/license-GPL--3.0-blue?style=flat)](LICENSE)
[![Stars](https://img.shields.io/github/stars/kunkundi/crossdesk?style=flat&label=stars)](https://github.com/kunkundi/crossdesk/stargazers)

</div>

<p align="center">
  <a href="https://trendshift.io/repositories/17514?utm_source=repository-badge&amp;utm_medium=badge&amp;utm_campaign=badge-repository-17514" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/repositories/17514" alt="kunkundi%2Fcrossdesk | Trendshift" width="250" height="55"/></a>
</p>

<p align="center">
  <a href="https://trendshift.io/repositories/17514?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-17514" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/17514/daily?language=C%2B%2B" alt="kunkundi%2Fcrossdesk | Trendshift" width="250" height="55"/></a>
  <a href="https://trendshift.io/repositories/17514?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-17514" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/17514/weekly?language=C%2B%2B" alt="kunkundi%2Fcrossdesk | Trendshift" width="250" height="55"/></a>
  <a href="https://trendshift.io/repositories/17514?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-17514" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/17514/monthly?language=C%2B%2B" alt="kunkundi%2Fcrossdesk | Trendshift" width="250" height="55"/></a>
</p>

## スペシャルスポンサー

<table border="1">
<tbody>
  <tr>
    <td align="center" valign="middle" width="160">
      <a href="https://crossdesk.hualong-ai.com/">
        <img src="apps/desktop/src/gui/ui/icons/sponsors/hualongai.png" width="128" height="128" alt="HuaLongAI 华龙算力" />
      </a>
    </td>
    <td valign="middle">
      <p><strong><a href="https://crossdesk.hualong-ai.com/">HuaLongAI 华龙算力</a></strong></p>
      <p>Codex、インジェクションなしの Kiro、Claude モデル向けの、安定した効率的な API リレーです。HuaLongAI はモデルを 100% 公式プロバイダーから直接調達しており、代替品は一切使用していません。高可用性を備え、平均 SLA は 99.2% 以上と公表されています。トークン単位の課金により、請求を 1 件ずつ確認できます。法人契約と請求書の発行にも対応しています。</p>
    </td>
  </tr>
</tbody>
<tbody>
  <tr>
    <td align="center" valign="middle" width="160">
      <a href="https://zhenapi.ai/p/crossdesk">
        <img src="apps/desktop/src/gui/ui/icons/sponsors/zhenapi.png" width="128" height="128" alt="ZhenAPI.AI 真API" />
      </a>
    </td>
    <td valign="middle">
      <p><strong><a href="https://zhenapi.ai/p/crossdesk">ZhenAPI.AI 真API</a></strong></p>
      <p>透明性と信頼性を兼ね備えたエンタープライズ向けLLM API中継プラットフォーム。Claude、Codex、GPT、Gemini、DeepSeekなどの全モデルに対応しています。100%公式フルスペック直結・劣化なし。透明な従量課金で残高は無期限、新規登録で無料クレジットを進呈し、法人契約および請求書発行にも対応しています。</p>
    </td>
  </tr>
</tbody>
</table>

## 概要

CrossDesk は、デスクトップ、ブラウザ、モバイル、ターミナルのクライアントからコンピューターに接続でき、デスクトップウォールで複数のデバイスをまとめて表示・操作できます。[MiniRTC](https://github.com/kunkundi/minirtc) をベースに構築されており、セルフホスティングに対応しています。

[機能](#features) · [ダウンロードと対応プラットフォーム](#download) · [ビルドガイド](#build) · [クイックスタート](#quick-start) · [ターミナル CLI](#cli) · [Agent / MCP](#mcp) · [Agent スキル](#agent-skills) · [IP 直接接続](#lan-direct) · [信頼済みデバイス](#trusted-devices) · [プレビュー](#preview) · [ユーザーガイド](docs/USER_GUIDE_EN.md) · [セルフホスティング](#self-hosting) · [ドキュメントとフィードバック](#development) · [スポンサー](#sponsor)

<a id="features"></a>

## 機能

- **クロスプラットフォームのアクセス:** コンピューター、ブラウザ、またはネイティブの iOS / Android クライアントから、Windows、macOS、Linux のデスクトップを操作できます。HarmonyOS の PC 版とモバイル版のクライアントは開発中です。
- **LAN での IP 直接接続**では、デスクトップ、Android、iOS、HarmonyOS から、ホストの IP アドレスまたはホスト名、ポート、パスワードで接続できます。認証はホスト側で行います。
- **ターミナルからの操作:** デバイス ID でリモートデスクトップを表示・操作できます。ANSI / Kitty / Sixel のレンダリング、ズームとパン、持続するローカルコマンドモード、Pi 拡張に対応し、デスクトップ GUI とは独立してビルドできます。
- **DeskHub:** 複数デバイスのライブプレビュー、グループ、拡大しての操作、グループ入力、ファイルの一括配布ができます。
- **映像と音声:** デスクトップ版は両端末が対応していれば H.265 を優先し、それ以外は H.264 を使用します。設定で H.264 または AV1 も選べます。対応する GPU があれば、Windows と CUDA を有効にした Linux x86-64 で AV1 のハードウェアエンコードとデコードが可能です。対応する Mac でも AV1 をハードウェアデコードできます。HEVC のハードウェアデコードに対応したモバイル端末では H.265 を受信できます。ブラウザーはホストが選んだ H.265 または AV1 に対応していればその形式を使い、それ以外は H.264 を使用します。セッション中はリモート音声、画質、解像度を調整でき、対応ホストでは最大 144 FPS を選択できます。
- **日常的な操作:** モニターの切り替え、キーボードとマウスの入力、ショートカット、テキストのクリップボードに対応しています。2 ペインのファイルブラウザでは、ディレクトリの移動、ファイルとフォルダーの双方向転送、ドラッグ＆ドロップ、転送の管理ができます。
- **Agent / MCP:** ローカルの MCP サービスを通じて Agent を承認し、リモートコンピューターを観察・操作させることができます。ライブでの監視、手動での引き継ぎ、複数のセッション、クリップボード、ファイルツールに対応しています。ローカルのプラットフォームに合ったパッケージをインストールしてください。
- **信頼済みデバイス:** パスワード認証に加えて、ペアリング用の公開鍵を登録したデバイスだけにデスクトップへのアクセスを許可できます。ペアリング情報をコピー＆ペーストして、接続前にデバイスを承認します。
- **デプロイ:** P2P 直接接続、TURN リレー、SRTP によるメディア暗号化、セルフホスティング、Windows のサインイン前のアクセス、Linux のヘッドレス運用に対応しています。

<a id="download"></a>

## ダウンロードと対応プラットフォーム

[Web サイト](https://www.crossdesk.cn/) または [GitHub Releases](https://github.com/kunkundi/crossdesk/releases) から、お使いの OS と CPU アーキテクチャに合ったパッケージを入手するか、[Web クライアント](https://web.crossdesk.cn/) を直接開いてください。

| プラットフォーム | 対応状況とインストール |
| --- | --- |
| Windows | **操作側 + ホスト**。Windows 10 以降。x64 と x86 はいずれもインストーラーとポータブル版に対応。[ビルド手順](docs/BUILD_EN.md#windows) |
| macOS | **操作側 + ホスト**。macOS 14.0 以降。Intel / Apple Silicon 向けの x64 / arm64 `.pkg` |
| Linux | **操作側 + ホスト**。Ubuntu 20.04 以降、glibc 2.31 がベースライン。amd64 / arm64 `.deb` |
| iOS / iPadOS | **操作側のみ**。[App Store](https://apps.apple.com/app/id6828859211) からインストールします。OS の要件はストアのページで確認してください。現在のソースは iOS 16.0 以降を対象としており、ローカルでビルドして署名することもできます |
| Android | **操作側のみ**。Android 8.0 以降、arm64。署名済みの APK をインストールするか、ソースからビルドします |
| HarmonyOS PC（開発中） | **操作側 + ホスト**。API 26、arm64。CI の未署名 HAP または DevEco でのローカルビルドを利用できます。実機での検証は進行中です |
| HarmonyOS のスマートフォン / タブレット（開発中） | **操作側のみ**。API 20 以降、arm64。CI の未署名 HAP または DevEco でのローカルビルドを利用できます。実機での検証は進行中です |
| Web | **操作側のみ**。WebRTC に対応したブラウザ。操作側のデバイスにクライアントをインストールする必要はありません |
| ターミナル CLI（開発中） | **操作側のみ**。配布対象: macOS / Linux（x64、arm64）と Windows（x64）。[npm からインストール](#cli-npm) するか、ソースからビルドします。システム要件と互換性は [CLI ガイド](apps/cli/README.md)（中国語）を参照してください |
| MCP（開発中） | **操作側のみ**。Codex または DSH でリモートコンピューターを操作・監視します。DSH ではプラグインパッケージが 1 つ必要で、Codex ではさらに Node.js 22 以降が必要です。[インストールと使い方](apps/mcp/README.md)（中国語）を参照してください |

この README は現在の開発ブランチの機能を説明しています。配布パッケージに含まれる機能は、そのバージョンのリリースノートで確認してください。

- **Linux:** 既存のデスクトップで使う場合は `crossdesk-linux-…deb`、別の Xfce デスクトップが必要なサーバーでは `crossdesk-virtual-desktop-xfce-…deb` を使用します。どちらか一方を選んでください。[インストールの詳細](docs/USER_GUIDE_EN.md#installation) と [ヘッドレス運用](docs/HEADLESS_EN.md) を参照してください。
- **macOS:** 初回起動時に求められたら、画面収録とアクセシビリティの権限を付与してください。これらはデスクトップのキャプチャとリモートからのキーボード/マウス入力に必要です。[権限](docs/USER_GUIDE_EN.md#installation) を参照してください。
- **iOS:** [App Store](https://apps.apple.com/app/id6828859211) からインストールします。署名されていない GitHub の成果物は引き続き署名が必要です。[iOS ビルドガイド](apps/ios/README.md) を参照してください。
- **HarmonyOS** の CI では PC 用とモバイル用の未署名 HAP を個別に生成します。対象端末用に署名してからインストールしてください。[HarmonyOS のビルドと署名（中国語）](apps/harmony/README.md#github-actions-构建)

<a id="build"></a>

## ビルドガイド

デスクトップクライアントは Xmake を使用します。Git、Xmake 3.1.1 以降、お使いのプラットフォーム用のツールチェーンと依存関係をインストールしてから、ソースとサブモジュールをクローンします。

```bash
git clone --recurse-submodules https://github.com/kunkundi/crossdesk.git
cd crossdesk
```

- **デスクトップ:** [Windows](docs/BUILD_EN.md#windows)、[macOS](docs/BUILD_EN.md#macos)、[Linux](docs/BUILD_EN.md#linux) の手順に従って、設定、ビルド、実行を行います。パッケージング、署名、CI の設定については [完全なビルドガイド](docs/BUILD_EN.md) を参照してください。
- **モバイルと HarmonyOS:** [iOS / iPadOS](apps/ios/README.md)、[Android](apps/android/README.md)、[HarmonyOS のスマートフォン / タブレット](apps/harmony/README.md)、[HarmonyOS PC](apps/harmony/desktop-port/README.md)（中国語）。
- **ターミナルと連携:** [CLI のビルドと使い方](apps/cli/README.md) と [MCP のビルドと連携](apps/mcp/DEVELOPMENT.md)（中国語）。

<a id="quick-start"></a>

## クイックスタート

### デバイス ID で接続する

1. **ホストを準備します。** 操作したいコンピューターに CrossDesk をインストールして起動し、ID モードを選択して、サーバーに接続済みの状態になるまで待ちます。その後、**ローカルデスクトップ** で ID とパスワードを確認します。
2. **接続します。** 別のコンピューターでホストの 9 桁の ID を入力し、**接続** をクリックします。ネイティブのモバイルクライアントや [Web クライアント](https://web.crossdesk.cn/) からも接続できます。
3. **パスワードを入力します。** ホストのパスワードを入力します。固定パスワードの場合は **パスワードを記憶する** を選ぶと、次回は **最近の接続** から再接続できます。

別のデスクトップから一時的に接続するには、ホスト側で **固定パスワード → 一時パスワード** を開き、有効期間と接続回数を指定してパスワードを生成します。**招待をコピー** で共有し、相手には通常のパスワード欄に入力してもらいます。期限切れや取り消しの後も、接続済みのセッションは継続します。ID モードでの招待には対応するシグナリングサーバーが必要です。

セルフホスティングの場合は、両端を同じサービスに接続し、クライアントをアップグレードする前にサーバーを更新してください。接続手順は [ユーザーガイド](docs/USER_GUIDE_EN.md#quick-start) を、接続、映像、入力の問題については [FAQ](docs/FAQ.md#english) を参照してください。

**プロキシが必要なネットワークでは**、デスクトップの **設定 → 一般 → ネットワーク** でシステムのプロキシを選ぶか、HTTP または SOCKS5 プロキシを指定します。スマートフォンやタブレットでは **設定 → サーバー → ネットワークプロキシ** に認証不要のプロキシを入力し、**リモートセッションにもプロキシを使う** を有効にします。プロキシからシグナリングサービスと TURN リレーの両方に接続できる必要があります。[プロキシの設定と接続確認](docs/USER_GUIDE_EN.md#settings)

<a id="lan-direct"></a>

### LAN で直接接続する

1. **ホストのアドレスを確認します。** 既定の **ID と IP 直接接続** では、メインウィンドウ左上で **IPモード** を選ぶとアドレスとポートが表示されます。現在 **ID 接続のみ** の場合は、**設定 → 一般 → ネットワーク** で **ID と IP 直接接続** を選んで保存します。LAN 内だけで使う場合は **IP 直接接続のみ** を選んで保存できます。進行中の ID セッションは切断され、ID シグナリングが停止します。
2. **操作側でアドレスを入力します。** デスクトップでは IP 直接接続の画面を、スマートフォンやタブレットではホーム画面の **デバイス ID、IP またはホスト名** を使います。ホストのアドレスを入力し、**接続** を選びます。IPv4、IPv6、ホスト名が使用できます。たとえば `192.168.1.20:52888`、`[2001:db8::20]:52888`、`home.example.net` と入力します。ポートを省略した場合は `52888` です。
3. **直接接続用のパスワードを入力します。** ホストの IP 直接接続画面に表示される 6 文字の固定パスワードを、大文字と小文字を区別して入力します。**パスワードを記憶する** を選ぶと再接続に使えます。デスクトップ版では、ホストが IP モードで生成した一時パスワードも使えます。

LAN または VPN 上で両端末間の TCP と UDP の通信を許可してください。既定では、ホストはすべてのローカルインターフェイスで共通のポートを使用します。**ID 接続のみ** を選んで保存すると、IP セッションを切断し、待ち受けを停止します。[アドレス、ポート、ファイアウォールの設定](docs/USER_GUIDE_EN.md#lan-direct)

<a id="trusted-devices"></a>

### 信頼済みデバイスのみを許可する（任意）

デスクトップの信頼済みデバイスの制限は **デフォルトでオフ** で、ID 接続と IP 直接接続の両方に適用されます。有効にすると、操作側は既存のパスワード確認に通ったうえで、ホストが認識しているペアリング用の秘密鍵を持っていることを証明する必要があります。ID とパスワードを知っているだけでは、この制限を満たせません。

1. **操作側でペアリング情報をコピーします。** **設定 → 一般 → プライバシー → 信頼済みデバイスを管理** を開きます。**このデバイスのペアリング情報** の下にある **ペアリング情報をコピー** をクリックします。
2. **ホストに操作側を追加します。** 同じ管理ダイアログを開き、**信頼するデバイスを追加** に情報を貼り付けて **追加** をクリックします。情報はすぐに保存され、再確認や事前のリモート接続は必要ありません。
3. **ホストで制限を有効にします。** 設定に戻り、**信頼済みデバイスのみ許可** を選択して保存します。いつもどおり ID または IP で接続し、パスワードを確認します。

ペアリング情報には公開鍵、デバイス名、ID だけが含まれ、秘密鍵やパスワードは含まれません。信頼できる経路でやり取りしてください。デバイスを追加した後は、**フィンガープリントを表示** を使って操作側と照合します。ローカルのデバイスを追加することもでき、同じ公開鍵が 2 回追加されることはありません。信頼は一方向です。お互いに操作し合うには、両方のコンピューターで相手のデバイスを追加してください。

デバイスの追加や削除はすぐに反映されます。制限が有効な場合、**信頼を解除** するとそのデバイスのセッションが切断され、一覧が空の場合はすべての操作側が拒否されます。このダイアログでは、ID の確認を完了した接続中の操作側を追加することもできます。

**互換性:** ペアリングに対応した最新のデスクトップ版、iOS 版、Android 版、または HarmonyOS のモバイル版クライアントを使用してください。スマートフォンやタブレットでは、**設定 → このデバイスのペアリング情報** でペアリング情報をコピーし、ホストのコンピューターに追加します。古いクライアント、現在のターミナル CLI および MCP は、この制限が有効なホストに接続できません。

再インストール、アプリケーションデータの消去、別のコンピューターへの移行を行う前に、[ID のバックアップと移行](docs/CONNECTIONS.md#backup)（中国語）を参照してください。紐付けられたデスクトップの ID は、ID とパスワードだけでは復元できません。デバイス ID が変わっても、同じペアリング鍵を使い続ける限り、既存のペアリングは有効です。ペアリング鍵が変わった場合は、再度ペアリングしてください。

<a id="preview"></a>

## プレビュー

### デスクトップクライアント

キーボードやマウスの入力を送らずに画面を見るには、接続前に **閲覧のみ** をオンにします。発信履歴の未接続デバイスでは三角ボタンで閲覧、右矢印で操作を開始できます。接続後はツールバーの目の付いたモニターアイコンで切り替えます。

<p align="center">
  <img src="docs/images/desktop-main-en.png" width="800" alt="ID 接続画面の閲覧専用スイッチと、履歴カードに並ぶ閲覧・操作ボタン" />
</p>

### IP モード

ローカル IP と待ち受けポートを選び、右側に相手のアドレスを入力します。IP モードには専用の履歴があります。発信履歴のカードの **…** からグループを編集し、一覧の上のメニューで絞り込めます。

<p align="center">
  <img src="docs/images/desktop-lan-en.png" width="800" alt="IP 直接接続のローカルアドレス、接続先の入力欄、履歴のグループフィルター" />
</p>

<a id="deskhub"></a>

### DeskHub

**追加 → デバイスIDによる追加** または **追加 → IP で追加** からデバイスを登録します。LAN 内のホストには、そのアドレスと IP 直接接続用のパスワードを入力します。デバイスをグループごとに表示し、プレビューをクリックすると拡大して操作できます。接続、ミュート、ファイル送信は一括でも行えます。**設定 → DeskHub → 総帯域幅** で、対応端末間で共有する映像の帯域幅を指定できます。拡大表示中の画面にはサムネイルより多くの帯域が割り当てられます。

<p align="center">
  <img src="docs/images/desktop-deskhub-en.png" width="960" alt="6 台のリモートデスクトップと管理用ツールバーが表示された DeskHub" />
</p>

グループ操作では、接続中のすべてのデバイスに入力が送られます。DeskHub を閉じると、すべてのリモート接続が切断されます。正確な適用範囲と操作方法については [DeskHub ユーザーガイド](docs/USER_GUIDE_EN.md#deskhub) を参照してください。

<a id="2-ペインのファイル転送"></a>

### ファイルとフォルダーの転送

セッションのツールバーにあるフォルダーボタンを押すと、ローカルとリモートのディレクトリを並べて表示できます。ペイン間でファイルやフォルダーをドラッグして転送し、タスク一覧で進捗の確認やキャンセルができます。

両方のデスクトップを更新すると、ローカルのファイルマネージャーとリモートセッションのメインウィンドウの間でも双方向にドラッグできます。フォルダーの上にドロップするとその中へ、空白部分にドロップすると開いているディレクトリへコピーします。Windows のエクスプローラー、macOS の Finder、X11 上でアクセシビリティを有効にした GNOME Files の単一タブウィンドウに対応しています。[ファイル転送と権限（英語）](docs/USER_GUIDE_EN.md#browse-directories-and-transfer-files)

<p align="center">
  <img src="docs/images/desktop-files-en.png" width="960" alt="ローカルとリモートのパス、ファイル一覧、送信のコントロール、転送タスクが表示された 2 ペインのファイル転送" />
</p>

<a id="session"></a>
<a id="settings"></a>

## セッションの操作と設定

タイトルバーのタブでリモートモニターを切り替えます。タブを切り離すと、そのモニターを別のウィンドウで全画面表示できます。ウィンドウを閉じるとタブは元に戻ります。ツールバーの **ネットワーク** で双方のプラットフォームと CrossDesk のバージョン、ホストの画面キャプチャ方式を確認できます。プライバシー画面もツールバーで切り替えられます。画面ロックに対応したホストで切断時の自動ロックがオフの場合、最後の操作端末は終了時に **ロックして切断** を選べます。

ホスト上の会議・録音アプリで手元のマイクを使うには、デスクトップのセッションツールバーでマイクボタンを押します。iOS、Android、HarmonyOS のモバイル端末では、フローティングメニューの **マイクを共有** を選びます。共有はセッション開始時にはオフです。1 台のホストに同時にマイクを共有できるのは 1 台の操作端末です。[Windows、macOS、Linux ホストのマイク設定](docs/USER_GUIDE_EN.md#microphone-forwarding)

Windows、macOS、Linux X11 のホストでは、**ビデオ設定 → 解像度** で、再接続せずに現在のリモートディスプレイが対応するモードを選択できます。デスクトップとネイティブのモバイルの操作側は、確定した選択を記憶し、再接続時にまだ対応していればそれを再適用します。最後の操作側が切断すると、ホストはその接続期間で最初に変更する前のディスプレイモードに戻します。Linux では X11 のキャプチャと RandR が必要です。Wayland / XWayland での解像度の変更には、現在対応していません。

<p align="center">
  <img src="docs/images/desktop-stream-video-settings-en.png" width="960" alt="2 つのモニタータブ、セッションツールバー、解像度と最大 144 fps のキャプチャ設定" />
</p>

- [セッションの操作](docs/USER_GUIDE_EN.md#session): ツールバー、テキストのクリップボード、受信したファイル、プライバシー画面。
- [クライアントの設定と更新](docs/USER_GUIDE_EN.md#settings): 一般オプション、DeskHub のビデオ設定、バージョンの確認。
- [DeskHub ガイド](docs/deskhub.md)（中国語）: デバイスの整理、グループ操作、ファイルの配布、帯域使用量の削減。

<a id="cli"></a>

## ターミナルクライアント CLI

`crossdesk-cli` は 9 桁のデバイス ID でホストに接続し、読み取り専用かつミュートのモードで起動します。標準的なターミナルでは ANSI の文字によるレンダリングを使用し、Kitty または Sixel のグラフィックスプロトコルに対応したターミナルではピクセルのグラフィックスを表示できます。CLI は、モニターの選択、画質の設定、詳細のズーム、パン、任意のキーボード/マウス操作に対応しています。デスクトップ GUI とは独立してビルドできます。ホストには引き続き CrossDesk とキャプチャ可能なグラフィカルセッションが必要で、シグナリングサービスは一時的な `cli` ID に対応している必要があります。

### 表示のプレビュー

<table>
  <tr>
    <th width="50%">ANSI の文字によるレンダリング</th>
    <th width="50%">Kitty のピクセルグラフィックス</th>
  </tr>
  <tr>
    <td><img src="docs/images/cli-ansi-overview.png" width="480" alt="上部に読み取り専用モードと接続状態、下部にショートカットが表示された、CrossDesk CLI の ANSI クアドラントによる全体表示" /></td>
    <td><img src="docs/images/cli-kitty-overview.png" width="480" alt="同じリモートデスクトップをステータスバーとショートカットとともにピクセルで描画した、CrossDesk CLI の Kitty プロトコルによる全体表示" /></td>
  </tr>
  <tr>
    <td>標準的なターミナルでは、色付きの文字でデスクトップを表示します。<code>+/-</code> またはホイールで、マウスの位置を中心にズームできます。</td>
    <td>Ghostty など Kitty グラフィックスプロトコルに対応したターミナルでは、ピクセルのグラフィックスでデスクトップを表示します。</td>
  </tr>
</table>

ANSI は文字を、Kitty はピクセルを表示します。見た目はターミナルの対応状況、フォント、ウィンドウのサイズによって異なります。

<a id="cli-npm"></a>

### npm からインストールして接続する

**Node.js 22 以降** と npm をインストールしてから、[@chunkdash/crossdesk-cli](https://www.npmjs.com/package/@chunkdash/crossdesk-cli) を入手します。npm がお使いの OS と CPU アーキテクチャに合ったネイティブの実行ファイルを選択するため、Xmake や C++ のツールチェーンは不要です。

```sh
npm install -g @chunkdash/crossdesk-cli@latest
crossdesk-cli doctor --json
crossdesk-cli 123456789
```

`123456789` をホストの 9 桁のデバイス ID に置き換え、非表示のプロンプトでパスワードを入力します。接続は読み取り専用かつミュートのモードで始まります。`doctor` は接続せずにローカル環境を確認します。更新するには、もう一度 `npm install -g @chunkdash/crossdesk-cli@latest` を実行します。

グローバルにインストールせずに `npx` を使うこともできます。初回の実行時に、対応するプラットフォームのパッケージがダウンロードされます。

```sh
npx @chunkdash/crossdesk-cli@latest doctor --json
npx @chunkdash/crossdesk-cli@latest 123456789
```

メインの `@chunkdash/crossdesk-cli` パッケージは、npm の optional dependencies を有効にしてインストールしてください。`--omit=optional` は付けないでください。プラットフォームのパッケージだけをインストールしても、`crossdesk-cli` コマンドは登録されません。プラットフォームの要件、古いパッケージからの移行、トラブルシューティングについては [npm 配布ガイド](apps/cli/docs/npm-distribution.md)（中国語）を参照してください。

### 日常的な操作

接続は読み取り専用かつミュートの状態で始まります。読み取り専用モードで `c` を押すとキーボードとマウスの入力が有効になり、`+/-` またはホイールでズームし、`f` でデスクトップ全体の表示に戻ります。**ホストを操作中に終了するには、`Ctrl+]` を押してから `q` を押します**。それ以外の通常のキーはリモートコンピューターに送られます。

```sh
# Character graphics in a standard terminal
crossdesk-cli 123456789 --renderer ansi

# Pixel graphics in a terminal supporting the Kitty graphics protocol
crossdesk-cli 123456789 --renderer kitty
```

CLI はデバイス ID で接続します。IP 直接接続、音声の再生、ファイル転送、クリップボードの同期、信頼済みデバイスの制限が有効なホストには、現在対応していません。ホストには CrossDesk と利用可能なデスクトップセッションが必要です。セルフホストのサーバーは CLI での接続に対応している必要があります。

[CLI の完全なガイド](apps/cli/README.md) · [オプション、Pi 拡張、ソースからのビルド](apps/cli/docs/terminal-client.md) · [インストールのトラブルシューティング](apps/cli/docs/npm-distribution.md)（中国語）

<a id="mcp"></a>

## Agent と MCP

[CrossDesk MCP](apps/mcp/README.md) を使うと、Codex または DeepSeek Harness のチャットでリモートのタスクを依頼し、右側でリモート画面を見守ることができます。リモートコンピューターで CrossDesk を起動し、以下のローカルアプリ向けのインストールガイドに従ってから、パネルでデバイスを選んで承認します。

<p align="center">
  <img src="docs/images/mcp-minesweeper.gif" width="784" alt="Codex が CrossDesk MCP でリモートの Mac mini に接続し、ブラウザで中級のマインスイーパーをクリアする様子" />
</p>

| ホスト | インストールと設定 | リモート映像 |
| --- | --- | --- |
| Codex デスクトップ | [Codex のセットアップ](apps/mcp/README.md#install-codex)（中国語）: MCP サーバーを登録します。追加のプラグインは不要です | Agent が右側の内蔵ブラウザを開きます |
| DeepSeek Harness デスクトップ（DSH） | [DSH のセットアップ](apps/mcp/README.md#install-dsh)（中国語）: プラットフォーム用のプラグインパッケージを 1 つインストールします。MCP は自動で登録されます | プラグインが現在のチャットのブラウザサイドバーを自動で開きます |

1. [ローカルコンピューター用のプラットフォームパッケージをダウンロード](apps/mcp/README.md#install-package) し、上の表にあるお使いのアプリ向けのガイドに従います。
2. Agent に CrossDesk を開くよう依頼します。ローカルの監視パネルでデバイスを選んでパスワードを入力し、表示のみまたは操作のアクセスを許可します。パスワードの保存と、今後の自動接続の許可は別々に選択します。
3. Agent はスクリーンショット、キーボードとマウスの操作、構造化されたデスクトップツールを使用します。ライブで見守る、Agent を一時停止する、手動で引き継ぐ、切断する、といったことができます。

このサービスは、最大 8 台のデバイスの同時セッション、複数ディスプレイの観察、リモートのテキストクリップボード、ファイルの参照と転送、音声、システムのロック、ローカルで入力したパスワードによるロック解除に対応しています。ウィンドウとアクセシビリティの操作は、リモートのプラットフォームと権限によって異なり、一部のツールには更新されたホストが必要です。ブラウザ、ターミナル、MCP Apps のパネルは、それぞれホストの要件が異なります。設定と互換性については [MCP ガイド](apps/mcp/README.md)（中国語）を参照してください。

<a id="agent-skills"></a>

## Agent スキルプラグイン

Codex と Claude Code 向けの CrossDesk プラグインには、デスクトップ接続、ターミナル CLI、MCP、ソースからのビルドに対応する 4 つのスキルが含まれます。

```sh
# Codex
codex plugin marketplace add kunkundi/crossdesk
codex plugin add crossdesk@crossdesk

# Claude Code
claude plugin marketplace add kunkundi/crossdesk
claude plugin install crossdesk@crossdesk
```

手動で導入する場合は、[プラグインのスキル](plugins/crossdesk/skills/)にある 4 つのフォルダーを Agent のスキルディレクトリにコピーします。Agent からリモート操作するには、対応する MCP パッケージをインストールし、Node のエントリーポイントを登録します。[MCP の設定手順（英語）](plugins/crossdesk/skills/crossdesk-mcp/SKILL.md#install-packages)

<a id="mobile"></a>

## モバイルと HarmonyOS

iOS、Android、HarmonyOS のスマートフォンやタブレットでは、最近のデバイスのカードから **… → 閲覧のみ** を選べます。マウスモードでは 2 本指のタップで右クリック、2 本指をそろえてスライドするとスクロール、ピンチで手元の表示を拡大・縮小します。仮想マウスで **ポインタを固定** をオンにすると、画面をドラッグして目標をポインタに合わせられます。

対応ホストで **ネイティブタッチ** を有効にすると、リモートアプリにジェスチャーが届き、地図や写真をピンチで拡大できます。**ゲームモード** ではスティックやアクションボタンを設定できます。[モバイルのジェスチャーとホストの要件（英語）](docs/USER_GUIDE_EN.md#mobile-input)

<a id="ios"></a>

### iOS / iPadOS

ネイティブの操作側クライアントを [App Store](https://apps.apple.com/app/id6828859211) からインストールします。タッチと仮想マウス、複数のモニター、リモート音声、ファイル転送、テキストのクリップボードに対応しています。フローティングメニューの **クリップボード** に最大 128 KiB のテキストを入力または貼り付け、**テキストを送信する** をタップします。リモート側の入力欄にフォーカスして **接続先に貼り付け** をタップします。ビデオ設定では、対応しているリモートディスプレイの解像度を変更でき、確定した選択は記憶されます。iPhone と iPad は現在リモートホストとしては動作できません。アプリ内の更新確認は App Store に誘導されます。

[ユーザーガイド](docs/USER_GUIDE_EN.md#ios) · [ビルドと署名](apps/ios/README.md)

<a id="android"></a>

### Android

ネイティブの操作側クライアントは、タッチ、外付けのキーボードとマウス、モニターの切り替え、ファイル転送、テキストのクリップボード、ビデオ設定に対応しています。既定ではアプリの切り替え時に、対応端末でピクチャ・イン・ピクチャが起動します。この動作は設定でオフにできます。小窓を使わない場合は、通知付きのフォアグラウンドサービスで接続の維持を試みます。フローティングメニューから、コンピューターのプライバシー画面を切り替えられます。Android のスマートフォンとタブレットは、現在ホストとしては動作できません。

[ユーザーガイド](docs/USER_GUIDE_EN.md#android) · [ソースからビルド](apps/android/README.md)（中国語）

<a id="harmonyos"></a>

### HarmonyOS（開発中）

PC 版クライアントは操作側とホストの両方として動作し、デスクトップの UI と DeskHub を共有します。スマートフォンとタブレットではネイティブの ArkUI の操作側クライアントを使用し、タッチ、外付けの入力デバイス、モニター、テキストのクリップボード、ファイル転送に対応しています。PC での画面キャプチャと入力の操作には、システムの承認が必要です。実機での検証と長時間セッションの検証は進行中です。

[使い方と制限](docs/USER_GUIDE_EN.md#harmonyos) · [ビルドと署名](apps/harmony/README.md) · [PC ガイド](apps/harmony/desktop-port/README.md) · [モバイルの機能](apps/harmony/MOBILE_PARITY.md)（プラットフォームのガイドは中国語）

<a id="windows-service"></a>

## 無人アクセスとヘッドレスアクセス

- **Windows:** CrossDesk Service は、ロック画面、サインイン、セキュアデスクトップに対応しています。インストール版の Release ビルドで **オートスタート** を有効にすると、ID モードではサインインの前後で同じ ID とパスワードを使えます。**IP 直接接続のみ** の場合は、デバイス ID を取得していないホストにも、LAN アドレス、ポート、直接接続用パスワードでサインイン前から接続できます。サインイン後、クライアントはシステムトレイで起動し、既存のリモート接続は継続されます。ポータブル版と Debug ビルドにはこのスイッチがありません。モニターがない場合、ホストは仮想ディスプレイの準備を試み、以前に記録された解像度を復元します。機能、制限、コマンドについては [Windows 無人アクセスガイド](docs/USER_GUIDE_EN.md#windows-service) を参照してください。
- **macOS** では、ディスプレイを接続していない Mac にログインしていれば、CrossDesk が仮想ディスプレイを自動で作成できます。Snug を別途インストールする必要はありません。この機能は [Snug 2.8.0](https://github.com/zephyr4123/snug/tree/v2.8.0) の仮想ディスプレイ実装を基にしています。
- **Linux** のヘッドレスコンソールはデバイス ID で接続を受け付けます。既存のデスクトップを共有するか、独立した Xvfb / Xfce セッションを起動できます。IP 直接接続のみの設定で起動すると、コンソールは終了します。[Linux のヘッドレス運用](docs/HEADLESS_EN.md)

<a id="self-hosting"></a>

## セルフホスティング

独自のシグナリングサービスと TURN サービスをホストし、**設定 → 一般 → シグナリングサーバー** でサーバーを追加して選択します。操作側とホストの両方が同じサービスを使用する必要があります。

[デプロイガイド](docs/SELF_HOSTING_EN.md) · [クライアントの設定](docs/USER_GUIDE_EN.md#self-hosting) · [サーバーのソース](https://github.com/kunkundi/crossdesk-server) · [Web クライアントのデプロイ](https://github.com/kunkundi/crossdesk-web-client)

<a id="development"></a>

## ドキュメントとフィードバック

- [ドキュメントの索引](docs/README.md)（中国語）: タスク別にヘルプを探せます。
- [ユーザーガイド](docs/USER_GUIDE_EN.md): インストール、接続、セッションの操作、設定、無人アクセス。
- [FAQ](docs/FAQ.md#english): 接続の失敗、映像が表示されない問題、権限、受信したファイル。
- [接続と信頼済みデバイス](docs/CONNECTIONS.md)（中国語）: 接続モード、ペアリング、ID の移行。
- [クライアントの更新](docs/UPDATER.md)（中国語）: 更新の確認、インストール、更新の失敗からの復旧。
- [ソースからビルド](docs/BUILD_EN.md): 依存関係、コンパイル、パッケージング、署名。
- [アーキテクチャと連携](docs/README.md#构建与集成)（中国語）: GUI と接続のアーキテクチャ、CLI / MCP のインターフェイス、対応プラットフォーム。
- [バージョンとリリース](docs/VERSIONING.md)（中国語）: コンポーネントのバージョン同期、リリース番号、更新マニフェスト。

デスクトップでは **メインメニュー → フィードバック・ご提案 → 診断ログをエクスポート** を開きます。iOS、Android、HarmonyOS のモバイル端末で ID 接続に問題がある場合は、**設定 → 概要** で診断 ID や直近のエラー情報をコピーできます。報告には発生時刻、両端の OS とクライアントのバージョン、接続モード、再現手順を添えてください。共有前にログとスクリーンショットに個人情報が含まれていないか確認してください。[問題を報告](https://github.com/kunkundi/crossdesk/issues) · [デスクトップの診断ログ](docs/USER_GUIDE_EN.md#feedback)

<a id="sponsor"></a>

## スポンサーとサポート

### 支援者

<p>
  <a href="https://afdian.com/u/41c14324f4b511ee8d785254001e7c00"><img src="docs/images/backers/tantiancheng.png" width="48" height="48" alt="TanTianCheng" /></a>
  <a href="https://afdian.com/u/0229e818d9a711f1b32852540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_KwnM" /></a>
  <a href="https://afdian.com/u/1dfe098add7011f180f252540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_k7rE" /></a>
  <a href="https://afdian.com/u/52890a84df4011f1be6a525400c8052f"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_52890" /></a>
  <a href="https://afdian.com/u/49d40918e87311efb07a5254001e7c00"><img src="docs/images/backers/xs-guend.png" width="48" height="48" alt="XS.GUEND" /></a>
  <a href="https://afdian.com/u/e9addbece5b211f1970052540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_e9add" /></a>
  <a href="https://afdian.com/u/ec7329c4bc1511eda50252540025c377"><img src="docs/images/backers/afdian-avatar-yellow.png" width="48" height="48" alt="爱发电用户_ucXS" /></a>
  <a href="https://afdian.com/u/16035876e7dd11f19a125254001e7c00"><img src="docs/images/backers/afdian-avatar-blue.png" width="48" height="48" alt="爱发电用户_Bvxr" /></a>
  <a href="https://afdian.com/u/16e41a40e81011f1916a52540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_YBPw" /></a>
  <a href="https://afdian.com/u/71c92d5ea13f11ed9aa55254001e7c00"><img src="docs/images/backers/wang-songya.png" width="48" height="48" alt="汪凇涯" /></a>
  <a href="https://afdian.com/u/6015f4c0e88011f184be525400c8052f"><img src="docs/images/backers/afdian-avatar-blue.png" width="48" height="48" alt="Google" /></a>
  <a href="https://afdian.com/u/6d43b79ce9b411f198c952540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_6d43b" /></a>
  <a href="https://afdian.com/u/415f656eea1711f187dd52540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_3kYf" /></a>
  <a href="https://afdian.com/u/24dcb50cebc211f1a8a852540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_24dcb" /></a>
  <a href="https://afdian.com/u/7ce8a018ebcb11f1ad9352540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_7ce8a" /></a>
  <a href="https://afdian.com/u/c01fb29cc9c011efa6c052540025c377"><img src="docs/images/backers/trixie.png" width="48" height="48" alt="Trixie" /></a>
  <a href="https://afdian.com/u/42db1258ebed11f18cfa5254001e7c00"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_42db1" /></a>
  <a href="https://afdian.com/u/6120c182ed4011f1ae825254001e7c00"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_6120c" /></a>
  <a href="https://afdian.com/u/e5a5e57aedf611f1b87652540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_e5a5e" /></a>
  <a href="https://afdian.com/u/844f0920ee2111f19d6352540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_844f0" /></a>
  <a href="https://afdian.com/u/f35b8612ee2711f1ba1b52540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_dSmB" /></a>
  <a href="https://afdian.com/u/861c9382997911f1912252540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="SuMoSanks" /></a>
  <a href="https://afdian.com/u/dcfb2540eec111f18d5252540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_dcfb2" /></a>
  <a href="https://afdian.com/u/ddc95510eed411f19c055254001e7c00"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_ddc95" /></a>
  <a href="https://afdian.com/u/2be8617aeef111f1a43452540083324c"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_2be86" /></a>
  <a href="https://afdian.com/u/3a824faeff2811ee887a52540025c377"><img src="docs/images/backers/afdian-avatar-blue.png" width="48" height="48" alt="爱发电用户_hwHR" /></a>
  <a href="https://afdian.com/u/16a108aa270b11eea9bf5254001e7c00"><img src="docs/images/backers/nanluozijiang.png" width="48" height="48" alt="南锣子酱" /></a>
  <a href="https://afdian.com/u/4bfbec86f04811f1a858525400c8052f"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_4bfbe" /></a>
  <a href="https://afdian.com/u/0e229e00f21411f1bc7e525400c8052f"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_0e229" /></a>
  <a href="https://afdian.com/u/916da47893b711f1b3795254001e7c00"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_Wmfc" /></a>
  <a href="https://afdian.com/u/b59cc536f32011f1bf00525400c8052f"><img src="docs/images/backers/afdian-avatar-blue.png" width="48" height="48" alt="爱发电用户_pwUN" /></a>
</p>

### スポンサーになる

CrossDesk が役に立ったら、以下のいずれかのプラットフォームを通じて、継続的な開発、クロスプラットフォームのテスト、メンテナンスへのスポンサーをご検討ください。ご支援ありがとうございます！

[![Ko-fi](https://img.shields.io/badge/Ko--fi-FF6433?logo=kofi&logoColor=white)](https://ko-fi.com/kunkundi)
[![GitHub Sponsors](https://img.shields.io/badge/GitHub_Sponsors-C93C45?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/kunkundi)
[![AFDIAN](https://img.shields.io/badge/AFDIAN-946CE6?logo=afdian&logoColor=white)](https://afdian.com/a/kunkundi)

## 謝辞とライセンス

CrossDesk を紹介し、フィードバックを寄せてくださった [HelloGitHub](https://hellogithub.com/)、[Ruanyf Weekly](https://github.com/ruanyf/weekly)、[LinuxDo](https://linux.do) コミュニティに感謝します。

Copyright (c) 2026 JUNKUN DI.

CrossDesk は [GPL-3.0-only](LICENSE) のもとでライセンスされています。[プライバシーポリシー](PRIVACY.md#english) を参照してください。

### コード署名ポリシー

CrossDesk は、このリポジトリからビルドされた公式の Windows リリースの署名に SignPath.io を使用しています。

**無料のコード署名は [SignPath.io](https://signpath.io/) により提供され、証明書は [SignPath Foundation](https://signpath.org/) が発行しています。**

- **コミッターとレビュアー:** [kunkundi](https://github.com/kunkundi)
- **承認者:** [kunkundi](https://github.com/kunkundi)
