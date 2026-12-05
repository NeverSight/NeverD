**Langues** : [English](../web-source-rewrite-profile.md) | [简体中文](../zh-CN/web-source-rewrite-profile.md) | [繁體中文](../zh-TW/web-source-rewrite-profile.md) | [日本語](../ja/web-source-rewrite-profile.md) | [한국어](../ko/web-source-rewrite-profile.md) | [Français](web-source-rewrite-profile.md) | [Deutsch](../de/web-source-rewrite-profile.md) | [Español](../es/web-source-rewrite-profile.md) | [Italiano](../it/web-source-rewrite-profile.md) | [Русский](../ru/web-source-rewrite-profile.md) | [العربية](../ar/web-source-rewrite-profile.md)

[← Index de la documentation](README.md)

# Réécritures primitives JavaScript réversibles

> Cette page résume le [guide en anglais](../web-source-rewrite-profile.md) ; la sémantique d’échec de l’écriture et les détails fins de la validation restent dans le guide en anglais.

`javascript-primitive-rewrite-v1` applique une passe explicitement choisie à une source capturée immuable. Le frontal source C++, l’analyse des liaisons, l’évaluateur de primitives et l’analyse des effets prennent toutes les décisions d’admission ; aucune entrée n’est exécutée et aucun environnement d’exécution ni outil JavaScript externe n’est utilisé.

Le profil vérifie des substitutions primitives locales. Il n’établit pas l’équivalence du programme entier, ne préserve pas `Function.prototype.toString()` ni les autres observations de la source, ne restaure pas les noms d’origine et ne certifie pas que les fichiers transformés peuvent être exécutés. Les originaux capturés restent inchangés, et les vues structurelles de la source ainsi que la restauration lisible sont des opérations distinctes.

## Passes et préconditions

| Passe choisie | Résultat admissible | Syntaxe candidate |
| --- | --- | --- |
| `string_recovery` | Chaîne primitive exacte | Expression unaire, binaire ou littéral de gabarit sans étiquette |
| `constant_folding` | Autre primitive prise en charge | Expression unaire, binaire ou littéral de gabarit sans étiquette |

L’original doit pouvoir être analysé selon le but `script`, `module` ou `commonjs` choisi explicitement et conserver un inventaire de lexèmes complet et borné. Un `eval` direct possible ou un environnement d’objet `with` refuse toute la passe. Les valeurs inconnues, les coercitions d’objet, les appels, les getters, les exceptions possibles, les effets et les déclarations contenues n’autorisent jamais un remplacement. Les gabarits étiquetés sont exclus, un commentaire dans la plage d’un candidat fait refuser ce remplacement, et tous les autres octets restent exacts.

Les expressions admissibles les plus externes sont choisies en premier et leurs descendantes consignées comme `covered` ; une expression refusée peut encore contenir des enfants admissibles, et le genre de valeur d’une autre passe est `not_selected`. Les remplacements sont des expressions closes entre parenthèses, avec un échappement exact des unités de code UTF-16 ; le zéro négatif reste distinct, et NaN et les infinis s’écrivent en arithmétique sans recherche globale.

Le candidat complet est analysé à nouveau. En dehors des sous-arbres choisis, les genres de nœuds, les indicateurs stricts, les attributs et les champs enfants doivent correspondre à l’original, et chaque remplacement doit s’évaluer à la même primitive selon SameValue. Cela détecte aussi les changements d’insertion automatique de point-virgule : `foo()\n1+2;` ne peut pas devenir `foo()\n(3);` simplement parce que les deux textes s’analysent. Toute divergence fait refuser tout le résultat, et l’application exacte de l’inverse doit reproduire le SHA-256 de l’original avant qu’un candidat soit conservé.

Limites : 1 Mio par original, candidat et inverse, 4096 enregistrements candidats, 8000000 étapes de planification, d’application et de validation, et deux résultats en cache par session. Un dépassement de budget ne publie ni octets candidats ni liste de correctifs partielle.

## Métadonnées et export local

`source_rewrite_analyze` prend un identifiant de source et une passe explicite. `source_rewrite_records` pagine au plus 512 enregistrements acceptés, refusés, couverts ou non sélectionnés, avec identités, raisons fixes, plages, empreintes de la source entière et qualifications de vérification. Les octets de remplacement et les empreintes par correctif restent privés, et un justificatif est une preuve d’évaluation locale, pas une signature authentifiant un producteur.

`source_rewrite_export` est une opération distincte de l’API C locale. Elle exige l’`export_receipt` exact issu de l’analyse, qui lie l’identifiant de source, le but d’analyse, la passe, les identités, les empreintes de la source entière et la révision de session, et elle est absente de MCP et du transport worker partagé. L’écrivain crée un nouveau répertoire privé contenant trois fichiers fixes :

- `original.js` : les octets d’origine exacts, reconstruits et vérifiés par empreinte lors de l’annulation.
- `candidate.js` : le candidat dérivé vérifié.
- `receipt.json` : métadonnées, qualifications et plages d’octets de l’inverse.

Les écritures sont exclusives, sans suivi de liens et bornées, avec relecture de l’empreinte, et une transaction échouée ne supprime que les fichiers qu’elle a créés. L’écrivain Windows est qualifié sur Windows Server 2025 x64 ; voir le [contrat produit Windows](../web-windows-product.md).

La CLI affiche d’abord les métadonnées d’analyse et leur justificatif :

```text
neverd web rewrite <root> <source-type> <pass> [artifact-index]
neverd web rewrite-export <root> <source-type> <pass> <artifact-index> <preview-receipt> <output-dir>
neverd web bun-rewrite <binary> <module-index> <source-type> <pass>
neverd web bun-rewrite-export <binary> <module-index> <source-type> <pass> <preview-receipt> <output-dir>
```

La voie Bun utilise l’extracteur de NeverD et les octets décodés immuables du module ; les directives de source map existantes restent une preuve conservée octet pour octet, et aucune carte n’est générée pour le candidat.

## Profils connexes

Le [profil de renommage lexical](../web-scope-rename-profile.md) ajoute `scope_renaming` tout en gardant ces deux passes et leurs justificatifs inchangés, et le [profil des branches booléennes](../web-boolean-branches-profile.md) sélectionne des opérandes booléens prouvés. Les transformations d’instructions et la désobfuscation plus large du flot de contrôle restent hors de ces profils ; l’[audit d’acceptation de l’epic](../web-epic-acceptance.md) consigne la couverture actuelle des critères.
