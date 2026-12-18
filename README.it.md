# R SMB

[English](README.md) · [한국어](README.ko.md) · [日本語](README.ja.md) · **Italiano** · [Français](README.fr.md)

R SMB permette a RenkuOS/HaikuOS di aprire le cartelle condivise di PC
Windows, Mac e dispositivi NAS della tua rete.

![I computer della rete in Tracker](docs/images/tracker.png)

![Preferenze di rete e impostazioni di R SMB](docs/images/settings.png)

## Confronto con FuseSMB

FuseSMB (`fusesmb_haiku`) è il modo più vecchio per aprire le cartelle
condivise su RenkuOS/HaikuOS.

| | R SMB | FuseSMB |
| --- | --- | --- |
| Software in più | Nulla da installare | Serve il pacchetto Samba |
| Ricerca dei computer | Cerca nella rete e mostra ogni computer per nome | Elenca i computer tramite i gruppi di lavoro Windows (NetBIOS), divisi per gruppo |
| Mac | Accesso con il normale nome utente e password del Mac | Usa l'accesso di Samba |
| Un computer lento | Gli altri computer continuano a funzionare | Tutti i computer aspettano, perché condividono un unico blocco |
| Salvataggio | Può confermare che il file è arrivato al server (fsync) | Niente fsync |
| Ultima modifica | 2026 | 2022 |

## Installazione

1. Apri il **Terminale**: fai clic sul menu con la piuma in alto a destra,
   poi su **Applicazioni > Terminale**.
2. Scopri che tipo di computer hai: scrivi `uname -m` nel Terminale e premi
   **Invio**. `x86_64` significa 64 bit, `BePC` 32 bit, `arm64` arm64.
3. Copia le tre righe adatte al tuo computer, incollale nel Terminale e premi
   **Invio**.

   **RenkuOS/HaikuOS a 64 bit:**

   ```sh
   pkgman add-repo https://pkgman.rainygirl.com/x86_64
   pkgman refresh
   pkgman install rsmb
   ```

   **RenkuOS/HaikuOS a 32 bit:**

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

4. Se il Terminale fa una domanda, scrivi **y** e premi **Invio**.
5. Alla fine compare l'icona **R SMB** sulla Scrivania. Fai doppio clic per
   vedere i computer della tua rete.

Oppure con un solo comando, che sceglie da sé il repository per l'architettura ([come funziona](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.it.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rsmb
```

## Restare connessi

Il volume R SMB viene montato all'accesso. Poi R SMB tiene d'occhio la rete:
quando il Wi-Fi o il cavo tornano, l'indirizzo cambia o il computer esce
dallo stop, ricollega da solo i server salvati, senza far aspettare Tracker.
Le condivisioni connesse vengono controllate ogni pochi minuti, così una
sessione chiusa dal server viene sostituita prima che tu apra una cartella.
Un server che non si raggiunge viene riprovato qualche volta, poi ogni dieci
minuti. Compare una notifica solo quando un server che era connesso non si
riesce più a raggiungere, o quando rifiuta le credenziali salvate.

Un file aperto mentre il suo server sparisce non blocca il programma: un file
in lettura riprende quando il server torna, uno in scrittura segnala subito
un errore, così puoi salvarlo di nuovo.

Per escludere un server, apri **Impostazioni…** in Preferenze > Rete > R SMB,
seleziona il server, disattiva **Connetti all'accesso e dopo i cambi di rete**
e premi **Salva credenziali**. Disabilitando R SMB lì si disattiva tutto
questo. Quello che ha fatto è scritto in `~/config/settings/RSMB-watch.log`.

## Trovare i server

R SMB ricorda i server trovati in precedenza (in
`~/config/settings/RSMB_servers`) e al login successivo li interroga
direttamente. Poi ascolta i server che si annunciano da soli: Mac, Linux e NAS
tramite Bonjour (mDNS), PC Windows e Samba tramite NetBIOS e WS-Discovery.
Solo se così non trova nessun server interroga ogni indirizzo della rete, al
massimo una volta al giorno e pochi indirizzi alla volta. Per interrogare
subito ogni indirizzo, premi **Scansiona tutta la rete** in **Impostazioni…**.

## Preferiti

Per aprire con un doppio clic una condivisione che usi spesso, apri
**Impostazioni…** in Preferenze > Rete > R SMB, inseriscila come
`smb://server/condivisione` con nome utente e password, dalle un **Nome** e
premi **Aggiungi ai preferiti**. Fai doppio clic su di essa in **Preferiti**
(o selezionala e premi **Connetti**) per aprirla in Tracker. Le password
restano nel KeyStore di Haiku; `RSMB --open <nome>` fa lo stesso dal Terminale.

## Riga di comando

Dal Terminale, `/boot/system/apps/RSMB/RSMB` accetta alcune opzioni:

```
RSMB --open <nome>     apre un preferito in Tracker
RSMB --mount           monta il volume R SMB (--unmount per smontarlo)
RSMB --enable          attiva R SMB (--disable per disattivarlo)
RSMB --help            tutte le opzioni
RSMB --version         la versione installata
RSMB --find-servers    elenca i server di questa rete e come è stato trovato ognuno
RSMB --scan-network    lo stesso, interrogando ogni indirizzo della rete
```

Senza opzioni apre le impostazioni, o le porta in primo piano.

## Licenza

MIT. Include libsmb2 (GNU LGPL 2.1) e parti di Haiku (MIT).

## Uso dell'IA

Parti di R SMB sono state sviluppate con l'aiuto di strumenti di programmazione basati sull'IA (Claude di Anthropic). Tutto il codice è stato rivisto e testato dall'autore.
