# HybridCLR-Lustre

The interpreter that [Lustre](https://github.com/Lustre-BDSP/Lustre) uses in its phone versions: [HybridCLR](https://github.com/focus-creative-games/hybridclr)
by Code Philosophy, in the [port to Unity 7](https://github.com/mmm1h/hybridclr/tree/codex/unity7-support) by mmm1h, with Lustre's changes.

An iPhone lets no app make code while it runs. So Lustre's phone app holds only its own code, compiled ahead, and the game's code, which comes from the player's own copy of
the game, is interpreted. The PC and Mac versions do not use any of this.

**State:** Unity **7000.0.0b2** only. The game runs with it in a Linux test player and in Android's emulator. The interpreter's own tests
also pass on a real Android device (AYN Thor, reported by maxiking913); Lustre itself has not run on a phone yet, and its Android and iOS versions are not released.

## What is in here

| Part | What it is |
|---|---|
| `hybridclr/` | the interpreter, complete, with the history of its authors |
| `unity7/7000.0.0b2/*.patch` | the changes to Unity's own IL2CPP runtime, one file for each change. The runtime itself belongs to Unity and is not here: the patches are applied to the copy in your own Unity installation |
| `unity7/install_sdk.py` | puts both together for a Unity project |
| `tools_gen_fastlane.py` | writes the two generated files of the interpreter; run it after any change to `Interpreter_Execute.cpp` |

The third part, HybridCLR's Unity package, lies in Lustre's repository: `Packages/com.code-philosophy.hybridclr/`, its changes in `LUSTRE.md` there.

## Building Lustre with it

You need git, Python 3 and Unity 7000.0.0b2 with the Android or iOS module.

```
git clone https://github.com/Lustre-BDSP/HybridCLR-Lustre.git
python3 HybridCLR-Lustre/unity7/install_sdk.py <Unity project> --editor <folder of Unity 7000.0.0b2> --android
```

`<Unity project>` is the project that Lustre's `setup/stages/product.py` makes in the setup's work folder. For an iPhone, `--ios` instead of `--android`. The script reads the Unity installation and never changes it, refuses a runtime that is not the
unchanged one of that version, and prints the folder for `UNITY_IL2CPP_PATH`, which has to be set for the build that follows.

The rest is in Lustre's guides: [Android](https://github.com/Lustre-BDSP/Lustre/blob/main/docs/PORTING_ANDROID.md),
[iPhone and iPad](https://github.com/Lustre-BDSP/Lustre/blob/main/docs/PORTING_IOS.md).

The script was run on Linux and Windows. It knows the folders of macOS, but nobody has tried it there; if it says there that Unity's runtime is not the unchanged one,
please open an issue. If you cloned this repository on Windows before January 2027, clone it again: git had changed the line endings of the files then.

## Working on it

- **The interpreter:** change `hybridclr/`, commit, run the script again with `--package <project>/Packages/com.code-philosophy.hybridclr`. That writes your commit into the package's
  `Data~/unity7_runtime.json`; without it the script refuses, because the package asks for another commit.
- **The runtime:** add a patch with the next number, made with `git diff -U0`, and put the new checksum of the patched `libil2cpp` into `manifest.json`.
- **Keep Unity's code out:** patches have no surrounding lines (`-U0`) for that reason, and no file of Unity's belongs into a commit.
- **Keep the game out:** no code, names or data of a game, in tests neither.

## What Lustre changed

Each is a commit or a patch of its own, with the reason in its message.

- **Speed:** simple instructions run in a small function of their own with the pointers in registers, needless copies are removed, delegates run as methods.
- **.NET 10's class library:** what it leaves to the runtime (`Unsafe`, `RuntimeHelpers`, inline arrays, string constructors), static abstract interface members, `Marshal` for interpreted structs.
- **Right results:** comparisons with NaN, float to integer as .NET does it on every processor, exception tables that AsmResolver wrote.
- **Memory:** assemblies are read from mapped files, not copied.
- **Loading:** type definitions with leftovers in them, type references within a module, a cache that kept an empty entry.
- **A crash on iOS:** a method without a slot was used as an index.
- **No type names in the app:** the table of value types is keyed by a hash of the name.
- **The interpreter's fixes from HybridCLR 9.1.0.**

## Licence and credits

MIT, like the original: [LICENSE](LICENSE) (HybridCLR, Code Philosophy Technology Ltd.) and [unity7/LICENSE](unity7/LICENSE) (il2cpp_plus, walon), on which the patches build.
The Unity 7 port is mmm1h's work. Lustre's changes are under the same licence.

This is not an official version of HybridCLR and is not connected with Code Philosophy or Unity Technologies. Please report problems with it here, not to them. The original's own readme: [English](README_EN.md), [Chinese](README_ZH.md);
mmm1h's notes on the port (Chinese, written for 7000.0.0a12): [UNITY7.md](UNITY7.md).
