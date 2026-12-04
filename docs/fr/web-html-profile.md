**Langues** : [English](../web-html-profile.md) | [简体中文](../zh-CN/web-html-profile.md) | [繁體中文](../zh-TW/web-html-profile.md) | [日本語](../ja/web-html-profile.md) | [한국어](../ko/web-html-profile.md) | [Français](web-html-profile.md) | [Deutsch](../de/web-html-profile.md) | [Español](../es/web-html-profile.md) | [Italiano](../it/web-html-profile.md) | [Русский](../ru/web-html-profile.md) | [العربية](../ar/web-html-profile.md)

[← Index de la documentation](README.md)

# Candidats de script dans le HTML capturé

> Cette page résume le [guide en anglais](../web-html-profile.md) ; le tableau complet des budgets et l’inventaire des tests restent dans le guide en anglais.

`html-utf8-script-candidates-v1` est un scanner de source C++ borné pour du HTML capturé explicitement choisi. Il inventorie les déclarations de script et de base, compare les références locales aux occurrences capturées et fournit des tranches d’octets en ligne admissibles aux API de source JavaScript existantes. Il ne construit jamais de DOM, ne récupère aucune URL, ne lance ni navigateur ni outil et n’exécute pas le code cible ; les synthèses d’inventaire et de liens réussies restent `partial`.

## Contrat de source et de contexte

L’appelant choisit un profil UTF-8, car des octets valides ne suffisent pas à établir le choix d’encodage d’un navigateur. Un NUL, de l’UTF-8 invalide, des déclarations charset contradictoires et les anciennes déclarations `http-equiv=content-type` font refuser le document, et aucune détection d’encodage, transcodage ni prétraitement de l’entrée n’est revendiqué. Les corps en ligne sont les octets originaux exacts, avec CRLF et graphies d’entités, et les attributs en double gardent la première valeur en levant un indicateur. Le décodeur d’attributs utilise les 2231 références nommées WHATWG figées ; les [fixtures et l’enregistreur](../../unittests/web/fixtures/html/README.md) documentent l’empreinte de l’instantané et la [licence](../../LICENSES/whatwg/LICENSE).

L’analyse des scripts distingue les états de données, d’échappement et de double échappement, et une balise de fermeture de script HTML termine le corps quelle que soit la façon dont JavaScript met ses guillemets. Les commentaires, les conteneurs raw-text et RCDATA, `noscript` sous l’hypothèse candidate de scripts activés, et `plaintext` n’inventent pas de scripts imbriqués. Les enregistrements de modèle et de contenu étranger sont inéligibles à la récupération de source en ligne et à la liaison d’entrées, et les structures de jetons non prises en charge vident l’inventaire. Les types MIME classiques, les modules, les cartes d’import, les règles de spéculation et les blocs de données sont distincts : les paramètres MIME ne correspondent jamais à une essence MIME JavaScript, les espaces ne sont retirés que pour la vérification MIME classique (`type=" module "` est un bloc de données) et `type` prime sur `language`.

## Candidats de références locales capturées

Chaque script retient le premier `base href` admissible qui le précède dans l’analyse de la source, résolu par rapport à l’emplacement du document capturé. C’est un candidat dans l’ordre de la source, non la base figée finale du navigateur ni son ordre de préparation : modifications du DOM, CSP, vérification d’intégrité et moment d’exécution ne sont pas évalués.

Le sous-ensemble d’URL locales prend en charge les composants relatifs, les segments point, le décodage des pourcentages UTF-8 et les bases de répertoire, et les valeurs de requête et de fragment restent privées. Les séparateurs encodés, l’encodage invalide, les URL absolues, de périphérique ou réseau, les barres obliques inverses, les noms non sûrs, les caractères de contrôle, les composants de chemin vides et les remontées au-dessus de la racine de capture sont refusés, et une base non prise en charge ne se replie jamais sur un répertoire local. Seuls des membres exacts et disponibles du même espace de noms peuvent fournir une cible ; les membres ASAR utilisent leur espace de noms d’extraction, y compris les fichiers dépaquetés explicitement associés, et des octets égaux ne remplacent jamais une occurrence ASAR. Aucune recherche par hôte, extension, index, paquet ou nom de base n’a lieu. Un fichier HTML autonome ou une ressource Bun n’a pas de base de répertoire capturée, mais ses octets en ligne admissibles restent utilisables.

