# Common Source Code Project-Kai

ここは、ぽっぽ／目玉Pさんが作成してくれた「Common Source Code Project」を自分用にカスタマイズする場所です。


## 現在対応したこと
* （全体）
  - ゲーム選択時に、ルートからじゃなくサブディレクトリから選べるようにした
  - 未接続ジョイスティック暴走の防止＆外部パッド対応
  - 全機種のソフトキーボード反応改善（KEY_KEEP_FRAMES = 8）
  - GitHub Actions の全機種並列・64bit特化による爆速ビルド化（時間かかるので😅）
  - フォルダ記憶＆[UP] 時の即座位置復元
  - EMU に各メディア（FD / QD / CMT / CART / HDD / CD / BUBBLE）の挿入中ファイルパス取得関数を追加
  - メディア選択ダイアログ（通常一覧・Recent履歴）で現在マウント中のファイルにドライブ番号ラベル（[FD1] / [QD] / [CMT] / [CART1] 等）を付与し、背景色を薄い緑色で強調表示
  - 現在選択中ドライブに挿入中のファイルがある場合は、ダイアログ表示時にその項目へ自動スクロール
  - 他ドライブ／スロットに同じ単一イメージファイルが挿入済みの状態で別ドライブへ挿入した際、元のドライブ側を自動イジェクトする排他処理を追加
  - 全機種共通 MIDI 音源内蔵（LA音源：Munt MT-32 / GM / GS音源：SoundFont2 統合、`~/Downloads/emulator/MIDI/` 共通配置対応）
  - 全機種共通ディスク自動ライトプロテクト保護＆書き込み許可リスト（`writable_disks.txt`）永続化
  - Mac版（SDL2）上下2分割ステータス表示（上部タイトルバー：メディア・LED・ファイル名／下部ステータスバー：入力モード・CPU・クロック・MIDI・ポーズ）

* (PC-9801 / VX / RA 等)
  - 右クリックメニューから CPU アーキテクチャ（80386 / 80286 / V30）と動作クロックの独立切替・V30モード安定起動に対応
  - RS-232C MIDI および MPU-401（`0xE0D0/0xE0D2`）経由での内蔵共通 MIDI 音源再生・低遅延オーディオミキシングに対応
* (MSX)
  - MSXの16KB ROM（TEXT ポインタ起動）の対応
* (PC-6001 / mkII / mkIISR / 6601 / 6601SR)
  - PC6001VX ベースのコア移植により、全5機種の起動・テープ・カートリッジ・FDD（`.d88` / `.dsk` 自動変換）に対応
  - 初代 PC-6001 のメニューから 16KB / 32KB（16KB RAM Cart）のワンタップ切り替えに対応
* (MZ-1500)
  - EMU::create_blank_quick_disk() を実装し、ブランク .qdf（81,936バイト）の生成に対応
  - MZ-1500 メニューの QD に「Insert Blank Quick Disk」項目（ID_OPEN_BLANK_QD1/2）を追加
  - ブランクディスク作成時に直前に開いていたゲームサブフォルダを保存先として維持
  - 作成完了後にそのまま QD ドライブへ自動挿入し、履歴・設定を即時保存
 
## Screenshots

<table>
  <tr>
    <td width="33%" align="center"><img src="screenshots/x1_rootdir.jpg" alt="RootDir"></td>
    <td width="33%" align="center"><img src="screenshots/x1_subdir.jpg" alt="SubDir"></td>
    <td width="33%" align="center"><img src="screenshots/mz2500_saga.jpg" alt="Saga"></td>
  </tr>
  <tr>
    <td colspan="2" align="center">１クリックでルートとサブディレクトリを切り替えるゲーム選択画面（X1TurboZ）</td>
    <td valign="top" width="33%" align="center">現在マウント中のファイルにドライブ番号ラベルを付与画面(MZ-2500)</td>
  </tr>
</table>

