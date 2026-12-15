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
le réseau : quand le Wi-Fi ou le câble revient, ou que l'adresse change, il
reconnecte de lui-même les serveurs enregistrés, sans faire attendre Tracker.
Un serveur injoignable est réessayé quelques fois, puis laissé de côté
jusqu'au prochain changement de réseau. Une notification n'apparaît que si un
serveur qui était connecté ne peut plus être joint, ou s'il refuse les
identifiants enregistrés.

Pour exclure un serveur, ouvrez **Réglages…** dans Préférences > Réseau >
R SMB, sélectionnez le serveur, désactivez **Connecter à l'ouverture de
session et après un changement de réseau** et cliquez sur **Enregistrer**.
Désactiver R SMB à cet endroit désactive tout cela. Ce qu'il a fait est écrit
dans `~/config/settings/RSMB-watch.log`.

## Licence

MIT. Inclut libsmb2 (GNU LGPL 2.1) et des parties de Haiku (MIT).

## Utilisation de l'IA

Certaines parties de R SMB ont été développées avec l'aide d'outils de programmation à base d'IA (Claude d'Anthropic). Tout le code a été relu et testé par l'auteur.
