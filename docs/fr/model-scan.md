**Langues** : [English](../model-scan.md) | [简体中文](../zh-CN/model-scan.md) | [繁體中文](../zh-TW/model-scan.md) | [日本語](../ja/model-scan.md) | [한국어](../ko/model-scan.md) | [Français](model-scan.md) | [Deutsch](../de/model-scan.md) | [Español](../es/model-scan.md) | [Italiano](../it/model-scan.md) | [Русский](../ru/model-scan.md) | [العربية](../ar/model-scan.md)

[← Index de la documentation](README.md)

# Analyse de sécurité hors ligne des modèles

> Cette page résume le [guide anglais](../model-scan.md). Elle conserve les commandes, les champs du rapport, les codes de sortie, les principales limites et la reconstruction GGUF vérifiée ; les détails par format et les mesures restent dans le guide anglais.

`neverd scan --gguf` examine un fichier GGUF local ou un paquet de modèle local. Il ouvre les fichiers ordinaires en lecture seule et rapporte les preuves sous forme de JSON `neverd.model-scan.v1`. Le `neverd scan` ordinaire sélectionne l’analyse native de sûreté mémoire ; l’inspection d’un modèle exige donc ce commutateur explicite.

```sh
neverd scan --gguf ./weights.gguf
neverd scan --gguf ./model-directory -o new-report.json
neverd scan --gguf ./model.safetensors.index.json --model-offset=32 --model-limit=32
neverd scan --gguf ./weights.gguf --scale-bytes=1048576
neverd scan --gguf ./graph.onnx --model-text
neverd scan --gguf ./weights.gguf --rebuild-gguf=./verified.gguf --model-options='{"template_policy":"keep"}'
neverd scan --gguf ./candidate --baseline ./trusted-local-copy --compare-bytes=67108864
```

Un fichier peut porter n’importe quel nom dès que ses octets contiennent un en-tête GGUF. Un répertoire de paquet sélectionne ses membres de modèle et les fichiers associés reconnus ; un répertoire qui ne contient que des sous-répertoires de modèle sélectionne chaque paquet immédiat, dans l’ordre de tri. Les parties GGUF numérotées sont regroupées et vérifiées par rapport à leurs déclarations de découpage. Sélectionner un fragment Safetensors lit ce fichier et ses fichiers associés ; pour valider la correspondance complète des fragments, sélectionnez l’index ou le répertoire. La destination de `-o` doit être un nouveau fichier ; la sortie standard est la valeur par défaut.

Dans l’atelier de bureau, ouvrez **Options → Analyse → Analyse de sécurité du modèle**, sélectionnez un fichier ou un dossier, puis choisissez **Analyser**. Sélectionner une ligne de preuve affiche son JSON. Le champ facultatif de la base de référence, la pagination, l’annulation et l’export du rapport emploient la même opération de worker et la même API C que la CLI. Le champ JSON avancé accepte les mêmes options que `--model-options='{"external_data":true,"tensor_range":{"name":"graph/weights","offset":0,"length":16}}'`, et les commutateurs explicites de la CLI l’emportent sur les options intégrées.

## Lire le rapport

Les chemins relatifs au paquet sont en UTF-8 avec le séparateur `/` sur tous les hôtes. Un tenseur adossé à un fichier ONNX externe utilise le même chemin que son entrée dans `members`.

| Champ ou vue | Preuves |
| --- | --- |
| `artifacts` | Identité de la source, format, taille du fichier et détails du répertoire propres au format, dont l’ordre des octets, la version et l’alignement pour GGUF et l’empreinte de l’en-tête pour Safetensors. |
| `metadata`, `templates` | Métadonnées GGUF typées avec leurs coordonnées dans le fichier et l’empreinte de chaque valeur, ainsi que la source, la variante et la longueur du gabarit et l’empreinte de son texte décodé. Les corps de gabarit et les chaînes arbitraires sont masqués. |
| `tensors` | Artefact relatif au paquet, nom exact du tenseur, dimensions déclarées, nombre d’éléments, type de stockage, décalage absolu en octets et longueur de stockage. Une longueur null désigne une plage non vérifiée. |
| `declared_architectures`, `named_layer_tensor_counts` | Une déclaration du producteur et un regroupement déduit des composants numérotés des noms de tenseurs. |
| `graphs` | Portées explicites de graphes et de fonctions ONNX, opérateurs, noms des valeurs d’entrée et de sortie, ports et coordonnées des initialiseurs. |
| `findings`, `coverage_gaps` | Règle, catégorie, source, preuve, confiance et contexte de revue. Les lacunes s’expliquent par des membres mal formés, un stockage non pris en charge, un chemin qui sort de la racine ou un budget épuisé. |
| `file_bytes`, `bytes_read`, `tensor_payload_bytes_read` | Somme des tailles des membres ouverts du paquet, octets remis au lecteur et octets lus dans les poids. |
| `comparison` | Compteurs et résultats par tenseur pour une base de référence locale choisie explicitement, octets comparés et ignorés, et limites de compatibilité ou de budget. |

Le code de sortie **0** signifie que l’inspection demandée s’est terminée sans constat à examiner ; **2**, qu’elle s’est terminée avec un constat à examiner ; **1** couvre une couverture partielle, l’annulation, une comparaison de base de référence incompatible ou incomplète, et les erreurs d’entrée ou de commande. Lisez ensemble l’état, les constats et la couverture : un rapport statique ne prédit ni le comportement du modèle ni d’éventuelles portes dérobées apprises.

