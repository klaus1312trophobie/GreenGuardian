# SHT45-Gehäuse (Lamellen-Wetterhütte)

Für das Adafruit SHT45-Breakout (#5665), Anschluss per Dupont an der Stiftleiste.

- `sht45_case.stl` – Gehäuse, druckfertig ausgerichtet (Dach auf dem Druckbett), PETG, ohne Stützen.
- Halterung: `../cam/case/pole_clip_19mm.stl` (derselbe Clip wie bei der Kamera) + M3×16-Schraube + M3-Mutter.
- Platine: 2–4 Schrauben M2,5×6 (selbstschneidend oder normale Maschinenschraube, Vorbohrung 2,1 mm).
- Maße der Platine aus der offiziellen Adafruit-EAGLE-Datei: 25,4 × 17,78 × 1,6 mm, Löcher 2,5 mm im Abstand 20,32 × 12,7 mm.

Aufbau: Platine mit Sensor nach oben unter das Dach geschraubt (5 mm Luft), Stiftleiste zeigt nach unten,
Dupont-Stecker hängen nach unten, Kabel gehen unten raus und werden mit einem Kabelbinder am Quersteg gesichert.
Luft kommt unten rein und geht durch 45°-Lamellen an allen vier Seiten raus. Dach und Lamellen schirmen das Licht der Lampe ab.

Der Clip ist für eine senkrechte Zeltstange gedacht. Nicht direkt unter Lampe, Treiber oder Lüftermotor hängen.

Neu bauen: `python3 build_sht45_case.py` (braucht `manifold3d`, `numpy`).
