**Idiomas**: [English](../model-scan.md) | [简体中文](../zh-CN/model-scan.md) | [繁體中文](../zh-TW/model-scan.md) | [日本語](../ja/model-scan.md) | [한국어](../ko/model-scan.md) | [Français](../fr/model-scan.md) | [Deutsch](../de/model-scan.md) | [Español](model-scan.md) | [Italiano](../it/model-scan.md) | [Русский](../ru/model-scan.md) | [العربية](../ar/model-scan.md)

[← Índice de documentación](README.md)

# Análisis de seguridad de modelos sin conexión

> Esta página resume la [guía en inglés](../model-scan.md). Conserva los comandos, los campos del informe, los códigos de salida, los límites principales y la reconstrucción GGUF verificada; los detalles por formato y las mediciones quedan en la guía en inglés.

`neverd scan --gguf` inspecciona un archivo GGUF local o un paquete de modelo local. Abre los archivos regulares en modo de solo lectura e informa de las evidencias como JSON `neverd.model-scan.v1`. El `neverd scan` ordinario selecciona el análisis nativo de seguridad de memoria, por lo que la inspección de modelos exige este interruptor explícito.

```sh
neverd scan --gguf ./weights.gguf
neverd scan --gguf ./model-directory -o new-report.json
neverd scan --gguf ./model.safetensors.index.json --model-offset=32 --model-limit=32
neverd scan --gguf ./weights.gguf --scale-bytes=1048576
neverd scan --gguf ./graph.onnx --model-text
neverd scan --gguf ./weights.gguf --rebuild-gguf=./verified.gguf --model-options='{"template_policy":"keep"}'
neverd scan --gguf ./candidate --baseline ./trusted-local-copy --compare-bytes=67108864
```

Un archivo puede tener cualquier nombre si sus bytes contienen una cabecera GGUF. Un directorio de paquete selecciona sus miembros de modelo y los archivos adjuntos reconocidos; un directorio que solo contiene subdirectorios de modelo selecciona cada paquete inmediato en orden alfabético. Las partes GGUF numeradas se agrupan y se comprueban con sus declaraciones de división. Al seleccionar un fragmento de Safetensors se lee ese archivo y sus archivos adjuntos; para validar la correspondencia completa de los fragmentos, seleccione el índice o el directorio. El destino de `-o` debe ser un archivo nuevo, y la salida estándar es el valor predeterminado.

En el banco de trabajo de escritorio, abra **Opciones → Análisis → Análisis de seguridad del modelo**, seleccione un archivo o una carpeta y elija **Analizar**. Al seleccionar una fila de evidencia se muestra su JSON. El campo opcional de la línea base, la paginación, la cancelación y la exportación del informe usan la misma operación del worker y la misma API C que la CLI. El campo JSON avanzado acepta las mismas opciones que `--model-options='{"external_data":true,"tensor_range":{"name":"graph/weights","offset":0,"length":16}}'`, y los interruptores explícitos de la CLI prevalecen sobre las opciones incrustadas.

## Cómo leer el informe

Las rutas relativas al paquete usan UTF-8 y el separador `/` en cualquier host. Un tensor respaldado por un archivo ONNX externo usa la misma ruta que su entrada en `members`.

| Campo o vista | Evidencia |
| --- | --- |
| `artifacts` | Identidad de la fuente, formato, tamaño del archivo y detalles del directorio propios del formato; en GGUF incluyen el orden de bytes, la versión y la alineación, y en Safetensors el hash de la cabecera. |
| `metadata`, `templates` | Metadatos GGUF tipados con sus coordenadas en el archivo y el resumen de cada valor, además del origen, la variante y la longitud de la plantilla y el hash de su texto decodificado. Los cuerpos de plantilla y las cadenas arbitrarias se ocultan. |
| `tensors` | Artefacto relativo al paquete, nombre exacto del tensor, dimensiones declaradas, número de elementos, tipo de almacenamiento, desplazamiento absoluto en bytes y longitud de almacenamiento. Una longitud null indica un rango sin verificar. |
| `declared_architectures`, `named_layer_tensor_counts` | Una declaración del generador y una agrupación deducida de los componentes numerados de los nombres de tensor. |
| `graphs` | Ámbitos explícitos de grafos y funciones ONNX, operadores, nombres de los valores de entrada y salida, puertos y coordenadas de los inicializadores. |
| `findings`, `coverage_gaps` | Regla, categoría, origen, evidencia, confianza y contexto de revisión. Los motivos de los huecos de cobertura incluyen miembros mal formados, almacenamiento no admitido, una ruta que escapa de la raíz y presupuesto agotado. |
| `file_bytes`, `bytes_read`, `tensor_payload_bytes_read` | Suma de los tamaños de los miembros abiertos del paquete, bytes entregados al lector y bytes leídos de los pesos. |
| `comparison` | Contadores y resultados por tensor para una línea base local elegida de forma explícita, bytes comparados y omitidos, y límites de compatibilidad o de presupuesto. |

El código de salida **0** significa que la inspección solicitada terminó sin hallazgos que revisar; **2**, que terminó con un hallazgo que revisar; **1** abarca cobertura parcial, cancelación, comparaciones con la línea base incompatibles o incompletas y errores de entrada o de comando. Interprete juntos el estado, los hallazgos y la cobertura: un informe estático no predice el comportamiento del modelo ni puertas traseras aprendidas.

