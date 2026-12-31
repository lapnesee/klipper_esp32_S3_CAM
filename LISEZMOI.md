# ESP32-S3-CAM : caméra WiFi et extension Klipper

La carte montre une vidéo par WiFi et ajoute des entrées et sorties à Klipper par USB. Prévu pour une carte ESP32-S3-CAM N16R8 avec caméra OV5640. Compilation : voir [README.md](README.md).

## Premier flashage

Brancher la carte au PC par le port marqué **TTL**, puis :

```
idf.py -p PORT flash
```

Ce premier flashage par câble est obligatoire : il installe aussi de quoi revenir à l'ancienne version après une mise à jour ratée.

## WiFi

1. La carte crée un réseau `ESPCAM-xxxx`. Son mot de passe est dans les messages du port TTL (115200 bauds), à la ligne `Setup network`.
2. S'y connecter. Sur un téléphone, couper d'abord les données mobiles. Ouvrir `http://192.168.4.1/`.
3. Donner le nom et le mot de passe du WiFi (2,4 GHz), et choisir un mot de passe d'administration.
4. La nouvelle adresse est dans les messages du port TTL, à la ligne `Connected`. La réserver dans la box évite qu'elle change.

Pour changer de WiFi : appuyer 5 secondes sur BOOT, carte en marche.

**Tous les appareils du réseau peuvent voir la caméra.** Le mot de passe ne protège que les réglages et la mise à jour. Ne pas rendre la carte accessible depuis Internet.

## Klipper

1. Brancher le port USB natif de la carte (pas TTL) sur l'imprimante.
2. Copier [espcam.cfg](espcam.cfg) à côté de `printer.cfg`, compléter la ligne `serial`, et ajouter `[include espcam.cfg]` dans `printer.cfg`.
3. Redémarrer Klipper.

- Toutes les sorties sont éteintes tant que Klipper ne les allume pas.
- Ajouter une résistance vers la masse (10 kΩ) sur chaque commande de puissance : rien ne tient les broches pendant les premiers instants, ni carte débranchée.
- Si la carte est débranchée ou plante pendant une impression, Klipper arrête l'impression. Ensuite : `FIRMWARE_RESTART`.

## Caméra dans Valve Oil UI

**Settings → Cameras**, ajouter une caméra :

| Champ | Valeur |
| --- | --- |
| Type | MJPEG, et non le type « adaptive » proposé au départ |
| Adresse du flux | `http://ADRESSE/stream` |
| Adresse des photos | `http://ADRESSE/snapshot` |
| Rotation | 0 : la régler dans la page de la carte, pas aux deux endroits |

3 spectateurs au plus. La caméra d'origine garde le timelapse et les notifications.

La rotation de 90° est une étiquette dans l'image. Les navigateurs la suivent ; certains logiciels de montage l'ignorent.

## Mise à jour par WiFi

1. Arrêter Klipper : la carte refuse la mise à jour s'il l'utilise ou l'a utilisée dans les 10 dernières secondes.
2. Sur la page de la carte, choisir `build/klipper.bin` et donner le mot de passe d'administration.
3. La carte redémarre et garde la nouvelle version dès qu'elle a rejoint le WiFi. Attendre que la page revienne avant de relancer Klipper.
4. Relancer Klipper.

Si la nouvelle version plante au démarrage, l'ancienne revient seule. Si elle ne rejoint pas le WiFi, débrancher puis rebrancher la carte : l'ancienne revient.

## Dépannage

| Problème | À faire |
| --- | --- |
| Image saccadée | Rapprocher la carte de la box, ou choisir 800x600. Signal : `rssi` dans `/status`, bon au-dessus de -65, mauvais sous -75 |
| Image moins fine quand le WiFi est faible | Normal : la carte compresse plus (jusqu'à 30) pour envoyer plus d'images, puis revient à la qualité choisie. Pour l'éviter, décocher « Compression automatique » dans les réglages de l'image |
| Petits points noirs alignés | Défaut du capteur au-dessus de 800x600 |
| Première image lente | Normal : la caméra dort quand personne ne regarde (environ 2 s) |
| La vidéo s'arrête après `FIRMWARE_RESTART` | Normal : la carte redémarre, la vidéo revient en 10 s environ |
| Page injoignable | Lire les messages du port TTL : `Not connected (reason …)` indique un WiFi refusé ou absent |
| « Klipper utilise la carte » | Arrêter le service Klipper, attendre 10 secondes |
