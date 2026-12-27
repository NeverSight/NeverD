**Lingue**: [English](../lua-recovery.md) | [简体中文](../zh-CN/lua-recovery.md) | [繁體中文](../zh-TW/lua-recovery.md) | [日本語](../ja/lua-recovery.md) | [한국어](../ko/lua-recovery.md) | [Français](../fr/lua-recovery.md) | [Deutsch](../de/lua-recovery.md) | [Español](../es/lua-recovery.md) | [Italiano](lua-recovery.md) | [Русский](../ru/lua-recovery.md) | [العربية](../ar/lua-recovery.md)

[← Indice della documentazione](README.md)

# Recupero del sorgente Lua

Trascina il file nell’[ambiente di lavoro](gui.md) per confrontare il sorgente con le istruzioni originali.

> Questa pagina riassume la [guida in inglese](../lua-recovery.md). Mantiene i comandi, la tabella di versioni e profili, gli stati del risultato, i limiti di sicurezza e i comandi di verifica; i dettagli di layout ed emissione di ogni versione restano nella guida in inglese.

Esegui `neverd lua` oppure scegli **Palette dei comandi → Ricostruisci sorgente Lua…**. Entrambi usano lo stesso lettore C++ offline, e l’ambiente desktop invia la richiesta al proprio worker di analisi. Scegli **Luau ufficiale** per un artefatto di un compilatore standard, oppure **Luau ufficiale 0.659** per richiedere le versioni di bytecode e di tipi di quella release. Il bytecode Luau non ha una firma identificativa: un nome di file da solo non basta quindi a stabilire la codifica degli opcode.

```sh
neverd lua sample.luac
neverd lua sample.luac --json -o inventory.json
neverd lua sample.luac --prototype=1 -o function.lua
neverd lua game.luauc --profile=luau-0.659
```

La vista sorgente predefinita seleziona il prototipo di ingresso. Il report JSON elenca gli ID dei prototipi (numerati da zero), il codice, la diagnostica e i dati di navigazione. Nell’ambiente desktop seleziona un prototipo e una riga di bytecode per saltare alla riga di sorgente corrispondente; **Evidenze** mostra l’header, i metadati di debug e lo SHA-256 dell’input. Copia ed esportazione del sorgente riguardano il prototipo selezionato, l’esportazione del report include tutti i prototipi e le esportazioni su file creano sempre un file nuovo. Ctrl+C nella CLI e **Annulla** nella finestra di dialogo richiedono l’arresto; chiudere la finestra libera il suo worker.

## Copertura per versione

| Input o profilo scelto | Identificazione | Convalidato con |
| --- | --- | --- |
| UTF-8 `.lua`, `.luau` | Estensione e controllo del testo | Estrazione, copia/esportazione e parità tra CLI e GUI |
| PUC Lua 1.0, 1.1, 2.1, 2.2 | Input sorgente; queste release sono precedenti al compilatore binario esterno | Estrazione UTF-8 |
| PUC Lua 2.4 | Firma e versione su disco 0x23 | 2.4, compreso un generatore originale a 32 bit |
| PUC Lua 2.5 e 3.0 | Versione su disco condivisa 0x25 | 2.5 e 3.0 |
| PUC Lua 3.1 e 3.2 | Versioni su disco distinte 0x31 e 0x32 | 3.1 e 3.2.2 |
| PUC Lua 4.0 | Firma, versione 0x40 e sonda numerica | 4.0.1 |
| PUC Lua 5.0 | Firma, versione 0x50, layout delle istruzioni e sonda numerica | 5.0.3 |
| PUC Lua 5.1 | Firma, versione 0x51, header ABI | 5.1.5 |
| PUC Lua 5.2 | Firma, versione 0x52, header ABI e coda | 5.2.4 |
| PUC Lua 5.3 | Firma, versione 0x53 e sonde numeriche | 5.3.6 |
| PUC Lua 5.4 | Firma, versione 0x54 e sonde numeriche | 5.4.8 |
| PUC Lua 5.5 | Firma, versione 0x55 e quattro sonde di rappresentazione | 5.5.0 |
| LuaJIT 1.0 e 1.1 | Profili di runtime espliciti e header Lua 5.1 condiviso | 1.0.3 e 1.1.8 |
| LuaJIT 2.0 | ESC-LJ, dump v1 | Revisione `d7b8df8edd962bd5acb800c86be5ad88d407bd37` |
| LuaJIT 2.1 | ESC-LJ, dump v2 e flag di compatibilità | Entrambi i layout dei frame del dump alla revisione `3bfb8fa4ab970b36d42d108ead04e92341c49998` |
| Luau ufficiale 0.659 | Profilo esplicito, bytecode 6, versione dei tipi 3 | Compilatore `f8a1e0129dce62c8c07ed5828781438e74452671`, `-O0`, inclusi i metadati dei tipi di `-t1` |
| Luau ufficiale | Profilo esplicito, versioni serializzate da 1 a 14, versioni dei tipi da 1 a 3 se presenti | Output del compilatore del progetto per ogni versione serializzata e per le tre codifiche dei tipi |
| Altre revisioni, codifiche o incorporamenti | Conserva le evidenze di versione e profilo disponibili; i layout non supportati si fermano al loro confine | Non convalidato |

