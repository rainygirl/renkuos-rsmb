# R SMB

[English](README.md) · [한국어](README.ko.md) · [日本語](README.ja.md) · [Italiano](README.it.md) · **Français**

R SMB permet à RenkuOS/HaikuOS d'ouvrir les dossiers partagés des PC Windows,
des Mac et des NAS de votre réseau.

![Les ordinateurs du réseau dans Tracker](docs/images/tracker.png)

![Préférences Réseau et réglages de R SMB](docs/images/settings.png)

## Comparaison avec FuseSMB

FuseSMB (`fusesmb_haiku`) est l'ancienne façon d'ouvrir les dossiers partagés
sous RenkuOS/HaikuOS.

| | R SMB | FuseSMB |
| --- | --- | --- |
| Logiciel en plus | Rien à installer | Nécessite le paquet Samba |
| Recherche des ordinateurs | Cherche sur le réseau et affiche chaque ordinateur par son nom | Liste les ordinateurs par groupes de travail Windows (NetBIOS), classés par groupe |
| Mac | Connexion avec le nom d'utilisateur et le mot de passe habituels du Mac | Utilise la connexion de Samba |
| Un ordinateur lent | Les autres ordinateurs continuent de fonctionner | Tous les ordinateurs attendent, car ils partagent un seul verrou |
| Enregistrement | Peut confirmer que le fichier est arrivé sur le serveur (fsync) | Pas de fsync |
| Dernière modification | 2026 | 2022 |

## Installation

1. Ouvrez le **Terminal** : cliquez sur le menu en forme de plume en haut à
   droite de l'écran, puis sur **Applications > Terminal**.
2. Vérifiez le type de votre ordinateur : tapez `uname -m` dans le Terminal
   et appuyez sur **Entrée**. `x86_64` signifie 64 bits, `BePC` 32 bits,
   `arm64` arm64.
3. Copiez les trois lignes qui correspondent à votre ordinateur, collez-les
   dans le Terminal et appuyez sur **Entrée**.

   **RenkuOS/HaikuOS 64 bits :**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/x86_64
   pkgman refresh
   pkgman install rsmb
   ```

   **RenkuOS/HaikuOS 32 bits :**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2
   pkgman refresh
   pkgman install rsmb_x86
   ```

   **arm64 (RENKU) :**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/arm64
   pkgman refresh
   pkgman install rsmb
   ```

4. Si le Terminal pose une question, tapez **y** et appuyez sur **Entrée**.
5. À la fin, une icône **R SMB** apparaît sur le Bureau. Double-cliquez dessus
   pour voir les ordinateurs de votre réseau.

Ou en une seule commande, qui choisit elle-même le dépôt de l'architecture ([comment ça marche](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.fr.md)) :

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rsmb
```

## Rester connecté

Le volume R SMB est monté à l'ouverture de session. Ensuite, R SMB surveille
le réseau : quand le Wi-Fi ou le câble revient, que l'adresse change ou que
l'ordinateur sort de veille, il reconnecte de lui-même les serveurs
enregistrés, sans faire attendre Tracker. Les partages connectés sont vérifiés
toutes les quelques minutes : une session coupée par le serveur est remplacée
avant que vous n'ouvriez un dossier. Un serveur injoignable est réessayé
quelques fois, puis toutes les dix minutes. Une notification n'apparaît que si
un serveur qui était connecté ne peut plus être joint, ou s'il refuse les
identifiants enregistrés.

Un fichier ouvert quand son serveur disparaît ne bloque pas le programme : un
fichier en lecture reprend quand le serveur revient, un fichier en écriture
signale tout de suite une erreur, et vous pouvez l'enregistrer à nouveau.

Pour exclure un serveur, ouvrez **Réglages…** dans Préférences > Réseau >
R SMB, sélectionnez le serveur, désactivez **Connecter à l'ouverture de
session et après un changement de réseau** et cliquez sur **Enregistrer**.
Désactiver R SMB à cet endroit désactive tout cela. Ce qu'il a fait est écrit
dans `~/config/settings/RSMB-watch.log`.

## Trouver les serveurs

R SMB retient les serveurs qu'il a déjà trouvés (dans
`~/config/settings/RSMB_servers`) et les interroge directement à l'ouverture
de session suivante. Il écoute ensuite les serveurs qui s'annoncent d'eux-mêmes :
Mac, Linux et NAS par Bonjour (mDNS), PC Windows et Samba par NetBIOS et
WS-Discovery. Seulement si rien de cela ne trouve de serveur, il interroge
chaque adresse du réseau, au plus une fois par jour et quelques adresses à la
fois. Pour interroger toutes les adresses tout de suite, cliquez sur
**Analyser tout le réseau** dans **Réglages…**.

## Favoris

Pour ouvrir d'un double-clic un partage que vous utilisez souvent, ouvrez
**Réglages…** dans Préférences > Réseau > R SMB, saisissez-le sous la forme
`smb://serveur/partage` avec l'utilisateur et le mot de passe, donnez-lui un
**Nom** et cliquez sur **Ajouter aux favoris**. Double-cliquez dessus dans
**Favoris** (ou sélectionnez-le et cliquez sur **Se connecter**) pour l'ouvrir
dans Tracker. Les mots de passe restent dans le KeyStore de Haiku ;
`RSMB --open <nom>` fait de même depuis le Terminal.

## Ligne de commande

Depuis le Terminal, `/boot/system/apps/RSMB/RSMB` accepte quelques options :

```
RSMB --open <nom>      ouvre un favori dans Tracker
RSMB --mount           monte le volume R SMB (--unmount pour le démonter)
RSMB --enable          active R SMB (--disable pour le désactiver)
RSMB --help            toutes les options
RSMB --version         la version installée
RSMB --find-servers    liste les serveurs de ce réseau et comment chacun a été trouvé
RSMB --scan-network    de même, en interrogeant chaque adresse du réseau
```

Sans option, il ouvre les réglages, ou les met au premier plan.

## Licence

MIT. Inclut libsmb2 (GNU LGPL 2.1) et des parties de Haiku (MIT).

## Utilisation de l'IA

Certaines parties de R SMB ont été développées avec l'aide d'outils de programmation à base d'IA (Claude d'Anthropic). Tout le code a été relu et testé par l'auteur.
