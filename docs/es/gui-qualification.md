**Idiomas**: [English](../gui-qualification.md) | [简体中文](../zh-CN/gui-qualification.md) | [繁體中文](../zh-TW/gui-qualification.md) | [日本語](../ja/gui-qualification.md) | [한국어](../ko/gui-qualification.md) | [Français](../fr/gui-qualification.md) | [Deutsch](../de/gui-qualification.md) | [Español](gui-qualification.md) | [Italiano](../it/gui-qualification.md) | [Русский](../ru/gui-qualification.md) | [العربية](../ar/gui-qualification.md)

[← Índice de documentación](README.md)

# Validación del escritorio

> Esta página resume el [registro en inglés](../gui-qualification.md). Conserva lo entregado, la validación más reciente en Linux y el trabajo de aceptación pendiente; los resultados históricos de macOS y Qt Quick permanecen en el registro en inglés.

Esta página recoge la primera implementación ejecutable para el issue #108. No afirma que todos los criterios de publicación P0–P4 estén cumplidos, y sus resultados históricos no dicen nada sobre la base actual de Qt 6.12.

## Entregado y ejercitado en local

- Una aplicación Qt Widgets opcional, un worker con ABI de C independiente de Qt y una CLI que se compila por separado. El ejecutable de la GUI no depende del motor ni de LLVM.
- El escritorio de desensamblador clásico desde el primer arranque: lista de funciones, desensamblado lineal y grafo, pseudocódigo e IR, hexadecimal, importaciones, exportaciones, nombres, cadenas, segmentos, marcadores, referencias cruzadas, salida con línea de comandos, banda de navegación y barra de estado, con los atajos predeterminados clásicos, los colores Dark+ y Light+ de Visual Studio Code e iconos SVG, en su mayoría Codicons (CC BY 4.0), de un color por tipo de comando.
- Bases de datos de proyecto `.nddb` que contienen la entrada, el estado auxiliar y el estado del banco de trabajo, escritas de forma transaccional con compresión paralela de bloques.
- Anotaciones y cambios de nombre atómicos, un historial de deshacer y rehacer ligado a la entrada, un diario de recuperación, un bloqueo de escritura compartido por la CLI y el worker, y Guardar, Descartar o Cancelar en los cambios de sesión.
- Contribuciones de consulta declarativas de solo lectura, MCP sin interfaz, conexión al proyecto de GUI activo habilitada de forma explícita y conexiones manuales stdio y Streamable HTTP con historial acotado y cancelación.
- Los 11 idiomas incluidos: 469 claves de origen traducidas, comprobaciones de marcadores de posición y saltos de línea, inglés como valor predeterminado en el primer arranque, cambio en caliente y comprobaciones del árabe de derecha a izquierda.

## Validación más reciente: Linux, 2026-10-06

La configuración con motor fixture que usa el flujo de trabajo de la GUI de escritorio superó **14/14 pruebas CTest** en Ubuntu 26.04 x86-64 con Qt 6.8.3. Cubren el despacho de consultas, el plegado de bibliotecas, las pruebas unitarias del banco de trabajo, las pruebas del controlador, una sonda de widgets dentro de la aplicación de 25 etapas (abrir, diálogo de salto, historial, grafo, pseudocódigo, hexadecimal, acoplamiento, restauración del escritorio, cambio de idioma en caliente y aviso de cambios sin guardar), pruebas de humo, idiomas, MCP y worker. La misma sonda superó las 25 etapas con el motor real sobre la muestra `ls` de 11 MB.

Las ejecuciones anteriores en macOS con el banco de trabajo Qt Quick y con las compilaciones Widgets de Qt 6.11.1 y 6.8.3 (20 y 22 pruebas CTest, sin fallos ni omisiones) son históricas.

## Trabajo de aceptación pendiente

| Área | Validación o capacidad pendiente |
| --- | --- |
| Rendimiento P0 | Mediciones de latencia de extremo a extremo en producción, memoria de todo el árbol de procesos, primera vista útil y carga concurrente en hardware de referencia; confirmar los objetivos de fotogramas. |
| Correspondencias P2 | Procedencia completa de los colaboradores y correspondencias de código fuente de C, HighIR, LLVM y VM; los anclajes Low y Med actuales son precisos, pero parciales. |
| Paneles independientes P2 | Varias instancias y grupos de sincronización definidos por el usuario. |
| Extensiones P3 | Menús y paneles declarativos enriquecidos, y preferencias persistentes para los manifiestos importados. |
| Compilaciones de plataforma P4 | Empaquetado y validación nativos en Linux y Windows registrados a partir de ejecuciones reales; el flujo de trabajo del contrato de Qt para tres plataformas ya existe. |
| Accesibilidad y entrada P4 | Lectores de pantalla nativos, composición con IME CJK, copia con direcciones de escritura mixtas, pruebas con DPI mixto y varios monitores, y cualificación en Linux con X11 y Wayland. |
| Publicación P4 | Firma o notarización, instaladores por plataforma, distribución del código fuente correspondiente y artefactos de publicación. |

Mantenga abierto el issue #108 hasta que se verifiquen los elementos de aceptación pendientes o los mantenedores revisen su alcance de forma explícita. Ya hay una GUI de macOS operativa, pero la portabilidad del código fuente y las comprobaciones fuera de pantalla no bastan para establecer que la publicación esté lista en cada plataforma de destino.