`--model-text` donne un listing pour le terminal. Cherchez des tenseurs et des opérateurs avec `{"search":"attention"}`, choisissez un graphe avec `graph_scope` et paginez avec `graph_offset` (la liste des graphes) et `offset` (les nœuds et tenseurs correspondants). L’export écrit le JSON sérialisé du backend et conserve les décalages sur 64 bits.

## Vérifications et limites

- **GGUF** couvre la version 2 petit-boutiste et la version 3 petit- ou gros-boutiste. Le lecteur valide les métadonnées typées, les tableaux imbriqués, l’unicité des noms, l’alignement, les dimensions des tenseurs, les longueurs de stockage et les plages qui se chevauchent ou sont tronquées, et signale le remplissage et les données finales avec des coordonnées distinctes. Le budget par défaut des octets non référencés est de 4 Mio par requête ; `--gap-bytes` l’ajuste.
- **L’inspection facultative de la quantification** lit des blocs Q4_0 et Q8_0 complets dans les plages vérifiées, jusqu’à `--scale-bytes`, et note les codes quantifiés qui varient sous une échelle nulle. Le budget par défaut est nul.
- **Les gabarits associés** comprennent `chat_template.jinja`, `chat_template.json` et `tokenizer_config.json`. C’est une revue syntaxique bornée : le scanner n’invoque jamais de moteur de rendu ni de runtime de modèle.
- **Safetensors** valide les bornes de l’en-tête, les clés dupliquées, les formes, les tailles de dtype, la couverture contiguë et la correspondance des fragments, et signale les configurations qui déclarent des chargeurs personnalisés ou demandent du code distant. Les références et les noms de fichier sont traités comme des données.
- **ONNX** lit les champs protobuf des graphes, nœuds, ports, initialiseurs et fonctions, et saute les poids délimités par leur longueur. Avec `--onnx-external-data`, le lecteur valide chaque fichier local, le décalage, la longueur et la forme empaquetée avant de rendre la plage disponible ; le simple inventaire ne lit aucun octet de poids externe.
- **La comparaison à une base de référence** associe par défaut les noms de tenseurs exacts et accepte une correspondance biunivoque fournie par l’analyste et liée aux deux instantanés. Les tenseurs flottants rapportent le nombre de paires finies et la plus grande différence absolue finie ; les tenseurs quantifiés sont comparés sur les octets sérialisés. Chaque octet de chaque côté est compté une seule fois dans le budget de poids par défaut de 64 Mio, et les tenseurs entiers qui n’y tiennent pas sont ignorés.
- **La comptabilité des ressources** comprend un budget de métadonnées de 64 Mio par requête, une limite de 16 Mio pour l’en-tête JSON, 1 Mio pour un gabarit, une profondeur maximale de 64 et 4 Mio pour le rapport sérialisé. La taille de page par défaut est de 32 et le maximum de 512 ; `--model-offset` et `--model-limit` paginent les vues des tenseurs, des métadonnées GGUF et des nœuds ONNX.

Pour examiner un tenseur renommé, indiquez les deux valeurs `snapshot_id` actuelles dans les options suivantes.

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

Un point de contrôle ZIP est d’abord validé, et seuls les membres pickle admis sont décodés, sous les contrôles de taille, de travail, de taux d’expansion et de CRC. Les instructions pickle, les références globales et les références de tampons externes portent des coordonnées d’opcode et d’octet. La vue des dépendances consigne les références aux chargeurs, les références distantes et les exigences déclarées ; une signature sans résultat de vérification est étiquetée `present-unverified`.

## Reconstruction GGUF vérifiée

Sélectionnez un fichier GGUF autonome et choisissez **Reconstruire le GGUF…**, ou passez `--rebuild-gguf=NEWFILE` avec `--gguf`. Le champ JSON obligatoire `template_policy` vaut `keep`, `remove` ou `replace`. La suppression et le remplacement visent par défaut le champ intégré existant `tokenizer.chat_template` ; `template_key` sélectionne une variante nommée, et le remplacement utilise exactement le `template_text` UTF-8 fourni par l’appelant.

La reconstruction écrit en flux chaque tenseur compris dans des plages vérifiées et alignées, écarte le stockage non référencé une fois vérifié et écrit un remplissage de zéros. Une seconde analyse contrôle les métadonnées, les noms de tenseurs, les dimensions, les types, les décalages et l’empreinte de chaque charge utile. La publication exige un nouveau chemin sur un système de fichiers qui gère les liens physiques, et l’entrée comme la sortie sont limitées à 64 Gio. Une entrée fragmentée, un stockage non pris en charge, une modification, une annulation, un échec de vérification ou un audit trop volumineux empêchent la publication.

Les points d’entrée C sont `neverd_model_scan_json_v1` et `neverd_model_rebuild_gguf_json_v1` ; tous deux renvoient un rapport UTF-8 dont l’appelant est propriétaire, libéré avec `neverd_free_string`. Les opérations du worker sont `model_scan` et `model_rebuild_gguf`.

Les contrats de format sont maintenus dans la [spécification GGUF](https://github.com/ggml-org/ggml/blob/master/docs/gguf.md), les [définitions de stockage GGML](https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/constants.py), la [spécification Safetensors](https://github.com/safetensors/safetensors) et le [schéma de transport ONNX](https://github.com/onnx/onnx/blob/main/onnx/onnx.proto3).
