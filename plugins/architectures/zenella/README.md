# Zenella — official NeverD processor and complete example

Python-enabled NeverD builds ship this read-only plugin separately from the
authoring SDK. No Binary Ninja runtime or manual registration is required.
To disable or re-enable it, select **Zenella** in **Plugins → Plugin manager…**.
This preference applies to the workbench, not to explicit CLI commands.

From the NeverD repository root after a Release build:

```sh
python3 plugins/architectures/zenella/architecture_demo.py zen2-demo.bin
build-release/bin/neverd arch --list
build-release/bin/neverd arch --view disasm zen2-demo.bin
build-release/bin/neverd arch --view cfg zen2-demo.bin
build-release/bin/neverd arch zen2-demo.bin
```

Use **File → Open** on the synthetic sample. Select `uc_1fc0`, press **Space**
to see its three blocks, then **F5**. **Plugins → Zenella** shows read-only
reports for this file. Zen 1/2 support modeled semantics, K8/K10 support
structural graphs, and Zen 5 provides structural listings and reports only.

## Read the example

- [zenella.py](zenella.py) registers four architectures and implements probing,
  file mapping, instruction decoding, control transfers, LowIR and reports.
- [architecture_demo.py](architecture_demo.py) creates synthetic parser inputs,
  not installable updates. Try `--profile zen1`, `prezen` or `zen5`.
- [decoder/](decoder/) holds the private Python decoder and data tables.
  Keep this directory beside `zenella.py`. See [NOTICE](NOTICE) and
  [LICENSE](LICENSE) for the upstream Zenella attribution and GPL-3.0-only
  terms. NeverD's original adapter is AGPL-3.0-only.

For a new processor, start with Tiny8 and follow the
[multilingual guide](https://github.com/NeverSight/NeverD/blob/dev/docs/architecture-plugins.md).
A third-party script is not enabled by copying it here. Review and approve
its path via **Register processor…**, or explicitly select it with
`neverd arch --plugin /trusted/processor.py`. Python runs with your privileges.
