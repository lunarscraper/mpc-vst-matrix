# Sequencer-Zentrale (SeqHub) – Konzept

Arbeitstitel **SeqHub**. Matrix wird zur Zentrale für alle Sequencer-Plugins der Force: Sie sieht, was Euclidier,
Acid, Maze, DrumGen, Cadenza, V-Filter FLOW … gerade spielen, zeigt alles auf einen Blick (Force-Pads, iPad) und kann
später auch eingreifen. Ohne Eingriff in die Firmware, ohne Hooks: Die Plugins laufen alle im Prozess der
Force-Software und tauschen ihre Daten über einen gemeinsamen Speicherbereich aus.

Stand: Konzept, 29.11.2026. Grundlage: Matrix 0.2.0 (Pads über mpc-addin-surface), Euclidier (master), DrumGen (main),
V-Filter (main).

## Ziel

- **Alle Spuren auf einen Blick:** Jede Spur jedes angeschlossenen Sequencers als Zeile, mit mitlaufender Position.
- **Live eingreifen (ab Phase 2):** Steps setzen, Spuren stumm schalten, würfeln, direkt aus der Zentrale.
- **Jeder Sequencer bleibt eigenständig:** Er spielt weiter über seinen eigenen MIDI-Port, speichert seine Muster
  selbst und funktioniert auch ohne Matrix. Die Zentrale ist eine Anzeige und Bedienung, kein zweiter Sequencer.

## Aufbau

```
 Euclidier FX ─┐                         ┌─► Matrix: Pads der Force (über mpc-addin-surface)
 Acid FX ──────┤   /dev/shm/forcehub-seq ├─► Matrix: iPad-Ansicht (Web-Hub, Port 8000)
 DrumGen ──────┼──► (gemeinsamer         ├─► CC-Map-Hub: Anzeige für Zuschauer (optional)
 Cadenza FX ───┤     Speicherbereich)    │
 V-Filter ─────┘          ▲              │
                          └── Befehle ◄──┘  (ab Phase 2: Step an/aus, Mute, Würfeln)
```

**Warum `/dev/shm` und nicht eine Funktion im Addin:** Jedes Plugin ist eine eigene `.so`; sie sehen ihre Symbole
gegenseitig nicht. Ein benannter Speicherbereich (`shm_open` + `mmap`) ist für alle gleich erreichbar, braucht kein
Addin und funktioniert auch auf einem anderen Gerät (MPC, PC-Host), falls die Force einmal ersetzt wird.

## Der gemeinsame Speicherbereich

Datei `vst/seqhub.h`, in jedem beteiligten Repo identisch (wie `forcehub.h`, Versionsnummer im Kopf).
Größe fest, rund 48 KiB: ein Kopf und **16 Plätze**.

| Teil | Inhalt |
|---|---|
| Kopf | Kennung `FHS1`, Version, Anzahl Plätze |
| Platz: Verwaltung | Besitzer (Token), Herzschlag (ms), Schreibzähler |
| Platz: Steckbrief | Name (z. B. „Euclidier“), Art (Drum / Mono / Akkord), Farbe, MIDI-Port-Name |
| Platz: Zustand | läuft ja/nein, Tempo, Anzahl Spuren (1–16), Steps pro Spur (1–64) |
| Platz: je Spur | Name (8 Zeichen), Länge, aktuelle Position, Kanal/Note, stumm ja/nein |
| Platz: Raster | je Spur und Step: Velocity (0 = aus) und Note |
| Platz: Befehle | kleine Liste (32 Einträge) von der Zentrale an das Plugin, ab Phase 2 |

**Ein Platz pro Plugin-Instanz.** Beim Start sucht sich das Plugin einen freien Platz (oder einen, dessen
Herzschlag älter als 2 Sekunden ist, z. B. nach einem Absturz) und belegt ihn mit seinem Token. Beim Schließen gibt
es ihn frei.

**Schreiben ohne Sperren:** Das Plugin schreibt im Audio-Thread. Vor dem Schreiben zählt es den Schreibzähler hoch
(ungerade = „wird gerade geschrieben“), danach noch einmal (gerade = fertig). Die Zentrale liest, prüft den Zähler
vorher und nachher und verwirft einen halb geschriebenen Stand. Kein Warten, kein Knacksen.

**Wie oft:** Position und Herzschlag bei jedem Step, das Raster nur, wenn sich am Muster etwas geändert hat.

## Der Baustein in jedem Sequencer

Eine kleine Klasse `SeqHubSlot` (in `seqhub.h`), drei Aufrufe:

1. `open("Euclidier", Art, Farbe)` beim Start des Plugins.
2. `publish(...)` im Audio-Thread: Positionen bei jedem Step, das Raster nach jeder Änderung.
3. `poll(Befehl)` im Audio-Thread (ab Phase 2): Befehle der Zentrale abholen und anwenden.

Für den **Euclidier** sind die Daten schon da: 8 Spuren (`EQSEQ`), Muster über `pattern()`, Position über
`playStep()`, Steps umschalten über `toggleStep()`. Der Anschluss ist dort am einfachsten, deshalb kommt er zuerst.