- Scegli `luajit-1.0` per un generatore LuaJIT 1.0 noto: il suo header alpha di Lua 5.1 coincide con la firma di file successiva, ma il layout dei prototipi è diverso. Il profilo `luajit-1.1` registra un runtime indicato da chi chiama per il formato 5.1 stabile. Il rilevamento automatico riporta la famiglia di formato serializzato e prova l’ordine dei record alpha quando il layout stabile fallisce; i due tentativi condividono il budget del job.
- Le fixture PUC usano `int` C a 32 bit, numeri binary64 e parole di istruzione little-endian. Il lettore segue l’ordine dei byte dell’header e il `size_t` serializzato di 4 o 8 byte; un `lua_Number` intero, i numeri di formato del chunk non standard e altre rappresentazioni numeriche producono l’esito «non supportato».
- La revisione del generatore e la configurazione GC64 di un dump LuaJIT non si ricavano dai suoi byte. Il profilo Luau copre i formati serializzati stabili dai tag upstream fino alla 0.748; il bytecode di classe sperimentale 100 e gli encoder di opcode personalizzati richiedono un layout proprio.

## Leggere il risultato

- `language-recovery-v1` registra lo SHA-256 dell’input, il profilo scelto, le evidenze dell’header, il prototipo radice e l’inventario delle funzioni. Gli offset delle istruzioni sono offset di byte nel file, i PC contano parole serializzate e i numeri di riga del sorgente partono da uno. I nomi di debug e i numeri di riga originali restano separati dai nomi generati di registri e upvalue.
- Il risultato complessivo e ogni funzione hanno uno stato esplicito. Il testo semplice produce `extracted_source`, un corpo espresso per intero produce `reconstructed_source`. Un’istruzione non risolta, una finestra di risultati aperta, una durata di cattura o un salto non risolti producono `partial_reconstruction` e una diagnostica per quel prototipo, mentre le funzioni sorelle completate e le evidenze del bytecode restano consultabili.
- Record malformati, profili sconosciuti, errori di I/O, esaurimento del budget e annullamento hanno esiti distinti. La CLI termina con codice diverso da zero quando il recupero è incompleto e può comunque esportare le evidenze con `--json`.
- I parser leggono byte immutabili senza invocare un loader Lua, una VM o un plugin. Una richiesta ammette al massimo 512 KiB di input, 8.192 parole di istruzione e 32.768 elementi di inventario e decodifica; espansione del testo e annidamento hanno limiti indipendenti. Dai dati privi di informazioni di debug non si ricava né un identificatore originale né la versione del generatore.

## Verifica

- I sorgenti propri e il manifest del compilatore in `unittests/lua/fixtures` coprono artefatti con e senza informazioni di debug, flusso di controllo, vararg, sottotipi interi, ordine dei metamethod e finalizzazione. Lo script di qualifica comportamentale compila gli input propri, verifica gli hash dei byte registrati ed esegue il **testo sorgente** originale e quello recuperato con l’interprete corrispondente. Il bytecode inviato non viene mai eseguito.
- Il manifest delle release registra compilatore, flag, hash dell’input e osservazioni indipendenti delle istruzioni. Per riprodurre una voce esegui `python3 unittests/lua/qualify_releases.py ID --cli PATH --compiler PATH --runtime PATH`.
- `unittests/lua/LuaRecoveryTests.cpp` copre operandi danneggiati, parole ausiliarie mancanti, ogni prefisso troncato di chunk rappresentativi e l’annullamento. `tools/neverd-gui/tests/LuaRecoveryDialogTests.cpp` confronta le esportazioni reali di CLI e desktop.

```sh
python3 scripts/build.py build-release --target NeverDLuaRecoveryTests neverd-gui-lua-tests --parallel 4
ctest --test-dir build-release -R 'LuaRecovery' --output-on-failure
python3 unittests/lua/qualify.py --tools /path/to/fixture-toolchains --neverd build-release/bin/neverd
```

Tra i riferimenti al formato serializzato ci sono le [release di PUC Lua](https://www.lua.org/versions.html), le [definizioni del dump di LuaJIT](https://github.com/LuaJIT/LuaJIT/blob/3bfb8fa4ab970b36d42d108ead04e92341c49998/src/lj_bcdump.h) e le [definizioni del bytecode di Luau 0.659](https://github.com/luau-lang/luau/blob/f8a1e0129dce62c8c07ed5828781438e74452671/Common/include/Luau/Bytecode.h).
