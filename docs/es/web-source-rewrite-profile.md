**Idiomas**: [English](../web-source-rewrite-profile.md) | [简体中文](../zh-CN/web-source-rewrite-profile.md) | [繁體中文](../zh-TW/web-source-rewrite-profile.md) | [日本語](../ja/web-source-rewrite-profile.md) | [한국어](../ko/web-source-rewrite-profile.md) | [Français](../fr/web-source-rewrite-profile.md) | [Deutsch](../de/web-source-rewrite-profile.md) | [Español](web-source-rewrite-profile.md) | [Italiano](../it/web-source-rewrite-profile.md) | [Русский](../ru/web-source-rewrite-profile.md) | [العربية](../ar/web-source-rewrite-profile.md)

[← Índice de documentación](README.md)

# Reescrituras primitivas de JavaScript reversibles

> Esta página resume la [guía en inglés](../web-source-rewrite-profile.md); la semántica de fallo del escritor y los detalles finos de validación permanecen allí.

`javascript-primitive-rewrite-v1` aplica una pasada elegida explícitamente a una fuente capturada e inmutable. El frontend de fuentes en C++, el análisis de enlaces, el evaluador de primitivos y el análisis de efectos toman todas las decisiones de admisión; no se ejecuta ninguna entrada ni se usa ningún entorno de ejecución o herramienta externa de JavaScript.

El perfil verifica sustituciones primitivas locales. No establece la equivalencia del programa completo, no conserva `Function.prototype.toString()` ni otras observaciones de la fuente, no recupera los nombres originales y no certifica que los archivos transformados puedan ejecutarse. Los originales capturados no cambian, y las vistas estructurales de la fuente y la recuperación legible son operaciones distintas.

## Pasadas y precondiciones

| Pasada elegida | Resultado admisible | Sintaxis candidata |
| --- | --- | --- |
| `string_recovery` | Cadena primitiva exacta | Expresión unaria, binaria o plantilla literal sin etiqueta |
| `constant_folding` | Otro primitivo admitido | Expresión unaria, binaria o plantilla literal sin etiqueta |

El original debe analizarse con el objetivo `script`, `module` o `commonjs` elegido explícitamente y conservar un inventario de lexemas completo y acotado. Un posible `eval` directo o un entorno de objeto `with` rechaza toda la pasada. Los valores desconocidos, las coerciones de objetos, las llamadas, los getters, las posibles excepciones, los efectos y las declaraciones contenidas nunca autorizan una sustitución. Las plantillas con etiqueta quedan excluidas, un comentario dentro del rango de un candidato rechaza esa sustitución y todos los demás bytes permanecen exactos.

Primero se eligen las expresiones admisibles más externas y sus descendientes se registran como `covered`; una expresión rechazada aún puede contener hijos admisibles de forma independiente, y el tipo de valor de otra pasada es `not_selected`. Las sustituciones son expresiones cerradas entre paréntesis, con escape exacto de las unidades de código UTF-16; el cero negativo sigue siendo distinguible, y NaN y los infinitos se escriben como aritmética sin búsquedas globales.

El candidato completo se vuelve a analizar. Fuera de los subárboles elegidos, los tipos de nodo, los indicadores estrictos, los atributos y los campos hijos deben coincidir con el original, y cada sustitución debe evaluarse al mismo primitivo según SameValue. Esto también detecta cambios por inserción automática de punto y coma: `foo()\n1+2;` no puede convertirse en `foo()\n(3);` solo porque ambos textos se analicen. Cualquier discrepancia rechaza todo el resultado, y la aplicación exacta de la inversa debe reproducir el SHA-256 del original antes de conservar un candidato.

Límites: 1 MiB por original, candidato e inversa, 4096 registros candidatos, 8000000 pasos de planificación, aplicación y validación, y dos resultados en caché por sesión. Un fallo de presupuesto no publica bytes candidatos ni una lista de parches parcial.

## Metadatos y exportación local

`source_rewrite_analyze` recibe un ID de fuente y una pasada explícita. `source_rewrite_records` pagina como máximo 512 registros aceptados, rechazados, cubiertos o no seleccionados, con identidades, motivos fijos, rangos, hashes de la fuente completa y cualificaciones de verificación. Los bytes de sustitución y los hashes por parche permanecen privados, y un comprobante es evidencia de evaluación local, no una firma que autentique a un productor.

`source_rewrite_export` es una operación aparte de la API de C local. Requiere el `export_receipt` exacto del análisis, que vincula el ID de fuente, el objetivo de análisis, la pasada, las identidades, los hashes de la fuente completa y la revisión de sesión, y se omite de MCP y del transporte compartido del worker. El escritor crea un directorio privado nuevo con tres archivos fijos:

- `original.js`: los bytes originales exactos, reconstruidos y verificados por hash al deshacer.
- `candidate.js`: el candidato derivado verificado.
- `receipt.json`: metadatos, cualificaciones y los rangos de bytes de la inversa.

Las escrituras son exclusivas, no siguen enlaces y están acotadas, con relectura del hash; una transacción fallida elimina solo los archivos que creó. El escritor de Windows está cualificado en Windows Server 2025 x64; consulte el [contrato de producto de Windows](../web-windows-product.md).

La CLI imprime primero los metadatos del análisis y su comprobante:

```text
neverd web rewrite <root> <source-type> <pass> [artifact-index]
neverd web rewrite-export <root> <source-type> <pass> <artifact-index> <preview-receipt> <output-dir>
neverd web bun-rewrite <binary> <module-index> <source-type> <pass>
neverd web bun-rewrite-export <binary> <module-index> <source-type> <pass> <preview-receipt> <output-dir>
```

La ruta de Bun usa el extractor de NeverD y los bytes decodificados inmutables del módulo; las directivas de source map existentes siguen siendo evidencia conservada byte a byte, y no se genera ningún mapa para el candidato.

## Perfiles relacionados

El [perfil de renombrado léxico](../web-scope-rename-profile.md) añade `scope_renaming` y deja intactas estas dos pasadas y sus comprobantes, y el [perfil de ramas booleanas](../web-boolean-branches-profile.md) selecciona operandos booleanos demostrados. Las transformaciones de sentencias y la desofuscación más amplia del flujo de control quedan fuera de estos perfiles; la [auditoría de aceptación del epic](../web-epic-acceptance.md) recoge la cobertura actual de los criterios.
