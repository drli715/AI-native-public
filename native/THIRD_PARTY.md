# Native dependencies

Build tools: CMake 3.31.10 (BSD-3-Clause; workspace-local tooling only), MSYS2 UCRT64 GCC 16.1.0 and GNU binutils. None is required on the target machine.

The Windows MinGW build statically links libstdc++, libgcc and the compiler's required threading runtime; inspect `objdump -p` for each delivered binary. GCC runtime libraries are covered by GPLv3 with the GCC Runtime Library Exception 3.1. MinGW-w64 runtime portions have their own permissive notices; Windows UCRT and system DLLs are OS prerequisites. License texts and compiler-runtime provenance must be included and audited before N27 distribution. This development installation is not a public release package.

No engine SDK, Python interpreter, model weights, external LLM client or third-party JSON library is linked into the minimal core.

Optional N12 model APIs use the Windows OS WinHTTP DLL (no third-party SDK). Configure `NA_ENABLE_MODELS=OFF` to omit it. The native transport/JSON parser are workspace implementation; remote MiMo/Qwen models are services and no weights or credentials are distributed. Provider endpoint/model/pricing provenance is retained in `docs/NATIVE_AGENT_MODEL_V1.md`; accounts and service terms remain user-supplied. No other runtime dependency is added.
