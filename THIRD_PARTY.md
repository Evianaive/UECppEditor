# License scope and external dependencies

The [Apache License, Version 2.0](LICENSE) covers the original UECppEditor source code, build and staging scripts, and documentation in this repository. Keep the [NOTICE](NOTICE) with redistributions. Mark changed files when distributing a modified copy and retain applicable attribution and license notices.

## clice

The language server is optional. UECppEditor communicates with [clice](https://github.com/clice-io/clice) over stdio using the Language Server Protocol. This release contains no clice code, executable or Clang resource files. The optional installer downloads an unmodified, hash-pinned [upstream Win64 archive](https://github.com/clice-io/clice/releases/tag/v1.0.0) directly from its publisher and preserves its directory structure, including its license. See the [clice license](https://github.com/clice-io/clice/blob/v1.0.0/LICENSE) and the notices for its dependencies, including [LLVM](https://llvm.org/LICENSE.txt). A copy you install separately stays subject to its own terms.

## Unreal Engine

The public package contains this plugin's source and documentation. Supply your own compatible Unreal Engine installation and build locally. No Unreal Engine source, binaries, assets, or SDK rights are granted by this repository's license. Unreal Engine, its headers, linked components and build products containing them are subject to the [Unreal Engine EULA](https://www.unrealengine.com/en-US/eula/unreal), including its restrictions on redistributing Engine Code and Engine Tools. Do not publish locally staged Unreal Engine files as part of this source archive.

## Other software

UECling is an optional, separately distributed host. The shared hosted-editor interface in `Source/CppEditorSlate/Public/CppEditorHost.h` is part of UECppEditor under Apache-2.0. Using the interface does not grant rights to the separate host or compiler distribution.
