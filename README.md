# WinGet deployment tools with libaria2

This project contains two Windows C++ programs:

- `winget-aria2-helper` downloads a URL to a requested path through libaria2.
- `winget-deployer` performs the NAS copy, machine PATH update, local AppX
  installation, and the package install/uninstall/upgrade actions from `a.bat`.

The helper is a separate process and does not require the WinGet source tree.
The deployer uses the Windows `winget.exe` command for package catalog,
manifest, dependency, validation, install, upgrade, and uninstall workflows.
The libaria2 helper accepts a URL and output path; the system WinGet client is
not patched to call it.

The batch file's remote MAS activation command is intentionally not implemented.
Edge bookmarks are preserved by default; `--delete-edge-bookmarks` backs them
up to the Desktop before removal.

## Build libaria2 in Docker

The upstream aria2 repository provides a
[MinGW cross-compilation Dockerfile](https://github.com/aria2/aria2/blob/master/Dockerfile.mingw)
for Windows, and documents the [libaria2 C++ API](https://aria2.github.io/manual/en/html/libaria2.html).
This project adapts that approach to build a static x64 `libaria2` with LTO
instead of the upstream Dockerfile's `aria2c.exe`. The image exports this
install layout:

```text
include\aria2\aria2.h
lib\libaria2.a
lib\libwslay.a
lib\<dependency archives>
lib\pkgconfig\libaria2.pc
```

Both programs are built with LTO and statically link their MinGW runtime. The
helper also statically links libaria2 and its dependencies.

The source revision and dependency versions are pinned in
[`Dockerfile.libaria2`](./Dockerfile.libaria2). Build and export the artifacts
with Docker Buildx (the same command is usable in GitHub Actions):

```powershell
docker buildx build --platform linux/amd64 `
  --build-arg HOST=x86_64-w64-mingw32 `
  --output type=local,dest=dist/libaria2 `
  -f Dockerfile.libaria2 .
```

The
[`build-libaria2.yml`](./.github/workflows/build-libaria2.yml) workflow builds
libaria2, configures CMake with MinGW, compiles both programs from this
repository's `src` directory, and uploads the Windows x64 binaries. It runs on
pushes and pull requests that touch the build inputs, or by manual dispatch.

The Docker image uses MinGW-w64 and exports static libraries built with LTO.
Build the downloader helper with a compatible x64 MinGW-w64 C++ compiler, not
MSVC.

## Build the Windows programs

Install CMake, x64 MinGW-w64, and pkg-config, then configure from PowerShell:

```powershell
cmake -S . -B build -G "MinGW Makefiles" `
  -DCMAKE_AR="$((Get-Command x86_64-w64-mingw32-gcc-ar).Source)" `
  -DCMAKE_RANLIB="$((Get-Command x86_64-w64-mingw32-gcc-ranlib).Source)" `
  -DARIA2_ROOT="$PWD\dist\libaria2"
cmake --build build --config Release
```

The build produces `winget-aria2-helper.exe` and `winget-deployer.exe`.
To build only the deployer without the libaria2 helper, configure with
`-DBUILD_ARIA2_HELPER=OFF`.

## Run the NAS deployment

Run from an elevated PowerShell or Command Prompt:

```powershell
.\build\winget-deployer.exe
.\build\winget-deployer.exe --mode install
.\build\winget-deployer.exe --mode uninstall
.\build\winget-deployer.exe --mode update
.\build\winget-deployer.exe --nas-root "\\server\share"
```

Set the `WINGET_DEPLOYER_NAS_ROOT` environment variable to the NAS share path
before running the program, or pass the path with `--nas-root`; the command-line
option takes precedence. Keep the share path out of source control and configure
it through a secure secret store when available. The program first tries the
current Windows credentials. If the share is unavailable, it prompts for
credentials without saving the password. Alternatively, configure access in
Windows Credential Manager before running it. The executable requests
administrator elevation because copying MinGW to `C:\mingw64` and editing the
machine PATH require it.

`all` mode upgrades packages before applying the uninstall list so packages
marked for removal are not immediately reinstalled by `winget upgrade --all`.
WinGet installer errors and packages that remain registered after an uninstall
are reported as failures.
