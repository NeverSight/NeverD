**Lingue**: [English](../process-plugin-sdk.md) | [简体中文](../zh-CN/process-plugin-sdk.md) | [繁體中文](../zh-TW/process-plugin-sdk.md) | [日本語](../ja/process-plugin-sdk.md) | [한국어](../ko/process-plugin-sdk.md) | [Français](../fr/process-plugin-sdk.md) | [Deutsch](../de/process-plugin-sdk.md) | [Español](../es/process-plugin-sdk.md) | [Italiano](process-plugin-sdk.md) | [Русский](../ru/process-plugin-sdk.md) | [العربية](../ar/process-plugin-sdk.md)

[← Indice della documentazione](README.md)

# SDK per plugin di processo esterni

> Questa pagina riassume la [guida in inglese](../process-plugin-sdk.md). Conserva il ciclo di vita del provider, i limiti del protocollo, le regole su risultati e artefatti, gli esempi inclusi e il comando di verifica.

I provider esterni sono programmi autonomi. L’helper Python `pluginsdk/gui/neverd_gui_plugin.py` richiede Python 3.8+ e solo la libreria standard. Il nome di manifest `neverd.gui-plugin.v1` resta per compatibilità. Il protocollo di processo non dipende da Qt né da Python incorporato, quindi qualsiasi linguaggio, compreso un eseguibile C++ compilato a parte, può implementare lo stesso framing.

## Ciclo di vita del provider

- L’host avvia l’eseguibile e l’elenco di argomenti del manifest senza passare da una shell. Ogni frame è una lunghezza di quattro byte in big-endian seguita da JSON UTF-8 annidato per al massimo 64 livelli.
- Il provider invia prima `hello`, poi l’host invia una sola invocazione `start` catturata. Avanzamento, log, query e relative risposte portano l’identità esatta dell’attività. Il provider invia quindi un solo `result` e termina. `run(handler)` gestisce questo scambio. Riserva stdout ai frame del protocollo.
- Uscita e annullamento terminano l’intero albero di processi del provider: il suo job Windows o il suo gruppo di processi POSIX. Un discendente POSIX che avvia una propria sessione o un proprio gruppo è fuori da quell’albero; se tiene ancora le pipe del provider un secondo dopo la sua uscita, l’attività fallisce.
- `Task` espone contesto, parametri validati, directory di output, avanzamento, log, query dichiarate, servizi e sottoscrizioni agli eventi. I fallimenti delle query mantengono stato strutturato e codice di errore. Le query obbligatorie devono propagare i fallimenti; le sezioni facoltative possono riportare esplicitamente un limite di copertura.

## Risultati e artefatti

I risultati contengono viste di testo, tabella o grafo e descrittori di artefatti. Gli artefatti vengono risolti nella directory di output dell’attività, usano percorsi relativi e vincolano il digest SHA-256 del file. Sono rifiutate le uscite verso la radice o verso directory sorelle, le uscite tramite collegamenti simbolici e i percorsi di ricevuta riservati, anche con Python 3.8. I candidati delle sezioni di analisi restano operazioni di scrittura esplicite dell’host secondo il contratto esistente dell’SDK; un provider non modifica mai l’input da sé.

## Esempi indipendenti

- Workbench Explorer (`pluginsdk/gui/examples/workbench-explorer`) produce report di funzioni, tabelle di istruzioni, viste CFG e artefatti esportabili. Il suo manifest di sviluppo separato mostra parametri, avanzamento in background, gestione degli errori e candidati per l’aggiunta di immagini.
- Host Observer (`pluginsdk/common/examples/host-observer`) scopre e invoca i servizi dell’host e osserva gli eventi del contesto di progetto.
- Tool Roundtrip (`pluginsdk/common/examples/tool-roundtrip`) fornisce dichiarazioni di azioni e un chiamante deterministico per il consumatore di Tools, che è fornito dai livelli Tools e CLI separati.

Ogni script prepare copia il pacchetto completo del provider e registra l’eseguibile Python esatto, così l’esempio può girare fuori dall’albero dei sorgenti senza `PYTHONPATH` né un’installazione incorporata dell’SDK. Le query di report di Workbench richiedono un progetto caricato, che forniscono il worker e gli adattatori GUI/CLI; il provider non collega il motore di analisi.

## Verifica

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
```

`NeverDProcessPluginSDK` registra la stessa suite nella build di test NPH. Eseguila con ogni interprete supportato che qualifichi. La suite esercita il framing frammentato, le identità delle attività, gli errori, servizi ed eventi, il confinamento degli artefatti e la costruzione dei report di esempio, senza caricare il motore di analisi.
