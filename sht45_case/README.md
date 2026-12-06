# SHT45-Gehäuse (Lamellen-Wetterhütte mit Klappdeckel)

Für das Adafruit SHT45-Breakout (#5665), Anschluss per Dupont an der Stiftleiste. Keine Schrauben, kein Kleber.

- `sht45_case_body.stl` – Gehäuse mit Dach und Lamellen. Druck: Dach auf dem Bett, ohne Stützen.
- `sht45_case_lid.stl` – Bodendeckel mit Luftschlitzen, zwei offenen Scharnieraugen und Schnappverschluss. Druck: so wie er liegt, ohne Stützen.
- `sht45_case_plate.stl` – beide Teile nebeneinander in einer Datei, für einen einzigen Druckauftrag.
- Halterung: `../cam/case/pole_clip_19mm.stl` (derselbe Clip wie bei der Kamera) + M3×16 + M3-Mutter, für eine senkrechte Stange.

Maße der Platine aus der offiziellen Adafruit-EAGLE-Datei: 25,4 × 17,78 × 1,6 mm, Löcher 2,5 mm im Abstand 20,32 × 12,7 mm.

## Zusammenbau
1. Dupont-Kabel auf die Stiftleiste stecken.
2. Platine mit dem Sensor nach oben von unten unters Dach drücken, bis die zwei Haken an den Längsseiten einrasten.
   Zwei Stifte greifen dabei in zwei diagonale Löcher. Zum Lösen die Haken mit dem Fingernagel nach außen drücken.
3. Kabel durch die Kerbe unten in der Wand unter der Stiftleiste legen.
4. Deckel einhängen: Deckel von unten ansetzen und auf der Scharnierseite nach oben drücken, bis die zwei offenen Augen am Deckel auf dem Stift am Gehäuse einrasten.
5. Deckel hochklappen, die Lasche rastet über der Nase ein. Öffnen: Lasche oben nach außen ziehen.

Luft kommt durch den Deckel rein und geht durch die 45°-Lamellen raus. Dach und Lamellen halten das Lampenlicht vom Sensor ab.
Nicht direkt unter Lampe, Treiber oder Lüftermotor hängen.

Neu bauen: `python3 build_sht45_case.py` (braucht `manifold3d`, `numpy`). Das Skript prüft auch, dass Deckel und Gehäuse beim Aufklappen (0–120°) nicht kollidieren, und dass keine Teile frei in der Luft beginnen (schwebende Bereiche).
