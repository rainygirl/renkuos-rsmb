# R SMB

[English](README.md) · **한국어** · [日本語](README.ja.md) · [Italiano](README.it.md) · [Français](README.fr.md)

R SMB를 설치하면 RenkuOS/HaikuOS에서 같은 네트워크에 있는
Windows PC, Mac, NAS의 공유 폴더를 열 수 있습니다.

![Tracker에서 본 네트워크의 컴퓨터들](docs/images/tracker.png)

![네트워크 설정과 R SMB 설정 창](docs/images/settings.png)

## FuseSMB와 비교

FuseSMB(`fusesmb_haiku`)는 RenkuOS/HaikuOS에서 공유 폴더를 열던 예전 방법입니다.

| | R SMB | FuseSMB |
| --- | --- | --- |
| 따로 설치할 것 | 없음 | Samba 패키지가 필요함 |
| 컴퓨터 찾기 | 네트워크를 직접 찾아 컴퓨터를 이름으로 보여 줌 | Windows 작업 그룹(NetBIOS)으로 찾아 작업 그룹별로 보여 줌 |
| Mac | 평소 쓰는 Mac 사용자 이름과 비밀번호로 로그인 | Samba의 로그인 방식을 따름 |
| 느린 컴퓨터가 있을 때 | 다른 컴퓨터는 그대로 동작 | 모든 컴퓨터가 잠금 하나를 같이 써서 함께 기다림 |
| 저장 | 파일이 서버에 저장됐는지 확인 가능(fsync) | fsync 없음 |
| 마지막 변경 | 2026년 | 2022년 |

## 설치

1. **터미널**을 엽니다. 화면 오른쪽 위의 깃털 메뉴를 누르고
   **응용 프로그램 > 터미널**을 누릅니다.
2. 내 컴퓨터의 종류를 확인합니다. 터미널에 `uname -m`을 입력하고 **Enter**를
   누르세요. `x86_64`는 64비트, `BePC`는 32비트, `arm64`는 arm64입니다.
3. 내 컴퓨터에 맞는 세 줄을 복사해 터미널에 붙여 넣고 **Enter**를 누릅니다.

   **64비트 RenkuOS/HaikuOS:**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/x86_64
   pkgman refresh
   pkgman install rsmb
   ```

   **32비트 RenkuOS/HaikuOS:**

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

4. 터미널이 무언가를 물어보면 **y**를 입력하고 **Enter**를 누릅니다.
5. 설치가 끝나면 데스크탑에 **R SMB** 아이콘이 생깁니다. 두 번 누르면
   네트워크의 컴퓨터들이 보입니다.

또는 명령 한 줄로 설치할 수도 있습니다. 아키텍처에 맞는 저장소를 알아서 고릅니다([설명](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.ko.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rsmb
```

## 연결 유지

로그인하면 R SMB 볼륨이 마운트됩니다. 그 뒤로 R SMB가 네트워크를 지켜보다가
Wi-Fi나 케이블이 다시 연결되거나, 주소가 바뀌거나, 컴퓨터가 잠자기에서 깨어나면
저장된 서버에 스스로 다시 연결합니다. 이때 Tracker를 기다리게 하지 않습니다.
연결된 공유는 몇 분마다 확인하므로, 서버가 끊은 세션은 폴더를 열기 전에 새로
바뀝니다. 연결할 수 없는 서버는 몇 번 더 시도한 뒤 10분마다 다시 시도합니다.
알림은 연결되어 있던 서버에 다시 연결하지 못했을 때나, 서버가 저장된 로그인을
거부했을 때만 나타납니다.

서버가 사라진 동안 열려 있던 파일 때문에 프로그램이 멈추지 않습니다. 읽던 파일은
서버가 돌아오면 이어서 읽고, 쓰던 파일은 바로 오류를 알리므로 다시 저장하면 됩니다.

어떤 서버를 빼려면 환경설정 > 네트워크 > R SMB에서 **설정…**을 열고, 서버를
선택한 뒤 **로그인할 때와 네트워크가 바뀐 뒤 자동으로 연결**을 끄고 **로그인
저장**을 누르세요. 그곳에서 R SMB를 끄면 이 기능도 모두 꺼집니다. 한 일은
`~/config/settings/RSMB-watch.log`에 기록됩니다.

## 서버 찾기

R SMB는 전에 찾은 서버를 기억해 두었다가(`~/config/settings/RSMB_servers`)
다음 로그인 때 바로 물어봅니다. 그다음 스스로 알리는 서버를 찾습니다. Mac,
Linux, NAS는 Bonjour(mDNS)로, Windows PC와 Samba는 NetBIOS와 WS-Discovery로
찾습니다. 이렇게 해서 서버를 하나도 찾지 못했을 때만 네트워크의 모든 주소에
물어보며, 하루에 한 번까지, 몇 개씩 천천히 물어봅니다. 지금 모든 주소에
물어보려면 **설정…**에서 **네트워크 전체 검색**을 누르세요.

## 즐겨찾기

자주 쓰는 공유를 두 번 클릭으로 열려면 환경설정 > 네트워크 > R SMB에서
**설정…**을 열고, `smb://서버/공유`와 사용자 이름, 비밀번호를 입력한 뒤
**이름**을 정하고 **즐겨찾기에 추가**를 누르세요. **즐겨찾기**에서 두 번
클릭하면(또는 선택하고 **연결**을 누르면) Tracker에서 열립니다. 비밀번호는
Haiku KeyStore에 보관됩니다. 터미널에서는 `RSMB --open <이름>`으로 열 수 있습니다.

## 명령줄

터미널에서 `/boot/system/apps/RSMB/RSMB`에 몇 가지 옵션을 줄 수 있습니다.

```
RSMB --open <이름>     즐겨찾기를 Tracker에서 열기
RSMB --mount           R SMB 볼륨 마운트 (--unmount로 해제)
RSMB --enable          R SMB 켜기 (--disable로 끄기)
RSMB --help            모든 옵션 보기
RSMB --version         설치된 버전 보기
RSMB --find-servers    이 네트워크의 서버와 각각 찾은 방법 보기
RSMB --scan-network    위와 같지만 네트워크의 모든 주소에 물어보기
```

옵션 없이 실행하면 설정 창이 열리거나, 이미 열려 있으면 앞으로 나옵니다.

## 라이선스

MIT. libsmb2(GNU LGPL 2.1)와 Haiku의 일부(MIT)가 포함되어 있습니다.

## AI 사용 고지

R SMB의 일부는 AI 코딩 도구(Anthropic Claude)의 도움을 받아 개발했습니다.
모든 코드는 작성자가 검토하고 테스트했습니다.
