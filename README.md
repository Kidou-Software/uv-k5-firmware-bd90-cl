# OSFW-bd90-cl : firmware UV-K5 pilotable par le câble

Firmware pour **Quansheng UV-K5 / K5-1 à processeur DP32G030** (bootloader 2.x).
Il reprend **à l'identique** le firmware *fagci mod* `OSFW-bd90ca3` (17/10/2023), lui-même dérivé de
l'*Open Edition* de DualTachyon. Il y ajoute de quoi **piloter et analyser la radio depuis un PC** par le
câble de programmation.

> ⚠️ **Ne convient pas aux UV-K1 ni aux UV-K5 V3** (processeur PY32F071). Les flasher avec ce fichier les
> bloquerait.

## Ce qui change par rapport à `OSFW-bd90ca3`

### Ajouté : commandes par le câble

Elles utilisent le protocole habituel (trames `AB CD … DC BA`, 38400 bauds, même chiffrement et même CRC
que les commandes d'origine). **Aucune ne peut faire émettre la radio** : le PTT ne passe pas par le clavier,
il est lu sur sa propre broche, et la commande « touche » refuse ce code.

| Commande | Réponse | Rôle |
|---|---|---|
| `0x0601` touche, durée | `0x0602` | Appui sur une touche (0-9, MENU, ↑, ↓, EXIT, \*, F, touches latérales), durée en pas de 10 ms. 150 = appui long |
| `0x0603` 1re page, nb de pages | `0x0604` | Copie de l'écran : 8 pages de 128 octets (page 0 = ligne d'état), 8 pixels verticaux par octet |
| `0x0605` fréquence, mode | `0x0606` | Change la fréquence d'écoute **en direct**, sans écrire en mémoire (mode : 0 FM, 1 AM, 0xFF inchangé) |
| `0x0607` début, pas, nombre, délai | `0x0608` | Balayage : niveau reçu sur jusqu'à 200 fréquences (1 octet par point, dBm = valeur − 160), puis retour à la fréquence d'écoute |
| `0x0609` | `0x060A` | État : fréquences RX/TX, signal, bruit, mode, bande, ce que fait la radio, écran affiché, squelch… |

Les fréquences sont en pas de 10 Hz, en petit-boutiste, comme dans le reste du protocole.
Pendant un balayage, le son est coupé. Les commandes de fréquence et de balayage sont refusées pendant une
émission et quand l'analyseur de spectre est ouvert.

### Corrigé

- **La barre de signal ne s'écrit plus par-dessus le message « Long Press # / To Unlock »** quand on touche le
  clavier verrouillé pendant une réception.
- **Le clavier ne se fige plus** quand un logiciel (CHIRP…) lit la radio par le câble : ce gel venait du
  compte à rebours de la radio FM.

### Retiré

- **La radio FM (87-108 MHz)**, uniquement pour libérer la place nécessaire. Tout le reste est inchangé :
  menus, analyseur de spectre (F + 5), scan, réglages d'émission et de réception.

## Installer

1. Télécharger `OSFW-bd90-cl.packed.bin` dans les *Releases*.
2. Radio éteinte, câble branché : allumer en **maintenant PTT**. La lampe s'allume, l'écran reste vide.
3. Flasher avec n'importe quel outil habituel (k5prog, uvtools, CHIRP…).

Le calibrage et les canaux sont conservés : ils sont dans l'EEPROM, que le flash ne touche pas.
Pour revenir en arrière, flasher n'importe quel autre firmware pour DP32G030 de la même façon.

## Compiler

Avec **GCC Arm 10.3-2021.10** (celui de la version d'origine ; une version plus récente peut dépasser les 60 Ko) :

```sh
git clone --recursive https://github.com/Kidou-Software/uv-k5-firmware-bd90-cl
cd uv-k5-firmware-bd90-cl
make
```

Sous-modules figés sur les versions de 2023 : `printf` **v4.0.0** (la v4.2 est trop grosse) et `CMSIS_5` **5.9.0**.
Le `make` produit `firmware.bin` (brut) et, si Python et `crcmod` sont installés, `firmware.packed.bin`.

## Responsabilité

Fourni tel quel, sans garantie. Émettre sur une fréquence sans en avoir le droit est interdit : ce firmware
ne change rien aux réglages d'émission, c'est à chacun de respecter la réglementation de son pays.

## Licence et origines

Apache 2.0, comme les projets d'origine :
[DualTachyon/uv-k5-firmware](https://github.com/DualTachyon/uv-k5-firmware) →
[fagci/uv-k5-firmware-fagci-mod](https://github.com/fagci/uv-k5-firmware-fagci-mod) (commit `bd90ca3`) → ce dépôt.
