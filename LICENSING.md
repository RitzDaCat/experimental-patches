# Licensing

Original documentation, scripts, tests and repository configuration are licensed
under GPL-2.0-only, provided in [LICENSE](LICENSE). Copyright 2026 RitzDaCat.
Contributions to those files use the same license.

This repository also collects patches and source references from other projects.
Their existing licenses and copyright notices remain in force; the top-level
license does not replace them.

| Material | License and notices |
| --- | --- |
| Linux kernel patches | GPL-2.0-only, with the existing per-file SPDX notices retained |
| scx_cake identity patches | GPL-2.0-only, matching scx_cake |
| MangoHud patches | MIT; [license](tools/mangohud/v0.8.4/LICENSE) and [Intel notices](tools/mangohud/v0.8.4/NOTICE) |
| GoXLR Utility patches | MIT; [license](audio/goxlr-utility/v1.2.4/LICENSE) |
| Wine patches | LGPL-2.1-or-later; [Wine notice](wine/cachyos-11.0-20261207/LICENSE) and [license text](wine/cachyos-11.0-20261207/COPYING.LIB) |
| Proton build recipe | GPL-2.0-only (build wrapper; applies upstream [proton-cachyos](proton/proton-cachyos/cachyos-11.0-20261207/) and Wine sources under their respective licenses); the Steam overlay bridge in patch 0002 is from GE-Proton under its BSD-style `LICENSE.proton` |
| KWin patches and reference overlay | Applicable upstream per-file SPDX licenses, including GPL and LGPL variants; [upstream license texts](compositor/kwin/v6.8.4/LICENSES/) |
| KWin lifecycle tools, models and testing guides | GPL-2.0-only for this standalone collection; upstream source notices remain in force |

Preserve author, copyright, license and upstream attribution when refreshing a
patch. Contribute code changes under the license required by the file and its
upstream project. Before an upstream submission, also follow that project's
contribution and sign-off requirements.