## Die ersten drei Sequencer

| Plugin | Art | Was es meldet | Besonderheit |
|---|---|---|---|
| Euclidier / Euclidier FX | Drum | 8 Spuren × bis 32 Steps, je Spur Note und Kanal | Muster wird aus Pulsen/Verschiebung berechnet; `toggleStep()` gibt es schon |
| DrumGen / DrumGen FX | Drum | 8 Spuren × bis 32 Steps mit Velocity (127/80/30) | Muster wird aus Stil-Wahrscheinlichkeiten gewürfelt (Seeds); AUTO würfelt alle n Takte neu |
| V-Filter | Mono + Modulation | 16 Steps: Note, Vokal (A–U), Pegel | Bei FLOW entstehen die Noten laufend neu; die Zentrale zeigt dann die gerade gespielten Steps |

Für die Zentrale sind Euclidier und DrumGen gleich gebaut (8 × Steps) und passen genau auf die Pads. Der V-Filter
erscheint als eine Notenzeile (Tonhöhe als Farbe), darunter Vokal und Pegel als Balken.

## Darstellung

**Force-Pads (Matrix-Modus über Stop All):** Die Launch-Taste 2 schaltet bisher auf Matrix-Spuren 9–16. Neu: Jeder
weitere Druck blättert durch die angeschlossenen Sequencer, also 9–16 → Euclidier → Acid → … → wieder 9–16. Ein
Sequencer mit 8 Spuren (Euclidier) füllt die Pads genau: eine Zeile pro Spur, eine Spalte pro Step der aktuellen
Seite, das Lauflicht in seiner eigenen Position. Ein Sequencer mit einer Spur (Acid) zeigt seine Noten über die
Zeilen verteilt (Tonhöhe = Zeile, wie ein Piano Roll).

**iPad (Matrix-Seite im Web-Hub):** Ein neuer Reiter „Zentrale“: alle angeschlossenen Sequencer untereinander, jede
Spur als Zeile, Position mitlaufend, Farbe pro Plugin. Antippen öffnet die große Ansicht eines Sequencers.

## Phasen

**Phase 1 – Anzeigen (Euclidier, DrumGen, V-Filter + Matrix)**
- `seqhub.h` mit Platz-Verwaltung, Schreibzähler und Herzschlag, Tests am PC (zwei Plugins, ein Absturz, volle Plätze).
- Euclidier (FX), DrumGen (FX) und V-Filter melden ihre Spuren, Steps und Positionen.
- Matrix zeigt sie auf den Pads (Launch 2 blättert) und im iPad-Reiter „Zentrale“, nur lesend.
- Test auf der Force: DrumGen und Euclidier FX laufen, Matrix-Modus, beide Lauflichter auf den Pads.

**Phase 2 – Eingreifen**
- Befehlsliste: Step an/aus, Spur stumm/laut, Würfeln, Länge ändern.
- Die Plugins wenden die Befehle beim nächsten Block an. Achtung: Euclidier und DrumGen berechnen ihre Muster neu
  (Euclidier bei jeder Parameter-Änderung, DrumGen beim Würfeln und bei AUTO). Von Hand gesetzte Steps gingen dabei
  verloren; beide bekommen deshalb eine Liste manueller Änderungen pro Spur, die nach jeder Neuberechnung wieder
  angewendet wird (bis „Neu würfeln“ sie bewusst löscht). Beim V-Filter mit FLOW gibt es kein festes Muster zum
  Bearbeiten; dort sind nur Befehle wie FLOW an/aus und Würfeln sinnvoll.
- Pads: Ein Druck schaltet den Step im jeweiligen Sequencer, Launch 8 halten schaltet stumm, wie bei Matrix.

**Phase 3 – weitere Sequencer**
- Acid FX, Maze Sequencer, Cadenza FX, Groove Bank FX bekommen denselben Baustein.
- Je Plugin eine Art: Drum (Spuren × Steps), Mono (eine Spur mit Tonhöhe), Akkord.

**Phase 4 – Extras (offen)**
- Anzeige für Zuschauer auf dem iPad (große Lauflichter im Vollbild).
- Synchrones Umschalten: Pattern-Wechsel in allen Sequencern gleichzeitig zum nächsten Takt.
- Szenen: Zustand aller Sequencer als Schnappschuss speichern und abrufen.

## Grenzen

- **Keine echten Force-Clips:** Die Muster bleiben im Zustand der Plugins (gespeichert mit dem Projekt). Wer Clips
  will, nimmt den MIDI-Port eines Sequencers in einen Clip auf, wie beim Euclidier FX.
- **Nur im selben Gerät:** Der Speicherbereich verbindet Plugins im selben Prozess bzw. auf demselben Gerät.
- **Jeder Sequencer braucht den Baustein:** Ohne ihn erscheint er nicht in der Zentrale, läuft aber normal weiter.

## Offene Fragen

1. Reihenfolge in Phase 3: Welche Sequencer nach Euclidier, DrumGen und V-Filter zuerst?
2. Soll der Pattern-Wechsel aller Sequencer gleichzeitig (Phase 4) eher früher kommen?