Les identités en ligne lient l’occurrence du document et le profil, la position de la balise, l’empreinte du corps et le type de source, et les ancres de source ajoutent le décalage du corps au décalage de stockage. Les identifiants en ligne n’autorisent ni le passage au natif ni l’inspection HTML récursive.

## Candidats de fichiers de modules en ligne

`html-inline-module-file-candidates-v2` réutilise les règles d’URL locale et de membre exact. Les imports statiques littéraux, les réexportations et les imports dynamiques d’une source en ligne admissible utilisent l’emplacement de son document et la base qui la précède, et la source doit avoir été analysée avec le type déclaré par l’enregistrement du script. Sans carte d’import admissible, les noms nus, les URL absolues, les imports non littéraux et les URL locales non prises en charge n’obtiennent aucune cible, et des bases absentes ou distantes ne peuvent pas se replier sur la racine de capture.

Le contexte lie le document HTML, l’occurrence du script, la source et l’espace de noms, si bien que des octets en ligne identiques sous des documents ou des bases différents gardent des identifiants différents et peuvent sélectionner des fichiers différents. Sélectionner un script externe via le HTML n’associe aucun contexte de document à l’analyse de module propre à ce fichier, qui conserve `admitted-relative-file-v1`. Ce sont des comparaisons de fichiers, avec `link_status: partial` et `runtime_base_verified: false`. Sans carte d’import, `module_url_identity` reste `not_modeled`, et deux graphies d’URL d’un même fichier ne prouvent pas une même identité de module à l’exécution : le [résolveur de modules HTML](https://html.spec.whatwg.org/multipage/webappapis.html#resolve-a-module-specifier) utilise une base de script et l’état de la carte d’import, que ce profil ne reconstruit pas.

## Candidats de cartes d’import capturées

`import-map-url-evidence-v1` analyse du JSON capturé en C++ et normalise les URL avec la [source Ada 4.0.0](../../LICENSES/ada/README.md) embarquée et figée par empreinte. Aucun générateur amont, CLI, navigateur ni environnement d’exécution JavaScript ne s’exécute, et l’analyseur est indépendant du backend de syntaxe JS.

Le propriétaire valide les formes d’objet de premier niveau `imports`, `scopes` et `integrity`. Les définitions exactes précèdent les préfixes correspondants, et la portée la plus spécifique précède les portées moins spécifiques et les imports de premier niveau. Les adresses invalides deviennent des entrées bloquantes, et une correspondance bloquante ou un retour arrière sur préfixe met fin à la résolution sans repli. Les déclarations d’intégrité sont inventoriées sans vérifier de récupération ni de condensat, et les clés JSON décodées en double, les demi-codets isolés et les clés qui entrent en collision après normalisation d’URL font refuser la carte plutôt que de deviner un ordre perdu.

Pour le HTML, toute carte de contexte ordinaire doit précéder tout script classique ou module ordinaire, et les cartes se composent dans l’ordre de la source, la première définition l’emportant. Une déclaration tardive ou intercalée produit `html_import_map_timing_unverified`, et une carte invalide, externe ou non fermée ne peut pas disparaître silencieusement. Ce n’est qu’un candidat dans l’ordre de la source : la construction du DOM, la CSP, modulepreload, les gestionnaires d’événements et l’insertion dynamique ne sont pas reconstitués.

Les clés et adresses de la carte utilisent la base qui précède la déclaration de la carte, tandis qu’une requête utilise celle de son propre script. Une clé ou une portée absolue, réseau ou relative à la racine pourrait masquer une requête relative sous l’origine réelle inconnue ; elle refuse donc l’association avec `html_import_map_origin_unverified`, et de telles adresses mappées ne deviennent jamais des fichiers capturés. Seule une URL qui passe séparément la projection portable vers un fichier capturé reçoit un `module_url_candidate_id`, attribué à chaque URL privée distincte dans l’ordre des requêtes et lié à son contexte de source, et ces contextes rapportent `module_url_identity: capture_context_url_candidate`. Ces identifiants ne sont pas des identités de module du navigateur, et aucune chaîne n’est publiée. Les contextes de document pour les sources externes, l’historique de fusion du navigateur et la fermeture complète des imports restent à faire.

## Interfaces

`neverd_web_html_analyze_json(session, revision, artifact_id)` et `neverd_web_html_records_json(session, revision, html_id, kind, offset, limit)` suivent l’ABI C existante avec longueur et les conventions de chaînes possédées. Les types d’enregistrement sont `scripts`, `bases` et `import_maps`. Les pages contiennent des identités, plages, catégories fixes, indicateurs de présence et identifiants d’artefacts candidats ; attributs bruts, chemins, URL, texte du corps, clés, portées, adresses et valeurs d’intégrité n’apparaissent jamais sous `metadata-only-v1`.

Les opérations du worker sont `web_html_analyze` et `web_html_records`, et les champs inconnus sont refusés. L’inventaire fonctionne sans l’analyseur JS, tandis que l’analyse d’un identifiant en ligne renvoie alors `capability_unavailable`. Une fois un identifiant en ligne analysé, `source_modules_analyze` et `source_module_records` sélectionnent automatiquement le profil HTML, et leur `link_context` ne porte que des identifiants et des statuts fixes, jamais de chemins ni de texte de carte d’import.

```console
neverd web html ./captured-app 2
neverd web html ./index.html 0
neverd web html-source ./captured-app 2 0
neverd web html-modules ./captured-app 2 0
neverd web asar-html ./app.asar 0 - 1
neverd web asar-html-source ./app.asar 0 - 1 0
neverd web asar-html-modules ./app.asar 0 - 1 0
```

Les indices sont indicatifs : choisissez le rang de l’artefact ou du membre capturé, puis un rang d’enregistrement de script compté à partir de zéro. Les formes `-source` analysent un candidat en ligne admissible ou externe exact dans la même session, `-` laisse les ressources dépaquetées non associées, et les formes `-modules` émettent aussi la synthèse des modules et les pages de requêtes, imports, exports et attributs. Les comparaisons partielles terminées renvoient le code de sortie 0, et les analyses indisponibles ou épuisées renvoient 1.

## Budgets et qualification

Les principaux plafonds sont 4 Mio de HTML, 4 documents en cache par révision, 10000 enregistrements de script et de base cumulés, 1 Mio par corps en ligne et des pages d’enregistrements de 1 à 512. Les échecs d’analyse suppriment toutes les déclarations, un échec du budget de liaison supprime tous les liens mais conserve l’inventaire de source, borné séparément, et la liaison des modules en ligne, les comparaisons de modules et la normalisation des cartes d’import ont chacune leurs propres budgets comptabilisés. Un inventaire indisponible ou un échec précoce de budget n’affirme jamais que les cartes d’import sont absentes. Ce sont des plafonds logiques coopératifs, non des garanties de CPU ou de RSS pour tout le processus, et le remplacement d’import révoque les enregistrements HTML et les identifiants en ligne dérivés.

Les tests C++ vérifient la table complète des références nommées par rapport au JSON figé, les états du tokenizer, les entrées mal formées, l’épuisement réel des budgets, les URL locales, la sélection de base et la résolution des cartes d’import ; les cas SDK, CLI et worker couvrent la capture immuable, les valeurs sentinelles de sortie privée, les décalages ASAR empaquetés et dépaquetés, l’isolation des occurrences et les échecs de cache. Les résultats par profil de build figurent dans le [registre d’implémentation](../web-analysis-implementation.md).

Cela n’établit ni la fermeture complète des entrées et imports Electron, ni l’équivalence DOM, ni l’atteignabilité à l’exécution, ni l’achèvement de #716.
