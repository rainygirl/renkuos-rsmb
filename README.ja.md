# R SMB

[English](README.md) · [한국어](README.ko.md) · **日本語** · [Italiano](README.it.md) · [Français](README.fr.md)

R SMB を入れると、RenkuOS/HaikuOS から同じネットワークにある
Windows PC、Mac、NAS の共有フォルダーを開けるようになります。

![Tracker で見たネットワーク上のコンピューター](docs/images/tracker.png)

![ネットワーク設定と R SMB の設定ウィンドウ](docs/images/settings.png)

## FuseSMB との比較

FuseSMB (`fusesmb_haiku`) は、RenkuOS/HaikuOS で共有フォルダーを開くための
以前からある方法です。

| | R SMB | FuseSMB |
| --- | --- | --- |
| 追加で入れるもの | なし | Samba パッケージが必要 |
| コンピューターの検索 | ネットワークを直接探し、名前で表示 | Windows のワークグループ (NetBIOS) で探し、ワークグループごとに表示 |
| Mac | いつもの Mac のユーザー名とパスワードでログイン | Samba のログイン方式に従う |
| 遅いコンピューターがあるとき | ほかのコンピューターはそのまま動く | すべてのコンピューターが 1 つのロックを共有するため、一緒に待つ |
| 保存 | ファイルがサーバーに届いたことを確認できる (fsync) | fsync なし |
| 最終更新 | 2026 年 | 2022 年 |

## インストール

1. **ターミナル** を開きます。画面右上の羽根のメニューを押し、
   **アプリケーション > ターミナル** を押します。
2. コンピューターの種類を確かめます。ターミナルに `uname -m` と入力して
   **Enter** を押してください。`x86_64` は 64 ビット、`BePC` は 32 ビット、
   `arm64` は arm64 です。
3. お使いのコンピューターに合う 3 行をコピーしてターミナルに貼り付け、
   **Enter** を押します。

   **64 ビット版 RenkuOS/HaikuOS:**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/x86_64
   pkgman refresh
   pkgman install rsmb
   ```

   **32 ビット版 RenkuOS/HaikuOS:**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2
   pkgman refresh
   pkgman install rsmb_x86
   ```

   **arm64 (RENKU):**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/arm64
   pkgman refresh
   pkgman install rsmb
   ```

4. ターミナルに何か聞かれたら **y** を入力して **Enter** を押します。
5. 終わるとデスクトップに **R SMB** のアイコンが現れます。ダブルクリックすると
   ネットワーク上のコンピューターが表示されます。

または 1 行のコマンドでも入れられます。アーキテクチャに合うリポジトリを自動で選びます ([説明](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.ja.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rsmb
```

## 接続を保つ

ログインすると R SMB ボリュームがマウントされます。その後 R SMB はネットワークを
見守り、Wi-Fi やケーブルがつながり直したとき、アドレスが変わったとき、スリープから
復帰したときに、保存したサーバーへ自動で接続し直します。その間 Tracker を待たせる
ことはありません。接続中の共有は数分ごとに確認するので、サーバーが切ったセッションは
フォルダーを開く前に張り直されます。接続できないサーバーは何度か試したあと、10 分
ごとに試します。通知が出るのは、接続していたサーバーに再接続できなかったときと、
サーバーが保存したログイン情報を拒否したときだけです。

サーバーがいなくなったときに開いていたファイルで、アプリが固まることはありません。
読んでいたファイルはサーバーが戻ると続きを読み、書いていたファイルはすぐにエラーを
返すので、もう一度保存できます。

サーバーを対象から外すには、「ネットワーク」設定の R SMB で **設定…** を開き、
サーバーを選んで **ログイン時とネットワークの変更後に自動で接続** をオフにし、
**ログイン情報を保存** を押します。そこで R SMB を無効にすると、これもすべて
止まります。動作の記録は `~/config/settings/RSMB-watch.log` にあります。

## サーバーの検索

R SMB は以前に見つけたサーバーを覚えておき(`~/config/settings/RSMB_servers`)、
次のログイン時に直接問い合わせます。続いて、自分から知らせているサーバーを
探します。Mac、Linux、NAS は Bonjour(mDNS)で、Windows PC と Samba は NetBIOS と
WS-Discovery で見つけます。それでもサーバーが 1 台も見つからないときだけ、
ネットワークのすべてのアドレスに問い合わせます。これは 1 日に 1 回まで、
数台ずつゆっくり行います。今すぐすべてのアドレスに問い合わせるには、
**設定…** で **ネットワーク全体を検索** を押してください。

## お気に入り

よく使う共有をダブルクリックで開けるようにするには、「ネットワーク」設定の R SMB で
**設定…** を開き、`smb://サーバー/共有` とユーザー名、パスワードを入力して **名前**
を付け、**お気に入りに追加** を押します。**お気に入り** でダブルクリックする (または
選んで **接続** を押す) と Tracker で開きます。パスワードは Haiku KeyStore に保存
されます。ターミナルからは `RSMB --open <名前>` で開けます。

## コマンドライン

ターミナルでは `/boot/system/apps/RSMB/RSMB` にいくつかのオプションを渡せます。

```
RSMB --open <名前>     お気に入りを Tracker で開く
RSMB --mount           R SMB ボリュームをマウント (--unmount で解除)
RSMB --enable          R SMB をオンにする (--disable でオフ)
RSMB --help            すべてのオプション
RSMB --version         インストールされているバージョン
RSMB --find-servers    このネットワークのサーバーと、それぞれの見つけ方を表示
RSMB --scan-network    同じく、ネットワークのすべてのアドレスに問い合わせる
```

オプションなしで実行すると設定が開きます (開いていれば前面に出ます)。

## ライセンス

MIT。libsmb2 (GNU LGPL 2.1) と Haiku の一部 (MIT) を含みます。

## AI の利用について

R SMB の一部は AI コーディングツール (Anthropic の Claude) の支援を受けて開発しました。
すべてのコードは作者がレビューし、テストしています。
