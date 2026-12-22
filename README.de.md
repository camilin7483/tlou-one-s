# The Last of Us Part I auf Xbox One S

🇬🇧 [English Version](README.md)

**Stand am 22. Dezember 2026** · Auf der Xbox One S dreht sich der Anhänger auf dem Ladebildschirm. Hauptmenü und spielbare Szenen sind noch unbestätigt.

### Demo

![Anhänger nach 184 Sekunden](docs/pendant.png)
![Anhänger nach 663 Sekunden](docs/last-frame.png)

## Ergebnisse

Die Version .81 erreichte alle sechs Messpunkte der Initialisierung. Nach 713,469 Sekunden waren 20 152 Bildausgaben erfasst. Der Spitzenwert lag bei 4 418 von 5 120 MiB. Die 71 Messpunkte zeigten weder einen Speicherfehler noch einen gemeldeten Fehler der Arbeitsthreads. Die Tonspur blieb in den beobachteten Zeitfenstern stumm. Für .82 liegt eine Startbestätigung vor.

![Speicherbelegung und Anzahl der Bildausgaben](docs/loading.svg)
![Hardwaretest der Konsole](docs/probe.png)

## Nächste Schritte

Den ersten offenen Auftrag nach INIT-6 zuordnen, den Ton am Gerät prüfen und das Menü mit dem Controller bedienen. Erst eine spielbare Szene erlaubt Aussagen zur Bildrate im Spiel. Die [Messwerte](docs/run-81.csv) lassen sich mit `python3 tools/plot.py` prüfen.

## Mitwirken

Siehe [Hinweise zu Testberichten](CONTRIBUTING.md).

## Sicherheit

Siehe [Sicherheit und Datenschutz](SECURITY.md).

## Lizenz

Die [Nutzungsbedingungen](LICENSE) unterscheiden eigene Inhalte und Rechte Dritter.

## Autor

[camilin7483](https://github.com/camilin7483)
