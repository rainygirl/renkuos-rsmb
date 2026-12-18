# R SMB

**English** · [한국어](README.ko.md) · [日本語](README.ja.md) · [Italiano](README.it.md) · [Français](README.fr.md)

R SMB lets RenkuOS/HaikuOS open the shared folders of Windows PCs, Macs and
NAS devices on your network.

![Computers on the network in Tracker](docs/images/tracker.png)

![Network preferences and R SMB settings](docs/images/settings.png)

## Compared with FuseSMB

FuseSMB (`fusesmb_haiku`) is the older way to open shared folders on
RenkuOS/HaikuOS.

| | R SMB | FuseSMB |
| --- | --- | --- |
| Extra software | Nothing else to install | Needs the Samba package |
| Finding computers | Searches your network and shows each computer by name | Lists computers through Windows workgroups (NetBIOS), sorted by workgroup |
| Macs | Logs in with your normal Mac user name and password | Uses Samba's login |
| A slow computer | Other computers keep working | Every computer waits, because all of them share one lock |
| Saving | Can confirm that a file reached the server (fsync) | No fsync |
| Last change | 2026 | 2022 |

## Install

1. Open **Terminal**: click the feather menu at the top right of the screen,
   then **Applications > Terminal**.
2. Find out which kind your computer is: type `uname -m` in Terminal and
   press **Enter**. `x86_64` means 64-bit, `BePC` means 32-bit, `arm64`
   means arm64.
3. Copy the three lines for your computer, paste them into Terminal, and
   press **Enter**.

   **64-bit RenkuOS/HaikuOS:**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/x86_64
   pkgman refresh
   pkgman install rsmb
   ```

   **32-bit RenkuOS/HaikuOS:**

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

4. If Terminal asks a question, type **y** and press **Enter**.
5. When it finishes, an **R SMB** icon appears on the Desktop. Double-click
   it to see the computers on your network.

Or with one command, which picks the repository for the architecture by itself ([how it works](https://github.com/rainygirl/renkuos-rappmarket#install-with-one-command)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rsmb
```

## Staying connected

The R SMB volume is mounted when you log in. After that, R SMB keeps an eye
on the network: when Wi-Fi or a cable comes back, the address changes, or the
computer wakes from sleep, it connects the saved servers again by itself,
without making Tracker wait. Connected shares are checked every few minutes,
so a session the server dropped is replaced before you open a folder. A
server that cannot be reached is tried a few more times, then every ten
minutes. A notification appears only when a server that was connected cannot
be reached again, or refuses the saved login.

A file that is open while its server goes away does not freeze the program:
a file being read carries on once the server is back, and one being written
reports an error at once, so you can save it again.

To leave a server out, open **Settings…** in Preferences > Network > R SMB,
select the server, turn off **Connect at login and after network changes**
and press **Save login**. Turning R SMB off there turns all of this off. What
it did is written to `~/config/settings/RSMB-watch.log`.

## Finding servers

The servers R SMB has found before are remembered (in
`~/config/settings/RSMB_servers`) and asked for directly at the next login.
Then it listens for servers that announce themselves: Macs, Linux and NAS
devices over Bonjour (mDNS), Windows PCs and Samba over NetBIOS and
WS-Discovery. Only when none of that finds a server does it ask every
address of the network, at most once a day, a few addresses at a time. To
ask every address now, press **Scan whole network** in **Settings…**.

## Favorites

To keep a share you use often one double-click away, open **Settings…** in
Preferences > Network > R SMB, enter it as `smb://server/share` with its user
and password, give it a **Name** and press **Add to favorites**. Double-click
it in **Favorites** (or select it and press **Connect**) to open it in
Tracker. Passwords stay in Haiku KeyStore; `RSMB --open <name>` does the same
from Terminal.

## Command line

`/boot/system/apps/RSMB/RSMB` takes a few options in Terminal:

```
RSMB --open <name>     open a favorite in Tracker
RSMB --mount           mount the R SMB volume (--unmount to remove it)
RSMB --enable          turn R SMB on (--disable to turn it off)
RSMB --help            all options
RSMB --version         the installed version
RSMB --find-servers    list the servers on this network and how each was found
RSMB --scan-network    the same, asking every address of the network
```

Without an option it opens the settings, or brings them to the front.

## License

MIT. Includes libsmb2 (GNU LGPL 2.1) and parts of Haiku (MIT).

## AI disclosure

Parts of R SMB were developed with the assistance of AI coding tools
(Anthropic's Claude). All code has been reviewed and tested by the author.