`--model-text` da un listado para el terminal. Busque tensores y operadores con `{"search":"attention"}`, elija un grafo con `graph_scope` y pagine con `graph_offset` (la lista de grafos) y `offset` (los nodos y tensores coincidentes). La exportación escribe el JSON serializado por el backend y conserva los desplazamientos de 64 bits.

## Comprobaciones y límites

- **GGUF** admite la versión 2 little-endian y la versión 3 little- o big-endian. El lector valida metadatos tipados, arrays anidados, unicidad de nombres, alineación, dimensiones de tensores, longitudes de almacenamiento y rangos solapados o truncados, e informa del relleno y de los datos finales con coordenadas propias. El presupuesto predeterminado de bytes sin referencia es de 4 MiB por solicitud; `--gap-bytes` lo ajusta.
- **La inspección opcional de cuantización** lee bloques completos Q4_0 y Q8_0 de rangos verificados hasta `--scale-bytes` y registra los códigos cuantizados que varían con escala cero. El presupuesto predeterminado es cero.
- **Las plantillas adjuntas** incluyen `chat_template.jinja`, `chat_template.json` y `tokenizer_config.json`. Es una revisión sintáctica acotada; el escáner nunca invoca un renderizador ni un runtime de modelos.
- **Safetensors** valida los límites de la cabecera, las claves duplicadas, las formas, los tamaños de dtype, la cobertura contigua y la correspondencia de fragmentos, e informa de las configuraciones que declaran cargadores personalizados o solicitan código remoto. Las referencias y los nombres de archivo se tratan como datos.
- **ONNX** lee los campos protobuf de grafos, nodos, puertos, inicializadores y funciones, y omite los pesos delimitados por longitud. Con `--onnx-external-data`, el lector valida cada archivo local, el desplazamiento, la longitud y la forma empaquetada antes de poner el rango a disposición; el simple inventario no lee ni un byte de pesos externos.
- **La comparación con la línea base** empareja de forma predeterminada por nombres de tensor exactos y acepta una correspondencia uno a uno del analista, ligada a ambas instantáneas. Los tensores de coma flotante informan del número de pares finitos y de la mayor diferencia absoluta finita; los tensores cuantizados se comparan por los bytes serializados. Cada byte de cada lado se contabiliza una sola vez en el presupuesto de pesos predeterminado de 64 MiB, y los tensores completos que no caben se omiten.
- **La contabilidad de recursos** incluye un presupuesto de metadatos de 64 MiB por solicitud, 16 MiB para la cabecera JSON, 1 MiB para una plantilla, un límite de profundidad de 64 y 4 MiB para el informe serializado. El tamaño de página predeterminado es 32 y el máximo 512; `--model-offset` y `--model-limit` paginan las vistas de tensores, metadatos GGUF y nodos ONNX.

Para revisar un tensor renombrado, sustituya los dos valores actuales de `snapshot_id` en las opciones siguientes.

```json
{
  "tensor_mapping": {
    "candidate_snapshot": "<candidate snapshot>",
    "baseline_snapshot": "<baseline snapshot>",
    "names": {"layer.new_name": "layer.old_name"}
  },
  "sample_bytes_per_tensor": 4096,
  "absolute_tolerance": 0.00001,
  "relative_tolerance": 0.0001
}
```

Un punto de control ZIP se valida primero, y solo se decodifican los miembros pickle admitidos, con comprobaciones de tamaño, trabajo, relación de expansión y CRC. Las instrucciones pickle, las referencias globales y las referencias a búferes externos llevan coordenadas de opcode y de byte. La vista de dependencias registra las referencias a cargadores, las referencias remotas y los requisitos declarados; una firma sin resultado de verificación se etiqueta como `present-unverified`.

## Reconstrucción GGUF verificada

Seleccione un archivo GGUF independiente y elija **Reconstruir GGUF…**, o pase `--rebuild-gguf=NEWFILE` junto con `--gguf`. El campo JSON obligatorio `template_policy` es `keep`, `remove` o `replace`. Eliminar y reemplazar actúan por defecto sobre el campo incrustado existente `tokenizer.chat_template`; `template_key` permite elegir una variante con nombre, y el reemplazo usa exactamente el texto UTF-8 `template_text` que aporta quien llama.

La reconstrucción transmite cada tensor reconocido a rangos comprobados y alineados, descarta el almacenamiento sin referencia ya verificado y escribe relleno de ceros. Una segunda lectura comprueba metadatos, nombres de tensores, dimensiones, tipos, desplazamientos y el resumen de cada carga útil. La publicación exige una ruta nueva en un sistema de archivos con soporte de enlaces físicos, y la entrada y la salida tienen un límite de 64 GiB cada una. Una entrada dividida, un almacenamiento no admitido, una mutación, una cancelación, una verificación fallida o una auditoría demasiado grande impiden la publicación.

Los puntos de entrada C son `neverd_model_scan_json_v1` y `neverd_model_rebuild_gguf_json_v1`; ambos devuelven un informe UTF-8 cuya propiedad es de quien llama y que se libera con `neverd_free_string`. Las operaciones del worker son `model_scan` y `model_rebuild_gguf`.

Los contratos de formato se mantienen en la [especificación GGUF](https://github.com/ggml-org/ggml/blob/master/docs/gguf.md), las [definiciones de almacenamiento de GGML](https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/constants.py), la [especificación de Safetensors](https://github.com/safetensors/safetensors) y el [esquema de transmisión de ONNX](https://github.com/onnx/onnx/blob/main/onnx/onnx.proto3).
