# Gehäuse für den Adafruit STEMMA Soil Sensor (#4026)

Umschließt nur den Elektronikkopf, die Sonde geht durch einen Schlitz in die Erde. PETG, zwei Teile, Schnappverschluss ohne Schrauben und Kleber.

| Datei | Inhalt |
|---|---|
| `soil_case_plate.stl` | alle Teile inkl. Stopfen auf einer Platte, druckfertig ausgerichtet |
| `soil_case_base.stl` / `soil_case_cover.stl` | Einzelteile |
| `soil_case_plugs.stl` | 4 Stopfen für Füllloch + Entlüftung (2 nötig, 2 Ersatz) |
| `build_soil_case.py` | Modell (Python + manifold3d), erzeugt die STLs neu |

Außenmaß 47,8 × 20,6 × 13 mm (mit Rasthaken 23,7 mm breit).

## Maße (aus der Adafruit-EAGLE-Datei)
Quelle: github.com/adafruit/Adafruit-STEMMA-Soil-Sensor-PCB, `Adafruit STEMMA Soil Sensor.brd`
- Platine 76,2 × 13,97 mm, 1,6 mm dick; Gesamthöhe laut Adafruit 7,0 mm
- 2 Löcher Ø 2,54 mm bei x = 22,86, y = 2,54 / 11,176 (gemessen vom Steckerende)
- Sensorkupfer beginnt bei x = 25,4; das Gehäuse deckt davon 6,4 mm ab (konstanter kleiner Offset, wird beim Kalibrieren mit erfasst)
- JST-PH-4 seitlich, Öffnung zur Platinenkante

## Abdichtung
Gewählt: **zwei kleine Vergusskammern an den Durchführungen**, die Elektronik selbst bleibt frei.
- **Sondenende:** Die Platine läuft durch eine Doppelwand. Die Kammer dazwischen reicht unter und über die Platine und wird mit Silikon gefüllt, das die Platine rundum umschließt.
- **Kabelende:** Die Litzen laufen durch eine Kerbe in einer Doppelwand, die Kammer dazwischen wird ebenso gefüllt.
- **Fuge:** Der Deckel greift mit einer Lippe in das Unterteil (Labyrinth) an den drei Seiten, die vierte Seite ist die Vergusskammer.

Warum so: Eine gedruckte Kabelverschraubung dichtet bei vier dünnen Einzellitzen nicht zuverlässig, und eine Dichtlippe am Platinenrand dichtet nicht gegen die raue Platinenkante. Komplett vergießen würde den Stecker festsetzen und Wärme vom Temperatursensor fernhalten. Die beiden Kammern dichten genau die zwei Stellen, an denen Wasser reinkommt.

**Material:** neutralvernetzendes Silikon (Aufschrift „neutral“, z. B. Aquarium- oder Fenstersilikon). Kein essigsaures Sanitärsilikon (riecht nach Essig), das korrodiert Kupfer.

## Zusammenbau
1. JST-Kabel einstecken, Platine aufs Unterteil legen (Stifte durch die Löcher).
2. Etwas Silikon in beide Kammern im Unterteil, rund um Platine und Litzen.
3. Deckel aufdrücken, die vier Haken rasten hörbar ein.
4. Über die Füllöffnung im Deckel (große Bohrung) nachspritzen, bis an der kleinen Entlüftung Silikon kommt. Dann pro Kammer einen Stopfen eindrücken (großer Zapfen ins Füllloch, kleiner in die Entlüftung), überquellendes Silikon abwischen. 24 h aushärten lassen.

Öffnen: Haken mit dem Fingernagel nach außen ziehen, Silikon mit Cutter an der Fuge trennen.

## Druck
Unterteil Boden unten, Deckel Dach unten, beide ohne Stützen. Das Skript meldet 0 schwebende Bereiche. 0,2 mm Schicht, 3 Wände reichen.
Noch nicht gedruckt und getestet.