<table>
  <tr>
    <td width="33%" align="center"><img src="screenshots/msx_Iligks_episode_IV.jpg" alt="Iligks"></td>
    <td width="33%" align="center"><img src="screenshots/mz1500_dezeniland.jpg" alt="Dezeni"></td>
    <td width="33%" align="center"><img src="screenshots/x1turbo_mac.png" alt="Mac"></td>
  </tr>
  <tr>
    <td valign="top" width="33%" align="center">イリーガス EpisodeIV(MSX)</td>
    <td valign="top" width="33%" align="center">「Insert Blank Quick Disk」項目追加(MZ-1500)</td>
    <td valign="top" width="33%" align="center">簡易的にインテルMACで表示画面(X1TurboZ)</td>
  </tr>
  <tr>
    <td width="33%" align="center"><img src="screenshots/P60_xevious.jpg" alt="Xevious"></td>
    <td width="33%" align="center"><img src="screenshots/p60_32k.jpg" alt="32k"></td>
    <td width="33%" align="center"><img src="screenshots/p60mk2_mario.jpg" alt="Mario"></td>
  </tr>
  <tr>
    <td valign="top" width="33%" align="center">PC-6001 画面</td>
    <td valign="top" width="33%" align="center">RAM切り替え画面(PC-6001)</td>
    <td valign="top" width="33%" align="center">PC-6001mk2 画面</td>
  </tr>
  <tr>
    <td width="33%" align="center"><img src="screenshots/p60mk2sr_hydlide.jpg" alt="Hydlide"></td>
    <td width="33%" align="center"><img src="screenshots/p66_grobda.jpg" alt="Grobda"></td>
    <td width="33%" align="center"><img src="screenshots/p66sr_disk.jpg" alt="Disk"></td>
  </tr>
  <tr>
    <td valign="top" width="33%" align="center">PC-6001mk2SR 画面</td>
    <td valign="top" width="33%" align="center">PC-6601 画面</td>
    <td valign="top" width="33%" align="center">PC-6601SR 画面</td>
  </tr>
</table>
 <br>




## Credits

* The original Android port was started by [Nochi](https://github.com/shikarunochi)
  (Twitter [@shikarunochi](https://x.com/shikarunochi)).
* medamap, [Common Source Code Project](https://github.com/medamap/CommonSourceCodeProject), for creating the excellent base this fork builds on
* [PC6001VX](https://github.com/eighttails/PC6001VX) (Copyright 1999 Yumitaro / Eighttails), licensed under **LGPL-2.1**, for the PC-6001 / mkII / mkIISR / 6601 / 6601SR emulation core (`src/vm/pc6001/`)
* [fmgen](http://retropc.net/cisc/sound/) (Copyright cisc), for the FM sound generator emulation (`src/vm/pc6001/device/fmgen/`)
* [XM6](http://retropc.net/pi/xm6/index.html) (Copyright PI.), licensed under **XM6 original license** (non-GPL), for the SHARP X68000 emulation core (`src/vm/x68000/xm6/`)
* [Munt (libmt32emu)](https://github.com/munt/munt) (Copyright KingGuppy / Sergm / Munt contributors), licensed under **LGPL-2.1+**, for the Roland MT-32 / LA sound emulation (`src/vm/midi_synth/midi/`)


## Notes

- Upstream license notice: [License_notice.md](License_notice.md)
- Project documentation: [docs/README.md](docs/README.md)
- Overview: [docs/overview.md](docs/overview.md)
- Build process: [docs/build-process.md](docs/build-process.md)
- Project wiki: <https://github.com/medamap/CommonSourceCodeProject/wiki>
- GPLv2 text: [`license/COPYING.txt`](license/COPYING.txt)
- LGPL-2.1 text (for `src/vm/pc6001/`): [`src/vm/pc6001/license.txt`](src/vm/pc6001/license.txt) *(or see GNU LGPL v2.1)*
- Note: Proprietary Roland MT-32 ROMs (MT32_CONTROL.ROM, MT32_PCM.ROM) and SoundFont (.sf2) files are not included in this repository.

## Build Requirements for X68000 (`src/vm/x68000/xm6/`)

To avoid license confusion between Common Source Project (GPLv2) and XM6 (proprietary license), several unmodified files from the original XM6 source archive (`xm6_206s.zip`) are excluded from this repository.

Before building the X68000 target, please obtain `xm6_206s.zip` and copy the following 9 files from its `vm/` directory into `src/vm/x68000/xm6/`:
- `starcpu.h`
- `cisc.h`
- `fmgen.h`, `fmgen.cpp`, `fmgeninl.h`
- `fmtimer.h`, `fmtimer.cpp`
- `opm.h`, `opm.cpp`

