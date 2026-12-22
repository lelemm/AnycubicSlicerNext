# Editions and the Windows release

This tree builds two products. The CMake option `ACNEXT_EDITION` picks one at configure time (default `anycubic`):

| | `anycubic` | `generic` |
|---|---|---|
| Product name | Anycubic Slicer Next | OrcaSlicer Next |
| UI Next (top bar, Home, Prepare sidebar, hint cards, Preview column, blue accent) | yes | yes |
| MCP server | yes (`anycubic-slicer` in client configs) | yes (`orca-slicer-next`) |
| Device tab | our Workbench page for Anycubic printers without a print host (LAN + Anycubic cloud); OrcaSlicer's otherwise | OrcaSlicer's (Bambu network plug-in, printer agents, print hosts) |
| Anycubic cloud sign-in, cloud print, cloud camera | yes (camera: Linux only) | not compiled |
| Data folder | `AnycubicSlicerNext` | `OrcaSlicerNext` |
| Windows install folder | `C:\Program Files\Anycubic Slicer Next` | `C:\Program Files\OrcaSlicer Next` |

The data folder is `%APPDATA%\<name>` on Windows, `~/.config/<name>` on Linux and
`~/Library/Application Support/<name>` on macOS, unless `--datadir` is given. A `data_dir` folder next to the
program still makes a portable install.

## Where the edition switches

- `CMakeLists.txt`: the option; `ACNEXT_PRODUCT_NAME` / `ACNEXT_PRODUCT_KEY`; the compile definition
  `ACNEXT_EDITION_ANYCUBIC` (0/1) for every target; CPack/NSIS names, install folder, registry and uninstall key,
  Start-menu shortcut and icon; the generic edition does not install `resources/web/workbench`.
- `src/slic3r/CMakeLists.txt`: the `GUI/Workbench/*` sources only in the Anycubic edition.
  `src/CMakeLists.txt`: the cloud camera helper only in the Anycubic edition.
- `src/libslic3r/libslic3r_version.h.in`: `ACNEXT_EDITION`, `ACNEXT_PRODUCT_NAME`, `ACNEXT_PRODUCT_KEY`.
  `src/libslic3r/libslic3r.h`: `SLIC3R_APP_FULL_NAME` is the product name (window title, About, dialogs).
- `src/slic3r/GUI/GUI_App.cpp`: data folder name (`SetAppName`), Windows file-association ProgID.
  `src/libslic3r/utils.cpp`: Linux default data folder.
- `src/slic3r/GUI/MainFrame.cpp`, `src/slic3r/GUI/Plater.cpp`: Workbench Device page, Print routing and the print
  button hint (Anycubic edition only; the generic edition runs OrcaSlicer's code there).
- `src/slic3r/GUI/BBLTopbar.cpp`: logo. `src/slic3r/GUI/Plater.cpp`: window title.
- `src/slic3r/GUI/MCP/McpServer.hpp/.cpp`, `McpUi.cpp`: server id, title, client-config entry, exchange folder.
- `src/slic3r/GUI/WebGuideDialog.cpp` + `resources/web/guide/`: the setup wizard gets `&edition=`; name, logo and
  printer order follow it.
- `src/dev-utils/platform/msw/OrcaSlicer.rc.in`: product name and icon of the Windows executable.

`SLIC3R_APP_KEY` stays `OrcaSlicer` (config file `OrcaSlicer.conf`, translation catalogs) and the program file stays
`orca-slicer.exe` (Bambu's network plug-in checks the host's file name).

## Anycubic cloud vendor material

Never committed, never a CI secret, never in an installer. The Anycubic edition starts without it (LAN printers
only) and reads it at run time from the first of: `ACNEXT_VENDOR_DIR`; app config `workbench_vendor_dir`;
`<data folder>\vendor\` (Windows: `%APPDATA%\AnycubicSlicerNext\vendor\`) when it holds `cloud.json`;
`<install folder>/.secrets/anycubic-cloud`. Files: `cloud.json`, `mqtt_client.crt`, `mqtt_client.key`,
`mqtt_ca.crt`. Cloud video needs the camera helper, which exists for Linux only.

## Windows release

`.github/workflows/release.yml` builds both editions on `windows-latest` (x64) with upstream's `build_win.bat`
(clang-cl, Ninja) and CPack/NSIS. The dependencies are built once and kept in the Actions cache (key: hash of
`deps/`), shared by both editions; each edition has its own compiler cache.

Cut a release:

```bash
git tag v1.0.0 <commit>
git push origin v1.0.0
```

The run creates a **draft** release `v1.0.0` with `AnycubicSlicerNext_Windows_Installer_1.0.0_x64.exe`,
`OrcaSlicerNext_Windows_Installer_1.0.0_x64.exe`, a portable zip of each and `SHA256SUMS.txt`. Publish it on
GitHub when it looks right. Once `release.yml` is on the default branch it can also be run by hand
(Actions > Release (Windows) > Run workflow, optional `tag` input; without a tag it only builds).

The installers are not code-signed: Windows SmartScreen will warn on first run.

Local Linux builds: `cmake ... -DACNEXT_EDITION=generic` (any build directory; switching the option in an existing
one rebuilds almost everything).
